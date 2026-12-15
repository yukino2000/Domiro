import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { dirname, join } from 'node:path';
import { type SceneInspection } from './assets';
import { behaviorBinDir, planAuthoredBehavior, type BehaviorCapabilityInventory } from './behavior';
import { isRecord } from './settings';
import { captureProjectDirectory } from './project-identity';
import { selectEngineInventory, type EngineInventoryFile } from './engine-store';

export const behaviorSourceFile = 'behavior.source.json';
export const behaviorComponentFile = process.platform === 'win32' ? 'domiro-behavior-runtime.dll' : 'libdomiro-behavior-runtime.so';
export const behaviorReleaseFormat = 'domiro.app.behavior/1';
export const behaviorSourceLimit = 2 * 1024 * 1024;
const componentLimit = 512 * 1024 * 1024;

export type EngineFile = { component: string; size: number; digest: string; files: readonly EngineInventoryFile[] };

// The web component can be much larger than the authored project. Never keep it
// in the source buffers retained across preview refreshes.
export function resolveEngine(web: boolean): EngineFile {
  const { directory, files } = selectEngineInventory(behaviorBinDir, web ? 'web' : 'js');
  const pin = files.find(file => file.path === behaviorComponentFile);
  if (!pin || pin.size > componentLimit) throw Error('invalid Domiro behavior engine component pin');
  return { component: join(directory, pin.path), size: pin.size, digest: pin.sha256, files };
}

export type ReleasedBehavior = {
  descriptor: { format: typeof behaviorReleaseFormat; source: typeof behaviorSourceFile; sha256: string; componentSha256: string };
  source: string;
  component: string;
};

function withBoundedFile<T>(path: string, limit: number, read: (fd: number, size: number) => T): T {
  const entry = fs.lstatSync(path);
  if (!entry.isFile() || entry.size > limit) throw Error(`${path}: expected a regular file of at most ${limit} bytes`);
  const fd = fs.openSync(path, fs.constants.O_RDONLY | (fs.constants.O_NOFOLLOW ?? 0) | (fs.constants.O_NONBLOCK ?? 0));
  try {
    const opened = fs.fstatSync(fd);
    if (!opened.isFile() || opened.size > limit || opened.dev !== entry.dev || opened.ino !== entry.ino) {
      throw Error(`${path}: file changed while opening`);
    }
    return read(fd, opened.size);
  } finally {
    fs.closeSync(fd);
  }
}

export function boundedRegularFile(path: string, limit: number): Buffer {
  return withBoundedFile(path, limit, (fd, size) => {
    const bytes = Buffer.allocUnsafe(size + 1);
    let offset = 0;
    while (offset < bytes.length) {
      const n = fs.readSync(fd, bytes, offset, bytes.length - offset, null);
      if (!n) break;
      offset += n;
    }
    if (offset !== size) throw Error(`${path}: file size changed while reading`);
    return bytes.subarray(0, offset);
  });
}

/** Reuse one read buffer across a synchronous pass over a published inventory.
 * Verify exact length, including EOF, without allocating another scene or DLL. */
export function createFileVerifier() {
  const chunk = Buffer.allocUnsafe(128 * 1024);
  return (path: string, expectedSize: number, digest: string) =>
    withBoundedFile(path, expectedSize, (fd, size) => {
      if (size !== expectedSize) return false;
      const hash = createHash('sha256');
      let remaining = size;
      while (remaining) {
        const n = fs.readSync(fd, chunk, 0, Math.min(remaining, chunk.length), null);
        if (!n) return false;
        hash.update(chunk.subarray(0, n));
        remaining -= n;
      }
      return fs.readSync(fd, chunk, 0, 1, null) === 0 && hash.digest('hex') === digest;
    });
}

export const contentDigest = (input: string | Uint8Array): string => createHash('sha256').update(input).digest('hex');
export const isDigest = (value: unknown): value is string => typeof value === 'string' && /^[a-f0-9]{64}$/.test(value);

export function readPackedBehaviorSource(directory: string, descriptor: unknown): Buffer {
  const source = join(directory, behaviorSourceFile);
  if (!isRecord(descriptor) || descriptor.source !== behaviorSourceFile || !isDigest(descriptor.sha256))
    throw Error(`${source}: invalid behavior source descriptor`);
  const bytes = boundedRegularFile(source, behaviorSourceLimit);
  if (contentDigest(bytes) !== descriptor.sha256) throw Error(`${source}: behavior source digest changed before validation`);
  return bytes;
}

/** Validate authored JS with the installed compile-only host, without evaluating factories. */
export function compileReleasedBehavior(canonicalRoot: string, group: unknown, scene: SceneInspection,
  inventory: BehaviorCapabilityInventory, select: () => EngineFile): ReleasedBehavior | undefined {
  if (group === undefined) return undefined;
  const {root, recheck} = captureProjectDirectory(canonicalRoot, 'behavior preparation');
  if (root !== canonicalRoot) throw Error('release compilation requires the canonical authored project root');
  const { input } = planAuthoredBehavior(root, scene.projectId, group, scene, false, inventory);
  const source = JSON.stringify(input) + '\n';
  if (Buffer.byteLength(source) > behaviorSourceLimit) throw Error('compiled behavior source request exceeds 2 MiB');
  const windows = process.platform === 'win32';
  const { component, digest: componentSha256 } = select();
  const directory = dirname(component);
  const compiler = join(directory, windows ? 'domiro-behavior.exe' : 'domiro-behavior');
  if (!fs.lstatSync(compiler, { throwIfNoEntry: false })?.isFile()) throw Error(`missing installed behavior compiler: ${compiler}`);
  recheck();
  const child = spawnSync(compiler, ['--compile-v1'], {
    cwd: directory, input: source, encoding: 'utf8', shell: false, windowsHide: true, timeout: 30_000,
    maxBuffer: 16 * 1024 * 1024, env: windows ? { SystemRoot: process.env.SystemRoot } : {},
  });
  if (child.error) throw child.error;
  let result: unknown;
  try { result = JSON.parse(child.stdout); } catch { /* invalid host response */ }
  if (child.status !== 0) {
    const diagnostic = isRecord(result) && isRecord(result.error) ? result.error : child.stderr.trim();
    // A single source module can be mounted on several models. Report all its
    // authored mounts rather than guessing which instance a syntax error affects.
    const mounts = isRecord(diagnostic) && typeof diagnostic.source === 'string'
      ? input.behaviors.filter(binding => binding.label === diagnostic.source).map(binding => binding.model)
      : [];
    const context = mounts.length ? ` for models ${JSON.stringify(mounts)}` : '';
    throw Error(`behavior compilation failed (${child.status ?? child.signal})${context}: ${JSON.stringify(diagnostic)}`);
  }
  if (!isRecord(result) || result.format !== 'domiro.behavior.bytecode/1' || result.releaseId !== input.releaseId ||
    !Array.isArray(result.bindings) || result.bindings.length !== input.behaviors.length) {
    throw Error('installed behavior compiler returned an invalid release');
  }
  const bindings = result.bindings;
  for (const [i, { model, label, source: text }] of input.behaviors.entries()) {
    const binding: unknown = bindings[i];
    if (!isRecord(binding) || binding.model !== model || binding.label !== label || binding.sourceSha256 !== contentDigest(text)) {
      throw Error('installed behavior compiler did not validate the exact authored source bindings');
    }
  }
  recheck();
  return { descriptor: { format: behaviorReleaseFormat, source: behaviorSourceFile, sha256: contentDigest(source), componentSha256 }, source, component };
}
