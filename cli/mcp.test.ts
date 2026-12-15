import { expect, test } from 'bun:test';
import { Buffer } from 'node:buffer';

const tool = {
  name: 'raise_panel',
  description: 'Show the named panel',
  inputSchema: {
    type: 'object',
    properties: { panel: { type: 'string' } },
    required: ['panel'],
    additionalProperties: false,
  },
};

// Only the Run boundary is injected. The subprocess runs the production stdio adapter.
const launch = () => Bun.spawn([process.execPath, '-e', `
  import { serveMcp } from './mcp.ts';
  let calls = 0;
  const finish = Promise.withResolvers<void>();
  await serveMcp('selected-run', async (id, method) => {
    if (id !== 'selected-run' || method !== 'actions.list') throw Error('incorrect Run request');
    if (calls) finish.resolve();
    return { tools: [${JSON.stringify(tool)}] };
  }, async (id, name, args, emit) => {
    if (id !== 'selected-run') throw Error('incorrect Run selection');
    if (name === 'offline') throw Error('private endpoint path');
    if (name !== '${tool.name}') throw Object.assign(Error('Unknown action'), { code: 'unknown_action' });
    if (args.panel !== '场景') {
      throw Object.assign(Error('Invalid panel'), { code: 'invalid_arguments' });
    }
    const facts = { runId: id, executionId: 'execution-' + ++calls, name, durationMs: 250 };
    await emit?.({ ...facts, state: 'started', elapsedMs: 0 });
    await finish.promise;
    await emit?.({ ...facts, state: 'ongoing', elapsedMs: 100 });
    return { ...facts, state: 'completed', elapsedMs: 250 };
  });
`], { cwd: import.meta.dir, stdin: 'pipe', stdout: 'pipe', stderr: 'pipe' });

const rpc = (id: string | number, method: string, params?: object | null) =>
  JSON.stringify({ jsonrpc: '2.0', id, method, params });
const notification = (method: string, params?: object) => JSON.stringify({ jsonrpc: '2.0', method, params });
const initialize = (protocolVersion: string) => ({
  protocolVersion, capabilities: {}, clientInfo: { name: '客户端', version: '1.0.0' },
});

async function* responses(stream: ReadableStream<BufferSource>) {
  let pending = '';
  for await (const chunk of stream.pipeThrough(new TextDecoderStream())) {
    pending += chunk;
    for (let lf = pending.indexOf('\n'); lf !== -1; lf = pending.indexOf('\n')) {
      const line = pending.slice(0, lf);
      pending = pending.slice(lf + 1);
      yield JSON.parse(line);
    }
  }
  expect(pending).toBe(''); // Every stdout message must have a newline delimiter.
}

test('negotiates over live stdio and exposes only the selected Run catalog and result', async () => {
  const child = launch();
  const output = responses(child.stdout);
  const stderr = new Response(child.stderr).text();
  try {
    const handshake = Buffer.from(`${rpc(0, 'initialize', initialize('2025-06-18'))}\r\n`);
    const split = handshake.indexOf(Buffer.from('客')) + 1;
    // Use a preceding ping response as the checkpoint between pipe writes.
    child.stdin.write(Buffer.concat([Buffer.from(`${rpc('checkpoint', 'ping')}\n`), handshake.subarray(0, split)]));
    child.stdin.flush();
    expect((await output.next()).value).toEqual({ jsonrpc: '2.0', id: 'checkpoint', result: {} });
    child.stdin.write(handshake.subarray(split));
    child.stdin.flush();

    const hello = (await output.next()).value;
    expect(hello).toMatchObject({
      jsonrpc: '2.0', id: 0, result: { protocolVersion: '2025-06-18', capabilities: { tools: {} } },
    });
    expect(hello.result.serverInfo.name).toBe('domiro');

    const params = { name: tool.name, arguments: { panel: '场景' } };
    child.stdin.write([
      rpc(1, 'tools/list'), // Initialization is not complete before the notification.
      notification('notifications/initialized'),
      notification('tools/call', params), // Must neither reply nor start execution.
      rpc(2, 'tools/list'),
      rpc('call', 'tools/call', { ...params, _meta: { progressToken: 'tool-progress' } }),
      rpc(3, 'ping'),
      '',
    ].join('\n'));
    child.stdin.flush();

    const execution = { runId: 'selected-run', executionId: 'execution-1', name: tool.name, durationMs: 250, state: 'completed', elapsedMs: 250 };
    const replies = [];
    for (let i = 0; i < 4; ++i) replies.push((await output.next()).value);
    child.stdin.write(rpc('release', 'tools/list') + '\n');
    child.stdin.flush();
    for (let i = 0; i < 3; ++i) replies.push((await output.next()).value);
    expect(replies.find(frame => frame.id === 1)).toEqual({
      jsonrpc: '2.0', id: 1, error: { code: -32002, message: 'Server not initialized' },
    });
    expect(replies.find(frame => frame.id === 2)).toEqual({ jsonrpc: '2.0', id: 2, result: { tools: [tool] } });
    expect(replies.find(frame => frame.id === 3)).toEqual({ jsonrpc: '2.0', id: 3, result: {} });
    expect(replies.findIndex(frame => frame.id === 3)).toBeLessThan(replies.findIndex(frame => frame.id === 'call'));
    expect(replies.filter(frame => frame.method === 'notifications/progress').map(frame => frame.params)).toEqual([
      { progressToken: 'tool-progress', progress: 0, message: 'started' },
      { progressToken: 'tool-progress', progress: 100, message: 'ongoing' },
    ]);
    expect(replies.find(frame => frame.id === 'call')).toEqual({
      jsonrpc: '2.0', id: 'call', result: {
        content: [{ type: 'text', text: JSON.stringify(execution) }], structuredContent: execution,
      },
    });
    child.stdin.end();
    expect((await output.next()).done).toBe(true);
    expect(await child.exited).toBe(0);
    expect(await stderr).toBe('');
  } finally {
    if (child.exitCode === null) child.kill();
  }
});

