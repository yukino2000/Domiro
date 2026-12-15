import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { isAbsolute, join, posix } from 'node:path';
import { fileURLToPath } from 'node:url';
import { engineFiles, isEngineNoticeName, parseEngineCatalogue } from '../packaging/engine-catalogue.cjs';
import { cefArchive, cefMember } from '../packaging/cef-archive.cjs';
import { currentUserProfile } from './trust';

export type EngineKind = 'js' | 'web';
export type EngineInventoryFile = Readonly<{ path: string; size: number; sha256: string }>;
export type EnginePin = EngineInventoryFile & { url: string };
type InstalledCatalogue = { platforms: Record<string, Partial<Record<EngineKind, { files: EnginePin[] }>>> };
export type EngineSelection = { directory: string; files: readonly EngineInventoryFile[] };
export const engineNoticeDirectory = 'licenses/domiro-behavior';
const catalogueSizeLimit = 1024 * 1024;
const platform = `${process.platform}-${process.arch}`;
const windows = process.platform === 'win32';
const noFollow = windows ? 0 : fs.constants.O_NOFOLLOW;

function openRegular(path: string): number {
  const entry = fs.lstatSync(path);
  if (!entry.isFile()) throw Error(`expected a regular engine file: ${path}`);
  const fd = fs.openSync(path, fs.constants.O_RDONLY | noFollow);
  try {
    const opened = fs.fstatSync(fd);
    if (opened.isFile() && opened.dev === entry.dev && opened.ino === entry.ino) return fd;
    throw Error(`engine file changed while opening: ${path}`);
  } catch (error) {
    fs.closeSync(fd);
    throw error;
  }
}

function installedCatalogue(binDir: string, kind: EngineKind): InstalledCatalogue {
  const path = join(binDir, 'engines.json');
  if (!fs.lstatSync(path, { throwIfNoEntry: false })) {
    throw Error(`No installed Domiro engine catalogue at ${path}; ${kind} authoring needs a catalogue from this Domiro distribution`);
  }
  const fd = openRegular(path);
  let input: unknown;
  try {
    const bytes = Buffer.allocUnsafe(catalogueSizeLimit + 1);
    let size = 0;
    while (size < bytes.length) {
      const n = fs.readSync(fd, bytes, size, bytes.length - size, null);
      if (n === 0) break;
      size += n;
    }
    if (size > catalogueSizeLimit) throw Error('engine catalogue exceeds 1 MiB');
    input = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes.subarray(0, size)));
  } finally {
    fs.closeSync(fd);
  }
  return parseEngineCatalogue(input, { allowFile: true, allowBundled: true }) as InstalledCatalogue;
}

export function engineNotices(binDir: string): string[] {
  const licenses = join(binDir, 'licenses');
  const directory = join(binDir, engineNoticeDirectory);
  if (!fs.lstatSync(licenses).isDirectory() || !fs.lstatSync(directory).isDirectory()) {
    throw Error(`expected engine notice directory: ${directory}`);
  }
  const entries = fs.readdirSync(directory, { withFileTypes: true });
  const names = entries.map(entry => entry.name).sort();
  if (!names.length || entries.some(entry => !entry.isFile() || !isEngineNoticeName(entry.name)) ||
      new Set(names.map(name => name.toLowerCase())).size !== names.length) {
    throw Error(`invalid engine notice inventory: ${directory}`);
  }
  return names;
}

// Hash and optionally copy using bounded buffers, including large web-engine files.
export function digestEngineFile(path: string, expectedSize?: number, output?: string): { size: number; sha256: string } {
  const input = openRegular(path);
  try {
    const size = fs.fstatSync(input).size;
    if (!Number.isSafeInteger(size) || size <= 0 || (expectedSize !== undefined && size !== expectedSize)) {
      throw Error(`size mismatch for engine file: ${path}`);
    }
    const dest = output === undefined ? undefined : fs.openSync(output, 'wx', 0o600);
    try {
      const hash = createHash('sha256');
      const buffer = Buffer.allocUnsafe(Math.min(1024 * 1024, size));
      let total = 0;
      for (;;) {
        const n = fs.readSync(input, buffer, 0, buffer.length, null);
        if (!n) break;
        total += n;
        if (total > size) throw Error(`size mismatch for engine file: ${path}`);
        hash.update(buffer.subarray(0, n));
        if (dest !== undefined) {
          for (let pos = 0; pos < n;) {
            const wrote = fs.writeSync(dest, buffer, pos, n - pos);
            if (!wrote) throw Error(`could not write engine file: ${output}`);
            pos += wrote;
          }
        }
      }
      if (total !== size) throw Error(`size mismatch for engine file: ${path}`);
      return { size, sha256: hash.digest('hex') };
    } finally {
      if (dest !== undefined) fs.closeSync(dest);
    }
  } finally {
    fs.closeSync(input);
  }
}

