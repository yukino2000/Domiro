// SPDX-License-Identifier: MIT
import * as fs from 'node:fs';
import { createHash, randomBytes } from 'node:crypto';
import { basename, dirname, join, parse, resolve } from 'node:path';
import { windowsTrust } from './windows-trust';
import { currentUserProfile } from './trust';

const format = 'domiro.event.read/1';
const uuid = /^[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}$/;
const key = /^[A-Za-z0-9][A-Za-z0-9._-]{0,127}(?![\s\S])/;
const grantId = /^[a-f0-9]{32}$/;
const usage = 'Usage: domiro events grant --run UUID --permission KEY --session SESSION --output NEWFILE | domiro events revoke --run UUID --grant-id ID';
const unsafe = () => Error('Event ticket requires a private current-user directory and regular file, without links');
const sha = (text: string) => createHash('sha256').update(text, 'ascii').digest('hex');
const missing = (error: unknown) => (error as NodeJS.ErrnoException)?.code === 'ENOENT';

interface Files {
  mkdir(name: string, privateEntry: boolean): void;
  directory(name: string, privateEntry: boolean): Files;
  writeNew(name: string, data: string): void;
  read(name: string, limit: number): Buffer;
  remove(name: string): boolean;
  close(): void;
}

function unixDir(path: string, privateEntry: boolean): Files {
  const { O_RDONLY, O_NOFOLLOW, O_DIRECTORY, O_NONBLOCK } = fs.constants;
  const fd = fs.openSync(path, O_RDONLY | O_NOFOLLOW | O_DIRECTORY);
  try {
    const info = fs.fstatSync(fd);
    const uid = process.geteuid!();
    if (privateEntry ? info.uid !== uid || (info.mode & 0o077) :
      (info.uid !== 0 && info.uid !== uid) || ((info.mode & 0o022) && !(info.mode & 0o1000))) throw unsafe();
    const at = (name: string) => `/proc/self/fd/${fd}/${name}`;
    function remove(name: string) {
      try { fs.unlinkSync(at(name)); } catch (error) { if (missing(error)) return false; throw error; }
      fs.fsyncSync(fd);
      return true;
    }
    return {
      mkdir(name) { try { fs.mkdirSync(at(name), { mode: 0o700 }); } catch (error) { if ((error as NodeJS.ErrnoException).code !== 'EEXIST') throw error; } },
      directory(name, expectedPrivate) { return unixDir(at(name), expectedPrivate); },
      writeNew(name, data) {
        const out = fs.openSync(at(name), 'wx', 0o600);
        let success = false;
        try {
          fs.writeFileSync(out, data, 'ascii');
          fs.fsyncSync(out);
          fs.fsyncSync(fd);
          success = true;
        } finally {
          fs.closeSync(out);
          if (!success) remove(name);
        }
      },
      read(name, limit) {
        const file = fs.openSync(at(name), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
        try {
          const st = fs.fstatSync(file);
          if (!st.isFile() || st.nlink !== 1 || st.uid !== process.geteuid!() || st.mode & 0o077 || st.size > limit) throw unsafe();
          const bytes = Buffer.alloc(limit + 1);
          let read = 0;
          while (read < bytes.length) {
            const n = fs.readSync(file, bytes, read, bytes.length - read, null);
            if (!n) break;
            read += n;
          }
          if (read !== st.size) throw unsafe();
          return bytes.subarray(0, read);
        } finally { fs.closeSync(file); }
      },
      remove,
      close() { fs.closeSync(fd); },
    };
  } catch (error) { fs.closeSync(fd); throw error; }
}

function absolute(value: string) {
  if (!value || value.length > 2048 || /[\x00-\x1f\x7f]/.test(value) || value.split(/[\\/]/).includes('..')) throw unsafe();
  const path = resolve(value);
  if (process.platform === 'win32' && (!/^[A-Za-z]:\\/.test(path) ||
      path.slice(3).split('\\').filter(Boolean).some(part => /[:*?"<>|]|[ .]$|^(?:CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])(?:\.|$)/i.test(part)))) throw unsafe();
  if (path === parse(path).root) throw unsafe();
  return path;
}

function openDirectory(path: string, strict: boolean): Files {
  if (process.platform !== 'linux') throw Error('Event tickets require Windows or Linux');
  const root = parse(path).root, segments = path.slice(root.length).split('/').filter(Boolean);
  const owned: Files[] = [];
  const close = () => { for (const dir of owned.reverse()) dir.close(); };
  try {
    if (strict && !segments.length) throw unsafe();
    let dir = unixDir(root, false);
    owned.push(dir);
    for (const [index, segment] of segments.entries()) {
      dir = dir.directory(segment, strict && index === segments.length - 1);
      owned.push(dir);
    }
    return { ...dir, close };
  } catch (error) { close(); throw error; }
}

function withStore<T>(run: string, create: boolean, fn: (dir: Files) => T): T | undefined {
  const root = openDirectory(currentUserProfile(), false);
  const opened: Files[] = [root];
  try {
    let dir = root;
    for (const name of ['.domiro', 'event-read-v1', run]) {
      if (create) dir.mkdir(name, true);
      dir = dir.directory(name, true);
      opened.push(dir);
    }
    return fn(dir);
  } catch (error) {
    if (!create && missing(error)) return undefined;
    throw error;
  } finally { for (const dir of opened.reverse()) dir.close(); }
}

export function readEventTicket(value: string): string {
  try {
    const path = absolute(value);
    let text: string;
    if (process.platform === 'win32') {
      text = windowsTrust({ action: 'read', ticket: path });
    } else {
      const dir = openDirectory(dirname(path), true);
      try { text = dir.read(basename(path), 65).toString('latin1'); }
      finally { dir.close(); }
    }
    if (!/^[a-f0-9]{64}\n?$/.test(text) || (text.length === 65 && text[64] !== '\n')) throw unsafe();
    return text.slice(0, 64);
  } catch { throw Error('Cannot read private event ticket'); }
}

async function confirm(run: string, permission: string, session: string, path: string) {
  const input = process.stdin;
  if (!input.isTTY || !process.stderr.isTTY) throw Error('Event read grant requires an interactive terminal');
  const answer = 'grant event read';
  process.stderr.write(`Allow the holder of the new bearer file ${JSON.stringify(path)} to read events for Run ${run}, permission ${permission}, session ${session}?\nKeep this file private. Type "${answer}" to confirm: `);
  const { promise, resolve, reject } = Promise.withResolvers<boolean>();
  let seen = '';
  function cleanup() {
    input.off('data', data).off('end', end).off('error', error);
    input.pause();
  }
  function end() { cleanup(); resolve(false); }
  function error(reason: Error) { cleanup(); reject(reason); }
  function data(part: Buffer | string) {
    if (part.length > answer.length + 2 - seen.length) return end();
    seen += part.toString();
    if (seen === `${answer}\n` || seen === `${answer}\r\n`) { cleanup(); resolve(true); }
    else if (!`${answer}\n`.startsWith(seen) && !`${answer}\r\n`.startsWith(seen)) end();
  }
  input.on('data', data).once('end', end).once('error', error).resume();
  if (await promise) return;
  throw Error('Event read grant cancelled');
}

export async function eventGrantCommand(args: string[]) {
  const [action, ...options] = args;
  const names = action === 'grant' ? ['--run', '--permission', '--session', '--output'] : action === 'revoke' ? ['--run', '--grant-id'] : [];
  if (!names.length || options.length !== 2 * names.length) throw Error(usage);
  const values = new Map<string, string>();
  for (let i = 0; i < options.length; i += 2) {
    const name = options[i]!, value = options[i + 1]!;
    if (!names.includes(name) || values.has(name) || !value || value.startsWith('--')) throw Error(usage);
    values.set(name, value);
  }
  const runId = values.get('--run')!;
  if (runId.length !== 36 || !uuid.test(runId)) throw Error(usage);
  if (action === 'revoke') {
    const id = values.get('--grant-id')!;
    if (id.length !== 32 || !grantId.test(id)) throw Error(usage);
    try {
      const record = `${id}.json`;
      const revoked = process.platform === 'win32'
        ? windowsTrust({ action: 'revoke', run: runId, record }) === 'true'
        : withStore(runId, false, dir => dir.remove(record)) ?? false;
      return { runId, grantId: id, revoked };
    } catch { throw Error('Cannot revoke event read grant'); }
  }
  const permission = values.get('--permission')!, session = values.get('--session')!;
  if (!key.test(permission) || !key.test(session)) throw Error(usage);
  const path = absolute(values.get('--output')!);
  const windows = process.platform === 'win32';
  const output = windows ? undefined : openDirectory(dirname(path), true);
  try {
    if (windows && windowsTrust({ action: 'check', ticket: path }) !== 'true') throw unsafe();
    await confirm(runId, permission, session, path);
    const token = randomBytes(32).toString('hex');
    const id = sha(token).slice(0, 32), name = `${id}.json`;
    const verifier = sha([format, token, runId, permission, session].join('\0'));
    try {
      const grant = JSON.stringify({ format, runId, permission, session, verifier });
      if (output) {
        withStore(runId, true, dir => {
          dir.writeNew(name, grant);
          try { output.writeNew(basename(path), token); }
          catch (error) { dir.remove(name); throw error; }
        });
      } else if (windowsTrust({ action: 'grant', run: runId, record: name, ticket: path, token, grant }) !== 'true') {
        throw unsafe();
      }
    } catch { throw Error('Cannot publish event read grant and private new ticket file'); }
    return { runId, grantId: id };
  } finally { output?.close(); }
}
