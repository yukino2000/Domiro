import { randomUUID } from 'node:crypto';
import { createConnection } from 'node:net';
import { addAbortSignal, type Readable } from 'node:stream';

const requestLimit = 64 * 1024, responseLimit = 512 * 1024;
const object = (v: unknown): v is Record<string, unknown> => v !== null && typeof v === 'object' && !Array.isArray(v);
const seq = (v: unknown): v is number => typeof v === 'number' && Number.isSafeInteger(v) && v >= 0;
const requestId = (v: unknown): v is string | number => typeof v === 'string' ? v.length > 0 && Buffer.byteLength(v) <= 128 && !v.includes('\0') : typeof v === 'number' && Number.isSafeInteger(v);
export type RunCommand = {id: string | number; method: string; params: object};
export type ConnectOptions = {after?: number; type?: string; ticket?: string; readOnly?: boolean; attach?: boolean; signal?: AbortSignal};
export interface RunConnection {
  connected: Record<string, unknown>;
  read: AsyncIterableIterator<Record<string, unknown>>;
  send(frame: RunCommand): Promise<void>;
  close(): void;
}

async function* lines(source: Readable, limit: number) {
  let size = 0;
  const parts: Buffer[] = [];
  const decoder = new TextDecoder('utf-8', { fatal: true });
  for await (const raw of source) {
    let chunk: Buffer = Buffer.isBuffer(raw) ? raw : Buffer.from(raw);
    while (chunk.length) {
      const newline = chunk.indexOf(10);
      const part = newline < 0 ? chunk : chunk.subarray(0, newline);
      size += part.length;
      if (size > limit) throw Error('Run connection JSONL line exceeds its size limit');
      parts.push(part);
      if (newline < 0) break;
      const line = decoder.decode(Buffer.concat(parts, size));
      parts.length = 0; size = 0;
      yield line;
      chunk = chunk.subarray(newline + 1);
    }
  }
  if (size) yield decoder.decode(Buffer.concat(parts, size));
}

function batch(frame: unknown, runId: string, after?: number): asserts frame is Record<string, unknown> & {cursor:number} {
  if (!object(frame) || frame.runId !== runId || frame.version !== 1 || !seq(frame.cursor) || !Array.isArray(frame.events))
    throw Error('Invalid Run event batch');
  const gap = frame.gap;
  if (gap !== undefined && (!object(gap) || gap.after !== after || !seq(gap.oldest) || frame.events.length))
    throw Error('Invalid Run cursor gap');
  if (gap === undefined && after !== undefined && frame.cursor < after) throw Error('Run event cursor moved backward');
  let last = after ?? 0;
  for (const event of frame.events) {
    if (!object(event) || event.runId !== runId || !seq(event.seq) || event.seq <= last || event.seq > frame.cursor)
      throw Error('Invalid Run event sequence');
    last = event.seq;
  }
}

export async function openDuplex(endpoint: string, runId: string, options: ConnectOptions = {}): Promise<RunConnection> {
  const {signal, ticket, ...params} = options;
  signal?.throwIfAborted();
  const socket = createConnection({path:endpoint});
  // Retain a handler before the iterator attaches; iteration still reports errors.
  socket.on('error', () => {});
  const abort = () => socket.destroy();
  socket.once('close', () => signal?.removeEventListener('abort', abort));
  signal?.addEventListener('abort', abort, {once:true});
  const send = async (frame: RunCommand) => {
    const line = JSON.stringify({id:frame.id, runId, method:frame.method, params:frame.params});
    if (Buffer.byteLength(line) > requestLimit) throw Error('Run connection request exceeds 64 KiB');
    const {promise, resolve, reject} = Promise.withResolvers<void>();
    socket.write(line+'\n', error => error ? reject(error) : resolve());
    await promise;
  };
  const rows = lines(socket, responseLimit);
  const hs = randomUUID();
  let after = params.after;
  let ended = false;
  const decode = (line: string): Record<string, unknown> => {
    if (ticket && line.includes(ticket)) throw Error('Invalid scoped Run connection reply');
    const row:unknown = JSON.parse(line);
    if (!object(row)) throw Error('Invalid Run connection frame');
    return row;
  };
  const read = (async function* () {
    try {
      for await (const line of rows) {
        const frame = decode(line);
        if (typeof frame.event === 'string') {
          if (frame.event === 'events.batch') {
            batch(frame.data, runId, after);
            after = frame.data.cursor;
          } else if (frame.event === 'actions.batch') {
            if (ticket || options.readOnly || !object(frame.data) || frame.data.runId !== runId || !Array.isArray(frame.data.events))
              throw Error('Invalid or out-of-scope Run action batch');
          } else if (frame.event === 'connection.closed') {
            if (!object(frame.data) || frame.data.runId !== runId || frame.data.reason !== 'run_stopping')
              throw Error('Invalid Run closure notice');
            ended = true;
          } else if (frame.event === 'connection.error') {
            if (!object(frame.data) || frame.data.code !== 'permission_denied') throw Error('Invalid Run connection error');
            ended = true;
          } else throw Error('Unknown Run connection event');
        } else if (!(requestId(frame.id) || frame.id === null) || Object.hasOwn(frame,'result') === Object.hasOwn(frame,'error')) {
          throw Error('Invalid Run response');
        }
        yield frame;
        if (ended) return;
      }
    } catch (error) {
      if (!signal?.aborted) throw ticket ? Error('Scoped Run connection failed') : error;
    }
  })();
  const timer = setTimeout(abort, 2_000);
  try {
    const [raw] = await Promise.all([
      rows.next(), send({id:hs, method:'runs.connect', params: ticket === undefined ? params : {...params,ticket}}),
    ]);
    if (raw.done) throw Error('Run closed before the connection handshake');
    const frame = decode(raw.value);
    if (frame.id !== hs) throw Error('Invalid Run connection handshake');
    if (object(frame.error)) {
      const code = frame.error.code;
      const error = code === 'permission_denied' ? 'Event access denied' : code === 'unknown_event_type' ? 'Unknown event type' :
        !ticket && typeof frame.error.message === 'string' ? frame.error.message : 'Run handshake failed';
      throw Object.assign(Error(error), {code});
    }
    batch(frame.result, runId, after);
    const expected = ticket || params.readOnly ? 'readOnly' : 'readWrite';
    if (frame.result.mode !== expected || frame.result.attached !== (params.attach === true)) throw Error('Unexpected Run connection mode');
    after = frame.result.cursor;
    return {connected: frame.result, read, send, close:abort};
  } catch (error) {
    abort();
    if (ticket && !object(error)) throw Error('Scoped Run connection failed');
    throw error;
  } finally {
    clearTimeout(timer);
  }
}