function engineTreeEntry(path: string, directory: boolean): fs.Stats {
  const stat = fs.lstatSync(path);
  const canonical = fs.realpathSync.native(path);
  if ((directory ? !stat.isDirectory() : (!stat.isFile() || stat.nlink !== 1)) ||
      (!windows && (stat.uid !== process.geteuid?.() || (stat.mode & 0o077) !== 0)) ||
      (windows ? canonical.toLowerCase() !== path.toLowerCase() : canonical !== path)) {
    throw Error(`unsafe engine cache entry: ${path}`);
  }
  return stat;
}

export function ensurePrivateDirectory(path: string): void {
  try { fs.mkdirSync(path, { mode: 0o700 }); }
  catch (error) { if ((error as NodeJS.ErrnoException).code !== 'EEXIST') throw error; }
  engineTreeEntry(path, true);
}

// The catalogue parser validates the paths and exact mandatory kind-specific
// inventory. Derive the closed directory tree from those validated paths.
function engineLayout(pins: readonly EngineInventoryFile[]): Map<string, Set<string>> {
  const inventory = new Map<string, Set<string>>();
  for (const pin of pins) {
    for (let leaf = pin.path;;) {
      const parent = posix.dirname(leaf);
      let names = inventory.get(parent);
      if (!names) inventory.set(parent, names = new Set());
      names.add(posix.basename(leaf));
      if (parent === '.') break;
      leaf = parent;
    }
  }
  return inventory;
}

function verifyEngineTree(dir: string, pins: EngineInventoryFile[], authenticate = true): void {
  const { compiler, webHost } = engineFiles(platform);
  for (const [relative, expected] of [...engineLayout(pins)].sort(([a], [b]) => a < b ? -1 : a > b ? 1 : 0)) {
    const path = join(dir, relative);
    engineTreeEntry(path, true);
    const entries = fs.readdirSync(path);
    if (entries.length !== expected.size || entries.some(name => !expected.has(name))) {
      throw Error(`unexpected file inventory in engine cache: ${path}`);
    }
  }
  for (const pin of pins) {
    const file = join(dir, pin.path);
    const stat = engineTreeEntry(file, false);
    if (!windows && (pin.path === compiler || pin.path === webHost) && (stat.mode & 0o7100) !== 0o100)
      throw Error(`engine executable requires owner execute and no special mode bits: ${file}`);
    if (stat.size !== pin.size) throw Error(`size mismatch for engine file: ${file}`);
    if (authenticate && digestEngineFile(file, pin.size).sha256 !== pin.sha256) {
      throw Error(`SHA-256 mismatch for engine file: ${file}`);
    }
  }
}

