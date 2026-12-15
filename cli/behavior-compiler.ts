// SPDX-License-Identifier: MIT
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { dirname, isAbsolute, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { gunzipSync } from 'node:zlib';
import { downloadPinned, ensurePrivateDirectory } from './engine-store';
import { currentUserProfile } from './trust';

// Pin the native compiler, not the npm JS launcher. Archive integrity was
// independently checked against the matching platform SHA-512 in bun.lock.
const version = '7.0.2';
const windows = process.platform === 'win32';
const platform = `${process.platform}-${process.arch}`;
const name = `typescript-${platform}`;
export const compilerName = windows ? 'tsc.exe' : 'tsc';
const archive = {
  path: 'typescript.tgz', url: `https://registry.npmjs.org/@typescript/${name}/-/${name}-${version}.tgz`,
  size: windows ? 9776626 : 9669334,
  sha256: windows ? '61fc4e141d2bc687db580e71bbfa63b9c209f0310645d82ca1b457eb3a24fd19'
                  : '7ecad6f67377e831856367ab062ef394f21506a611405bf8ac0ff039348637d3',
};
const compilerBytes = windows ? 24520544 : 24101026;
const compilerHash = windows ? 'f9ecfbdc93753d2c972d66a8d0d75f5bd737fd4a5f88b422d9091ea282bcb2c7'
                             : '4f2de678286401759b3fb4475bafe35b8f32b4b3a07d92642bbf37eadc9b34a4';
const inputs = [
  [compilerName, compilerBytes, compilerHash],
  ['lib.d.ts', 953, '0e6477e5049e579cc5de741a70ac91235252edc0468b2e569f22de9db3357786'],
  ['lib.es5.d.ts', 218947, '6388847232654d7fcbed7fe89ea511a65ad1f5104b41e905c43f90910e1408b6'],
] as const;
type Compiler = ReadonlyMap<string, Buffer>;
const hash = (bytes: Buffer) => createHash('sha256').update(bytes).digest('hex');

// Never resolve package.json, run install scripts, or require project code.
// Read only a bounded regular file and use the very bytes we authenticate.
function pinnedFile(path: string, size: number, expected: string): Buffer | undefined {
  const entry = fs.lstatSync(path, { throwIfNoEntry: false });
  if (!entry?.isFile() || entry.size !== size) return;
  const fd = fs.openSync(path, fs.constants.O_RDONLY | (process.platform === 'win32' ? 0 : fs.constants.O_NOFOLLOW | fs.constants.O_NONBLOCK));
  try {
    const opened = fs.fstatSync(fd);
    if (!opened.isFile() || opened.size !== size || opened.dev !== entry.dev || opened.ino !== entry.ino) return;
    const bytes = Buffer.allocUnsafe(size);
    for (let offset = 0; offset < size;) {
      const count = fs.readSync(fd, bytes, offset, size - offset, offset);
      if (!count) return;
      offset += count;
    }
    if (hash(bytes) === expected) return bytes;
  } finally { fs.closeSync(fd); }
}

function snapshot(dir: string): Compiler | undefined {
  const files = new Map<string, Buffer>();
  for (const [file, size, sha256] of inputs) {
    const bytes = pinnedFile(join(dir, file), size, sha256);
    if (!bytes) return;
    files.set(file, bytes);
  }
  return files;
}

function install(stage: string): void {
  downloadPinned(stage, [archive], 60_000);
  const path = join(stage, archive.path);
  const compressed = pinnedFile(path, archive.size, archive.sha256);
  if (!compressed) throw Error('TypeScript archive integrity mismatch');
  const tar = gunzipSync(compressed, { maxOutputLength: 28 * 1024 * 1024 });
  // Only the pinned npm tarball reaches here. Never unpack paths or links.
  const wanted = new Map([['package/LICENSE', 'LICENSE'], ['package/NOTICE.txt', 'NOTICE.txt']]);
  for (const [file] of inputs) wanted.set(`package/lib/${file}`, file);
  for (let pos = 0; pos + 512 <= tar.length && tar[pos];) {
    const name = tar.toString('ascii', pos, pos + 100).split('\0')[0]!;
    const length = parseInt(tar.toString('ascii', pos + 124, pos + 136), 8);
    const start = pos + 512;
    if (!Number.isSafeInteger(length) || length < 0 || start + length > tar.length) throw Error('invalid TypeScript archive');
    const destination = wanted.get(name);
    if (destination && tar[pos + 156] === 48) {
      const bytes = tar.subarray(start, start + length);
      fs.writeFileSync(join(stage, destination), bytes, { mode: 0o600, flag: 'wx' });
      wanted.delete(name);
    }
    pos = start + Math.ceil(length / 512) * 512;
  }
  if (wanted.size) throw Error('missing files in TypeScript archive');
  fs.unlinkSync(path);
}

function cachedCompiler(): Compiler {
  const root = join(currentUserProfile(), '.domiro');
  const parent = join(root, 'typescript-v1');
  for (const dir of [root, parent]) ensurePrivateDirectory(dir);
  const target = join(parent, `${version}-${platform}`);
  if (!fs.lstatSync(target, { throwIfNoEntry: false })) {
    const stage = fs.mkdtempSync(join(parent, '.download-'));
    try {
      install(stage);
      try { fs.renameSync(stage, target); }
      catch (error) { if (!fs.lstatSync(target, { throwIfNoEntry: false })) throw error; }
    } finally { fs.rmSync(stage, { recursive: true, force: true }); }
  }
  ensurePrivateDirectory(target);
  const bytes = snapshot(target);
  if (!bytes) throw Error(`TypeScript cache integrity mismatch: ${target}`);
  return bytes;
}

function locate(projectRoot?: string): Compiler {
  const explicit = process.env.DOMIRO_TYPESCRIPT_ROOT;
  const local = (root: string) => snapshot(join(root, 'lib'));
  const native = (modules: string) => join(modules, '@typescript', name);
  if (explicit !== undefined) {
    if (!isAbsolute(explicit)) throw Error('DOMIRO_TYPESCRIPT_ROOT must be absolute');
    const bytes = local(explicit) ?? local(native(join(explicit, 'node_modules'))) ??
      (/[\\/]typescript[\\/]*$/.test(explicit) ? local(native(dirname(explicit))) : undefined);
    if (!bytes) throw Error(`DOMIRO_TYPESCRIPT_ROOT requires the official @typescript/${name}@${version}`);
    return bytes;
  }
  const here = dirname(fileURLToPath(import.meta.url));
  const candidates = new Set<string>();
  for (const base of [projectRoot, here]) {
    if (!base) continue;
    for (let dir = base; dirname(dir) !== dir; dir = dirname(dir)) {
      const modules = join(dir, 'node_modules');
      candidates.add(native(modules));
      candidates.add(native(join(modules, 'typescript/node_modules')));
    }
  }
  for (const root of candidates) {
    const bytes = local(root);
    if (bytes) return bytes;
  }
  try { return cachedCompiler(); }
  catch (error) {
    throw Error(`Cannot load typescript@${version}: ${error instanceof Error ? error.message : error}. ` +
      `For offline use set DOMIRO_TYPESCRIPT_ROOT to the absolute package directory.`);
  }
}

let compiler: Compiler | undefined;
export function behaviorCompiler(projectRoot?: string): Compiler {
  if (platform !== 'win32-x64' && platform !== 'linux-x64')
    throw Error(`Unsupported TypeScript behavior platform: ${platform}`);
  return compiler ??= locate(projectRoot);
}