test('reports framing and protocol errors without losing the next stdio request', async () => {
  const child = launch();
  const stdout = new Response(child.stdout).text();
  const stderr = new Response(child.stderr).text();
  try {
    child.stdin.write(Buffer.from([0xff, 0x0a]));
    child.stdin.write([
      '{',
      '[]',
      '{"jsonrpc":"2.0","id":null,"method":"ping"}',
      rpc('pre-ping', 'ping'),
      rpc('bad-hello', 'initialize', { protocolVersion: '2025-11-25' }),
      rpc('hello', 'initialize', initialize('unrecognized-version')),
      notification('notifications/initialized'),
      notification('notifications/unknown'),
      rpc('again', 'initialize', initialize('2025-11-25')),
      rpc('unknown', 'resources/list'),
      rpc('cursor', 'tools/list', { cursor: 'not-issued' }),
      rpc('malformed', 'tools/call', { name: tool.name, arguments: [] }),
      rpc('null-params', 'tools/call', null),
      rpc('missing', 'tools/call', { name: 'missing' }),
      rpc('invalid-value', 'tools/call', { name: tool.name }),
      rpc('offline', 'tools/call', { name: 'offline' }),
      rpc('post-ping', 'ping'),
      rpc('incomplete', 'ping'), // No final newline: a complete JSON value is not a complete frame.
    ].join('\n'));
    child.stdin.end();
    const wire = await stdout;
    expect(await child.exited).toBe(0);
    expect(await stderr).toBe('');
    expect(wire.endsWith('\n')).toBe(true);
    const frames = wire.slice(0, -1).split('\n').map(line => JSON.parse(line));
    const order = (row: unknown[]) => JSON.stringify(row);
    expect(frames.map(({ jsonrpc, id, error }) => [jsonrpc, id, error?.code]).sort((a, b) => order(a).localeCompare(order(b)))).toEqual([
      ['2.0', null, -32700], ['2.0', null, -32700], ['2.0', null, -32600], ['2.0', null, -32600],
      ['2.0', 'pre-ping', undefined], ['2.0', 'bad-hello', -32602], ['2.0', 'hello', undefined],
      ['2.0', 'again', -32600], ['2.0', 'unknown', -32601], ['2.0', 'cursor', -32602],
      ['2.0', 'malformed', -32602], ['2.0', 'null-params', -32602], ['2.0', 'missing', -32602],
      ['2.0', 'invalid-value', undefined], ['2.0', 'offline', -32603], ['2.0', 'post-ping', undefined],
      ['2.0', null, -32700],
    ].sort((a, b) => order(a).localeCompare(order(b))));
    expect(frames.find(frame => frame.id === 'hello').result.protocolVersion).toBe('2025-11-25');
    expect(frames.find(frame => frame.id === 'invalid-value').result).toEqual({
      content: [{ type: 'text', text: 'Invalid panel' }], isError: true,
    });
    expect(wire).not.toContain('private endpoint path');
  } finally {
    if (child.exitCode === null) child.kill();
  }
});