function command(value: unknown): value is RunCommand {
  return object(value) && requestId(value.id) && Object.keys(value).length === 3 &&
    typeof value.method === 'string' && value.method.length > 0 && value.method !== 'runs.connect' &&
    object(value.params) && !Object.hasOwn(value.params,'ticket');
}

export async function connectStdio(channel: RunConnection, stdin:Readable,
  emit:(frame:unknown)=>void|Promise<void>, signal?:AbortSignal) {
  const pending = new Set<string|number>();
  const inputAbort = new AbortController();
  // Abort only this process's stdin reader, never the connected Run.
  addAbortSignal(inputAbort.signal, stdin);
  let eof = false, stopping = false, locallyClosed = false, failure: unknown;
  let resume = () => {};
  const stop = () => { inputAbort.abort(); channel.close(); resume(); };
  const cleanClose = () => { locallyClosed = true; channel.close(); };
  signal?.addEventListener('abort', stop, {once:true});
  if (signal?.aborted) stop();
  try {
    await emit({event:'connected',data:channel.connected});
    const input = async () => {
      try {
        for await (const line of lines(stdin,requestLimit)) {
          if (signal?.aborted) return;
          let value:unknown;
          try { value = JSON.parse(line); }
          catch { await emit({id:null,error:{code:'invalid_json',message:'Expected one JSON request per line'}}); continue; }
          if (!command(value)) {
            const id = object(value) && requestId(value.id) && !pending.has(value.id) ? value.id : null;
            await emit({id,error:{code:'invalid_request',message:'Expected id, method and object params (no ticket or handshake)'}});
            continue;
          }
          while (pending.size >= 32 && !inputAbort.signal.aborted) {
            const {promise, resolve} = Promise.withResolvers<void>();
            resume = resolve;
            await promise;
          }
          if (inputAbort.signal.aborted) return;
          if (pending.has(value.id)) {
            await emit({id:null,error:{code:'duplicate_id',message:'Request id is in flight'}});
            continue;
          }
          pending.add(value.id);
          await channel.send(value);
        }
        eof = true;
        if (!pending.size) cleanClose();
      } catch (error) {
        if (!inputAbort.signal.aborted) { failure = error; channel.close(); }
      }
    };
    const worker = input();
    try {
      for await (const frame of channel.read) {
        if (!Object.hasOwn(frame,'event')) {
          if (!requestId(frame.id) || !pending.delete(frame.id)) throw Error('Unexpected correlated Run response');
          resume();
          if (object(frame.result) && frame.result.state === 'stopping') stopping = true;
        }
        await emit(frame);
        if (frame.event === 'connection.closed') stopping = true;
        if (frame.event === 'connection.error') throw Error('Event access denied');
        if (eof && !pending.size) cleanClose();
      }
      if (failure) throw failure;
      if (!signal?.aborted && !locallyClosed && !(stopping && pending.size === 0))
        throw Error('Run connection closed; pending commands were not confirmed');
    } catch (error) {
      if (!signal?.aborted && !locallyClosed) throw error;
    } finally {
      stop();
      await worker;
    }
  } finally {
    signal?.removeEventListener('abort',stop);
    stop();
  }
}