// CLI authoring APIs are synchronous. Stream HTTPS in a clean, short-lived
// invocation of the same installed JS runtime rather than buffering payloads.
const httpsDownloader = String.raw`
import { createHash } from 'node:crypto';
import { closeSync, openSync, readFileSync, writeSync } from 'node:fs';
const { pins, timeout } = JSON.parse(readFileSync(0, 'utf8'));
const signal = AbortSignal.timeout(timeout);
for (const { path, url, size, sha256 } of pins) {
  try {
    let source = new URL(url), response;
    const origin = source.origin;
    for (let redirects = 0; ; ++redirects) {
      if (source.protocol !== 'https:' || source.username || source.password || source.hash) throw Error('unsafe HTTPS URL');
      response = await fetch(source, { redirect: 'manual', signal, headers: { 'Accept-Encoding': 'identity' } });
      if (![301, 302, 303, 307, 308].includes(response.status)) break;
      await response.body?.cancel();
      const location = response.headers.get('location');
      if (!location || redirects >= 5 || /[\x00-\x20\x7f\\#]/.test(location)) throw Error('invalid HTTPS redirect');
      source = new URL(location, source);
      if (source.origin !== origin) throw Error('cross-origin HTTPS redirect');
    }
    const encoding = response.headers.get('content-encoding'), length = response.headers.get('content-length');
    if (response.status !== 200 || !response.body || (encoding !== null && encoding !== 'identity')) {
      await response.body?.cancel();
      throw Error('unexpected HTTPS response (' + response.status + ')');
    }
    if (length !== null && (!/^\d+$/.test(length) || Number(length) !== size)) {
      await response.body.cancel();
      throw Error('size mismatch');
    }
    const fd = openSync(path, 'wx', 0o600);
    try {
      const hash = createHash('sha256');
      let total = 0;
      for await (const bytes of response.body) {
        total += bytes.byteLength;
        if (total > size) throw Error('size exceeds pin');
        hash.update(bytes);
        for (let pos = 0; pos < bytes.byteLength;) {
          const wrote = writeSync(fd, bytes, pos, bytes.byteLength - pos);
          if (!wrote) throw Error('could not write download');
          pos += wrote;
        }
      }
      if (total !== size) throw Error('size mismatch');
      if (hash.digest('hex') !== sha256) throw Error('SHA-256 mismatch');
    } finally { closeSync(fd); }
  } catch (error) {
    // Network exceptions can contain signed URLs; report their code, not the URL.
    console.error(path + ': ' + (error.code ?? (error.name === 'Error' ? error.message : error.name)));
    process.exit(1);
  }
}
`;

export function downloadPinned(dir: string, pins: EnginePin[], timeout = 1_200_000): void {
  const args = process.versions.bun
    ? ['--no-env-file', '--no-install', '--eval', httpsDownloader]
    : ['--input-type=module', '--eval', httpsDownloader];
  const result = spawnSync(process.execPath, args, {
    cwd: dir, env: { HOME: dir, ...(windows ? { SystemRoot: process.env.SystemRoot, USERPROFILE: dir } : {}) },
    input: JSON.stringify({ pins, timeout }), encoding: 'utf8', maxBuffer: 16 * 1024, timeout: timeout + 10_000, windowsHide: true,
  });
  if (result.error || result.status !== 0) {
    throw Error(`HTTPS download failed: ${result.error?.message ?? (result.stderr?.trim() || result.status || result.signal)}`);
  }
}

// The full SDK is authenticated before tar sees it. Extract only fixed members,
// not executable development tools or a setuid sandbox helper.
function stageCef(dir: string, pins: EnginePin[]): void {
  const archive = cefArchive(platform);
  const members = pins.map(pin => cefMember(platform, pin.path));
  const system = windows ? process.env.DOMIRO_SYSTEM_DIRECTORY : '/usr/bin';
  if (!system || !isAbsolute(system)) throw Error('Use the Domiro launcher to locate system tar');
  const tar = join(system, windows ? 'tar.exe' : 'tar');
  const scratch = fs.mkdtempSync(join(dir, '.cef-'));
  try {
    downloadPinned(scratch, [{ ...archive, path: 'cef.tar.bz2' }]);
    const result = spawnSync(tar, ['-xf', 'cef.tar.bz2', '--strip-components=1', ...members], {
      cwd: scratch, windowsHide: true, timeout: 600_000, encoding: 'utf8',
      env: { PATH: system, ...(windows ? { SystemRoot: process.env.SystemRoot } : {}) },
    });
    if (result.error || result.status !== 0) {
      throw Error(`CEF extraction requires system tar with bzip2: ${result.error?.message ?? result.stderr}`);
    }
    for (const pin of pins) {
      const from = join(scratch, cefMember(platform, pin.path).slice(archive.root.length + 1));
      const info = digestEngineFile(from, pin.size);
      if (info.sha256 !== pin.sha256) throw Error(`CEF digest mismatch: ${pin.path}`);
      fs.renameSync(from, join(dir, pin.path));
    }
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }
}

