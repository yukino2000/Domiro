import { Buffer } from 'node:buffer';
import { version } from '../package.json';
import { actionError, type InvokeAction } from './action-lifecycle';

// MCP revisions with single-message NDJSON framing and structured tool results.
const protocolVersions = ['2025-11-25', '2025-06-18'];
const object = (value: unknown): value is Record<string, unknown> =>
  value !== null && typeof value === 'object' && !Array.isArray(value);
const requestId = (value: unknown): value is string | number =>
  typeof value === 'string' || (typeof value === 'number' && Number.isFinite(value));

class RpcError extends Error {
  constructor(readonly code: number, message: string) { super(message); }
}
const invalidParams = (message = 'Invalid params') => new RpcError(-32602, message);
const failure = (id: string | number | null, code: number, message: string) =>
  JSON.stringify({ jsonrpc: '2.0', id, error: { code, message } });

// Split bytes before decoding so chunk boundaries can land inside a UTF-8 character.
async function* frames(): AsyncGenerator<Uint8Array | null> {
  let parts: Uint8Array[] = [];
  for await (const input of process.stdin) {
    const chunk = typeof input === 'string' ? Buffer.from(input) : input as Buffer;
    let start = 0;
    for (let lf = chunk.indexOf(10, start); lf !== -1; lf = chunk.indexOf(10, start)) {
      const line = chunk.subarray(start, lf);
      start = lf + 1;
      if (parts.length) {
        parts.push(line);
        const frame = Buffer.concat(parts);
        parts = [];
        yield frame;
      } else {
        yield line;
      }
    }
    if (start < chunk.length) parts.push(chunk.subarray(start));
  }
  if (parts.length) yield null; // EOF cannot complete a frame without its delimiter.
}

/** Serve one explicitly selected Run until stdin closes; stdout is protocol-only. */
export async function serveMcp(
  runId: string,
  request: (id: string, method: string, params?: object) => Promise<unknown>,
  invoke: InvokeAction,
): Promise<void> {
  const decoder = new TextDecoder('utf-8', { fatal: true });
  let phase: 'new' | 'initializing' | 'ready' = 'new';
  let writeTail = Promise.resolve();
  function send(line: string) {
    const complete = writeTail.then(() => {
      const { promise, resolve, reject } = Promise.withResolvers<void>();
      process.stdout.write(`${line}\n`, error => error ? reject(error) : resolve());
      return promise;
    });
    writeTail = complete;
    return complete;
  }

  async function dispatch(method: string, params: Record<string, unknown> | undefined) {
    if (method === 'initialize') {
      if (phase !== 'new') throw new RpcError(-32600, 'Already initialized');
      const { protocolVersion, capabilities, clientInfo } = params ?? {};
      if (typeof protocolVersion !== 'string' || !protocolVersion || !object(capabilities) ||
          !object(clientInfo) || typeof clientInfo.name !== 'string' || typeof clientInfo.version !== 'string') {
        throw invalidParams();
      }
      phase = 'initializing';
      return {
        protocolVersion: protocolVersions.includes(protocolVersion) ? protocolVersion : protocolVersions[0],
        capabilities: { tools: {} },
        serverInfo: { name: 'domiro', version },
      };
    }
    if (method === 'ping') return {};
    if (method !== 'tools/list' && method !== 'tools/call') throw new RpcError(-32601, 'Method not found');
    if (phase !== 'ready') throw new RpcError(-32002, 'Server not initialized');

    if (method === 'tools/list') {
      // The Run returns one complete public catalog; no pagination cursors are issued.
      if (params?.cursor !== undefined) throw invalidParams('Invalid cursor');
      const catalog = await request(runId, 'actions.list');
      if (!object(catalog) || !Array.isArray(catalog.tools)) throw Error('Invalid Run catalog');
      return {
        tools: catalog.tools.map((tool: unknown) => {
          if (!object(tool) || typeof tool.name !== 'string' || typeof tool.description !== 'string' ||
              !object(tool.inputSchema) || tool.inputSchema.type !== 'object') throw Error('Invalid Run tool');
          return { name: tool.name, description: tool.description, inputSchema: tool.inputSchema };
        }),
      };
    }

    const { name, arguments: args = {}, task, _meta } = params ?? {};
    if (typeof name !== 'string' || !name || !object(args) || task !== undefined) throw invalidParams();
    const progressToken = object(_meta) ? _meta.progressToken : undefined;
    if (progressToken !== undefined && !requestId(progressToken)) throw invalidParams('Invalid progressToken');
    try {
      const execution = await invoke(runId, name, args, progressToken === undefined ? undefined : row => {
        if (row.state === 'started' || row.state === 'ongoing') return send(JSON.stringify({
          jsonrpc: '2.0', method: 'notifications/progress',
          params: { progressToken, progress: row.elapsedMs, message: row.state },
        }));
      });
      const success = execution.state === 'completed';
      return { content: [{ type: 'text', text: success ? JSON.stringify(execution) : actionError(execution) }],
        structuredContent: execution, ...(success ? {} : { isError: true }) };
    } catch (error) {
      const code = object(error) ? error.code : undefined;
      if (code === 'invalid_params' || code === 'unknown_action') {
        throw invalidParams(error instanceof Error ? error.message : undefined);
      }
      if (code === 'invalid_arguments' || code === 'capacity_exceeded' ||
          code === 'presentation_unavailable') {
        return {
          content: [{ type: 'text', text: error instanceof Error ? error.message : 'Tool execution failed' }],
          isError: true,
        };
      }
      throw error;
    }
  }

  async function handle(frame: Uint8Array | null): Promise<string | undefined> {
    if (!frame) return failure(null, -32700, 'Parse error');
    let message: unknown;
    try { message = JSON.parse(decoder.decode(frame)); }
    catch { return failure(null, -32700, 'Parse error'); }

    if (object(message) && message.jsonrpc === '2.0') {
      const { id, method, params } = message;
      const hasId = Object.hasOwn(message, 'id');
      if (typeof method === 'string' && !('result' in message) && !('error' in message)) {
        if (!hasId) {
          // Notifications are never answered and cannot invoke Run actions.
          if (phase === 'initializing' && method === 'notifications/initialized' &&
              (params === undefined || object(params))) phase = 'ready';
          return;
        }
        if (requestId(id)) {
          try {
            if (params !== undefined && !object(params)) throw invalidParams();
            const result = await dispatch(method, params);
            return JSON.stringify({ jsonrpc: '2.0', id, result });
          } catch (error) {
            return error instanceof RpcError ? failure(id, error.code, error.message) : failure(id, -32603, 'Internal error');
          }
        }
      }
      // The adapter sends no requests, so there is nothing to do with unsolicited responses.
      if (method === undefined && (requestId(id) || id === null) && ('result' in message) !== ('error' in message)) return;
    }
    return failure(null, -32600, 'Invalid Request');
  }

  const inflight = new Set<Promise<void>>();
  try {
    for await (const frame of frames()) {
      // Parsing and handshake transitions occur synchronously before the first
      // await; an active tools/call does not block subsequent JSON-RPC requests.
      const pending = handle(frame).then(response => response === undefined ? undefined : send(response));
      inflight.add(pending);
      void pending.then(() => inflight.delete(pending), () => {});
      if (inflight.size >= 32) await Promise.race(inflight);
    }
  } finally {
    await Promise.all(inflight);
  }
}