function stageEngine(dir: string, pins: EnginePin[], binDir: string, kind: EngineKind): void {
  const parents = [...engineLayout(pins).keys()].filter(path => path !== '.').sort();
  for (const parent of parents) ensurePrivateDirectory(join(dir, parent));
  const remote: EnginePin[] = [];
  const cef: EnginePin[] = [];
  for (const pin of pins) {
    if (pin.url === `bundle:${kind}/${pin.path}`) {
      const source = join(binDir, 'components', pin.path);
      if (digestEngineFile(source, pin.size, join(dir, pin.path)).sha256 !== pin.sha256) {
        throw Error(`Bundled component digest mismatch: ${pin.path}`);
      }
      continue;
    }
    if (kind === 'web' && pin.url === cefArchive(platform).url) { cef.push(pin); continue; }
    const url = new URL(pin.url);
    if (url.protocol === 'https:') { remote.push(pin); continue; }
    const path = fileURLToPath(url);
    if (!isAbsolute(path) || /^[/\\]{2}/.test(path) || /^[/\\]{2}/.test(fs.realpathSync.native(path))) {
      throw Error(`engine mirror must be an absolute local file: ${pin.path}`);
    }
    if (digestEngineFile(path, pin.size, join(dir, pin.path)).sha256 !== pin.sha256) {
      throw Error(`SHA-256 mismatch for engine file: ${pin.path}`);
    }
  }
  if (remote.length) downloadPinned(dir, remote);
  if (cef.length) stageCef(dir, cef);
  if (!windows) {
    const { compiler, webHost } = engineFiles(platform);
    for (const pin of pins) fs.chmodSync(join(dir, pin.path), pin.path === compiler || pin.path === webHost ? 0o500 : 0o400);
  }
  // The streamed copies are already authenticated; verify the staged layout before publish.
  verifyEngineTree(dir, pins, false);
}

export function selectEngine(binDir: string, kind: EngineKind): string {
  return selectEngineInventory(binDir, kind).directory;
}

export function selectEngineInventory(binDir: string, kind: EngineKind): EngineSelection {
  return selectInventoryInProfile(binDir, kind, currentUserProfile);
}

// Profile provider is injectable for isolated tests; the CLI uses the OS login identity.
export function selectEngineInProfile(binDir: string, kind: EngineKind, profile: () => string): string {
  return selectInventoryInProfile(binDir, kind, profile).directory;
}

function selectInventoryInProfile(binDir: string, kind: EngineKind, profile: () => string): EngineSelection {
  const extension = installedCatalogue(binDir, kind).platforms[platform]?.[kind];
  if (!extension) throw Error(`Domiro engine ${kind} is not available in the installed catalogue for ${platform}`);
  const pins = [...extension.files].sort((a, b) => a.path < b.path ? -1 : a.path > b.path ? 1 : 0);
  const cacheKey = createHash('sha256').update(JSON.stringify([kind, pins.map(({ path, size, sha256 }) =>
    [path, size, sha256])])).digest('hex');
  const root = join(fs.realpathSync.native(profile()), '.domiro');
  const version = join(root, 'engines-v1');
  const target = join(version, platform);
  for (const parent of [root, version, target]) ensurePrivateDirectory(parent);
  const dir = join(target, cacheKey);
  const result: EngineSelection = {
    directory: dir,
    files: Object.freeze(pins.map(({ path, size, sha256 }) => Object.freeze({ path, size, sha256 }))),
  };
  if (fs.lstatSync(dir, { throwIfNoEntry: false })) {
    verifyEngineTree(dir, pins);
    return result;
  }
  const stage = fs.mkdtempSync(join(target, '.download-'));
  try {
    stageEngine(stage, pins, binDir, kind);
    // Same-filesystem rename exposes the complete set at once. A concurrent winner is
    // nonempty, so the rename cannot replace it; accept only after re-authenticating it.
    try { fs.renameSync(stage, dir); }
    catch (error) {
      if (!fs.lstatSync(dir, { throwIfNoEntry: false })) throw error;
      verifyEngineTree(dir, pins);
    }
    return result;
  } finally {
    fs.rmSync(stage, { recursive: true, force: true });
  }
}
