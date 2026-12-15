import { spawn, spawnSync } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import { constants } from 'node:fs';
import { lstat, mkdir, open, readdir, realpath, rename, unlink } from 'node:fs/promises';
import { createConnection } from 'node:net';
import { basename, dirname, isAbsolute, join, resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { cliBinDir, nativeExecutable, runtimeTimeout, supportsDesktopSurfaces } from './runtime-paths';
import { currentUserProfile } from './trust';
import { eventGrantCommand, readEventTicket } from './event-grants';
import { connectStdio, openDuplex, type ConnectOptions } from './run-connect';
import { actionError, actionRecord, isActionTerminal, type InvokeAction } from './action-lifecycle';
import { nativeFrameBindingsRequired, nativeFrameHeadlessError, nativePublisher, readNativeFrameDescriptor,
  validateNativeFrameHostBindings } from './native-frame-release';
import { boundedRegularFile, readPackedBehaviorSource } from './release-behavior';
import { hasSurfaceInputCapabilities, packedBehaviorHasSurfaceInput, primaryCanvasNeedsInputComponents,
  sceneHasPrimaryCanvas } from './surface-input';

const windows = process.platform === 'win32';
const uuid = /^[\da-f]{8}-[\da-f]{4}-4[\da-f]{3}-[89ab][\da-f]{3}-[\da-f]{12}$/;
const requestLimit = 64 * 1024;
const manifestLimit = 256 * 1024;
const recordLimit = manifestLimit + 128;
const frameProfileByteLimit = 8 * 1024 * 1024;
const frameProfileGroupLimit = 12_000;
const frameProfileFormats = ['domiro.frame-profile/1', 'domiro.frame-profile/2'];
const responseLimit = 512 * 1024;
const rpcTimeout = 2_000;
const startupTimeout = 5_000;

const object = (value: unknown): value is Record<string, unknown> =>
  value !== null && typeof value === 'object' && !Array.isArray(value);
const nonempty = (value: unknown): value is string => typeof value === 'string' && value.trim() !== '';
const validRunId = (id: string) => id.length === 36 && uuid.test(id);
const errorCode = (error: unknown) => (error as NodeJS.ErrnoException | undefined)?.code;
const message = (error: unknown) => error instanceof Error ? error.message : String(error);

function checkRunId(id: string) {
  if (!validRunId(id)) throw Error('Invalid Run ID: expected a lowercase UUID from domiro run or runs list');
}

// Bounded even for a file that grows after stat. Linux must not follow symlinks or block on a FIFO.
async function readBoundedFile(path: string, limit: number, snapshot = false): Promise<Buffer> {
  if (!(await lstat(path)).isFile()) throw Error('expected a regular file, not a link');
  const flags = constants.O_RDONLY | (windows ? 0 : constants.O_NOFOLLOW | constants.O_NONBLOCK);
  const file = await open(path, flags);
  try {
    const stat = await file.stat();
    if (!stat.isFile()) throw Error('expected a regular file');
    if (stat.size > limit) throw Error(`file exceeds ${limit} bytes`);
    const data = Buffer.allocUnsafe(stat.size + (snapshot ? 0 : 1));
    let length = 0;
    while (length < data.length) {
      const { bytesRead } = await file.read(data, length, data.length - length, length);
      if (bytesRead === 0) break;
      length += bytesRead;
    }
    if (!snapshot && length === data.length) throw Error('file grew while being read');
    return data.subarray(0, length);
  } finally {
    await file.close();
  }
}

async function readJsonFile(path: string, limit: number): Promise<unknown> {
  return JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(await readBoundedFile(path, limit)));
}

interface RunRecord { runId: string; projectId: string }

/** Local filesystem boundary. Callers never supply a socket path from a registry record. */
export class RunRegistry {
  private constructor(private readonly root: string) {}

  static async open(root?: string): Promise<RunRegistry> {
    const uid = process.getuid?.();
    if (!windows && (process.platform !== 'linux' || uid === undefined)) {
      throw Error(`Run control is not supported on ${process.platform}`);
    }
    // Fixed, short Linux path (not TMPDIR, HOME, or a project-controlled environment setting).
    const base = root ?? (windows ? join(currentUserProfile(), '.domiro-runs') : `/tmp/domiro-run-${uid}`);
    if (!isAbsolute(base)) throw Error('Run registry path must be absolute');
    try {
      await mkdir(base, { mode: 0o700 });
    } catch (error) {
      if (errorCode(error) !== 'EEXIST') throw error;
    }
    const stat = await lstat(base);
    if (!stat.isDirectory() || (!windows && (stat.uid !== uid || (stat.mode & 0o777) !== 0o700))) {
      throw Error(`Unsafe Run registry ${base}: expected a private directory${windows ? '' : ' owned by the current uid (0700)'}`);
    }
    return new RunRegistry(base);
  }

  endpoint(runId: string): string {
    checkRunId(runId);
    const path = windows ? `\\\\.\\pipe\\domiro-${runId}` : join(this.root, `${runId}.sock`);
    if (!windows && Buffer.byteLength(path) > 107) throw Error('Run socket path exceeds the Linux Unix-socket limit');
    return path;
  }

  private file(runId: string) {
    checkRunId(runId);
    return join(this.root, `${runId}.json`);
  }

  async read(runId: string): Promise<RunRecord | undefined> {
    const file = this.file(runId);
    try {
      const record = await readJsonFile(file, recordLimit);
      if (object(record) && record.runId === runId && nonempty(record.projectId)) {
        return { runId, projectId: record.projectId };
      }
    } catch (error) {
      if (errorCode(error) === 'EACCES' || errorCode(error) === 'EPERM') throw error;
      // Stale/malformed records are not evidence of a live Run.
    }
  }

  private async ids(): Promise<string[]> {
    return (await readdir(this.root, { withFileTypes: true }))
      .filter(entry => entry.isFile() && entry.name.endsWith('.json'))
      .map(entry => entry.name.slice(0, -5))
      .filter(validRunId)
      .sort();
  }

  async discover() {
    const ids = await this.ids();
    const runs: Record<string, unknown>[] = [];
    // Limit simultaneous connections, so many stale registrations don't exhaust file handles.
    for (let index = 0; index < ids.length; index += 8) {
      const batch = await Promise.all(ids.slice(index, index + 8).map(async runId => {
        try {
          const record = await this.read(runId);
          return record && ready(await exchange(this.endpoint(runId), runId, 'runs.status', {}), record);
        } catch { return undefined; }
      }));
      for (const run of batch) if (run) runs.push(run);
    }
    return { runs };
  }

  async publish(record: RunRecord): Promise<void> {
    const file = this.file(record.runId);
    const temporary = join(this.root, `${randomUUID()}.tmp`);
    const json = JSON.stringify(record);
    if (Buffer.byteLength(json) > recordLimit) throw Error('Run identity is too large for the registry');
    const output = await open(temporary, 'wx', 0o600);
    try {
      try { await output.writeFile(json); } finally { await output.close(); }
      await rename(temporary, file);
    } catch (error) {
      await unlink(temporary).catch(() => {});
      throw error;
    }
  }

  async remove(runId: string): Promise<void> {
    await unlink(this.file(runId)).catch(error => {
      if (errorCode(error) !== 'ENOENT') throw error;
    });
  }
}

class RunTransportError extends Error {}

function exchange(endpoint: string, runId: string, method: string, params: object, timeout = rpcTimeout,
  signal?: AbortSignal, ticket?: string): Promise<unknown> {
  signal?.throwIfAborted();
  const id = randomUUID();
  const request = JSON.stringify({ id, runId, method, params: ticket === undefined ? params : { ...params, ticket } });
  if (Buffer.byteLength(request) > requestLimit) throw Error('Run request exceeds the host’s 64 KiB line limit');
  const { promise, resolve, reject } = Promise.withResolvers<unknown>();
  const socket = createConnection({ path: endpoint });
  let settled = false;
  let length = 0;
  const chunks: Buffer[] = [];
  const timer = setTimeout(() => finish(new RunTransportError(`Timed out requesting ${method} from Run ${runId}`)), timeout);
  const abort = () => finish(Error('Run request aborted'));
  signal?.addEventListener('abort', abort, { once: true });
  function finish(error: Error | null, result?: unknown) {
    if (settled) return;
    settled = true;
    clearTimeout(timer);
    signal?.removeEventListener('abort', abort);
    socket.destroy();
    if (error) reject(error);
    else resolve(result);
  }
  socket.once('connect', () => socket.write(`${request}\n`));
  socket.once('error', error => finish(new RunTransportError(ticket === undefined
    ? `Cannot reach Run ${runId} (${method}): ${error.message}` : `Cannot reach Run ${runId} (${method})`)));
  socket.once('close', () => finish(new RunTransportError(`Run ${runId} closed the connection without a ${method} reply`)));
  socket.on('data', (chunk: Buffer) => {
    const newline = chunk.indexOf(10);
    const part = newline === -1 ? chunk : chunk.subarray(0, newline);
    length += part.length;
    if (length > responseLimit) return finish(Error(`Run ${runId} reply exceeds the line limit`));
    chunks.push(part);
    if (newline === -1) return;
    try {
      const reply: unknown = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks, length)));
      if (!object(reply) || reply.id !== id || Object.hasOwn(reply, 'result') === Object.hasOwn(reply, 'error')) {
        throw Error('expected matching id and exactly one of result or error');
      }
      if (Object.hasOwn(reply, 'result')) {
        if (ticket !== undefined && JSON.stringify(reply.result).includes(ticket)) {
          return finish(Error('Invalid scoped event reply'));
        }
        return finish(null, reply.result);
      }
      if (ticket !== undefined) {
        const code = object(reply.error) ? reply.error.code : undefined;
        const denied = code === 'permission_denied' ? 'Event access denied' :
          code === 'unknown_event_type' ? 'Unknown event type' : 'Scoped event request failed';
        return finish(Error(denied));
      }
      if (!object(reply.error) || !nonempty(reply.error.code) || !nonempty(reply.error.message)) {
        throw Error('expected error code and message');
      }
      finish(Object.assign(Error(reply.error.message), { code: reply.error.code, details: reply.error.details }));
    } catch (error) {
      finish(Error(ticket === undefined ? `Invalid ${method} reply from Run ${runId}: ${message(error)}` : 'Invalid scoped event reply'));
    }
  });
  return promise;
}

function ready(result: unknown, record: RunRecord): Record<string, unknown> {
  if (!object(result) || result.runId !== record.runId || result.projectId !== record.projectId || result.state !== 'ready') {
    throw Error(`Run ${record.runId} did not report the expected identity and ready state`);
  }
  return result;
}

async function selectRun(runId: string) {
  checkRunId(runId);
  const registry = await RunRegistry.open();
  const record = await registry.read(runId);
  if (!record) throw Error(`Run ${runId} is not registered; use domiro runs list`);
  return { record, endpoint: registry.endpoint(runId) };
}

export async function openRunConnection(runId: string, options: ConnectOptions = {}) {
  const { endpoint } = await selectRun(runId);
  if (options.ticket !== undefined) await requirePrivateEndpoint(endpoint, runId);
  return openDuplex(endpoint, runId, options);
}

export async function requestRun(runId: string, method: string, params: object = {}): Promise<unknown> {
  const { record, endpoint } = await selectRun(runId);
  const result = await exchange(endpoint, runId, method, params);
  return method === 'runs.status' ? ready(result, record) : result;
}

async function resourceStatus(runId: string): Promise<unknown> {
  const { record, endpoint } = await selectRun(runId);
  const status = ready(await exchange(endpoint, runId, 'runs.status', { resources: true }), record);
  const resources = status.resources;
  if (resources === undefined) {
    throw Error(`Run ${runId} host does not support --resources (no process metrics returned)`);
  }
  if (!object(resources) || resources.scope !== 'process' ||
      typeof resources.cpuTimeMs !== 'number' || !Number.isSafeInteger(resources.cpuTimeMs) || resources.cpuTimeMs < 0 ||
      typeof resources.residentBytes !== 'number' || !Number.isSafeInteger(resources.residentBytes) || resources.residentBytes <= 0) {
    throw Error(`Run ${runId} returned invalid process resource metrics`);
  }
  return status;
}

async function playbackStatus(runId: string, instance: string, clip: string): Promise<unknown> {
  const { record, endpoint } = await selectRun(runId);
  const status = ready(await exchange(endpoint, runId, 'runs.status', { playback: { instance, clip } }), record);
  const playback = status.playback;
  if (playback === undefined) {
    throw Error(`Run ${runId} host does not support exact clip status (no playback field returned)`);
  }
  if (playback === null) return status;
  if (!object(playback) || playback.instance !== instance || playback.clip !== clip ||
      typeof playback.seconds !== 'number' || !Number.isFinite(playback.seconds) || playback.seconds < 0 ||
      typeof playback.duration !== 'number' || !Number.isFinite(playback.duration) || playback.duration < playback.seconds ||
      typeof playback.rate !== 'number' || !Number.isFinite(playback.rate) || playback.rate < 0.125 || playback.rate > 8 ||
      typeof playback.paused !== 'boolean' || typeof playback.loop !== 'boolean') {
    throw Error(`Run ${runId} returned invalid clip playback status`);
  }
  return status;
}

async function requirePrivateEndpoint(endpoint: string, runId: string) {
  // On Linux the socket, like its pinned registry parent, must belong to this account.
  // Windows uses the Run host's first-instance, owner-only, local-only named pipe.
  if (!windows) {
    const info = await lstat(endpoint).catch(() => undefined);
    if (!info?.isSocket() || info.uid !== process.getuid?.() || (info.mode & 0o777) !== 0o600) {
      throw new RunTransportError(`No private endpoint for Run ${runId}`);
    }
  }
}

async function scopedEventRequest(endpoint: string, runId: string, method: 'events.list',
  params: object, ticket: string, signal?: AbortSignal) {
  await requirePrivateEndpoint(endpoint, runId);
  return exchange(endpoint, runId, method, params, rpcTimeout, signal, ticket);
}

function loadTicket(path: string): string {
  try {
    return readEventTicket(path);
  } catch {
    throw Error('Cannot read event ticket file: expected a private regular file containing a valid ticket');
  }
}

async function stopRun(runId: string) {
  const result = await requestRun(runId, 'runs.stop');
  if (!object(result) || result.runId !== runId || result.state !== 'stopping') {
    throw Error(`Run ${runId} did not acknowledge the stop request`);
  }
  await (await RunRegistry.open()).remove(runId);
  return result;
}

interface WatchedLaunch {
  revision: string;
  signal: AbortSignal;
  beforeSpawn: () => void;
}

export interface OwnedPreviewRun {
  runId: string;
  stop(): Promise<void>;
}

export async function startWatchedPreview(directory: string, options: WatchedLaunch): Promise<OwnedPreviewRun> {
  return launch(directory, true, options);
}

function launch(directory: string, desktop: boolean, watched?: undefined, profile?: string): Promise<Record<string, unknown>>;
function launch(directory: string, desktop: boolean, watched: WatchedLaunch): Promise<OwnedPreviewRun>;
async function launch(directory: string, desktop: boolean, watched?: WatchedLaunch, profile?: string):
    Promise<OwnedPreviewRun | Record<string, unknown>> {
  const signal = watched?.signal;
  signal?.throwIfAborted();
  const requested = resolve(directory, 'app.manifest.json');
  let manifest: string;
  let projectId: string;
  let hasScript = false;
  let hasShaders = false;
  let hasNative = false;
  let needsNativeBindings = false;
  let needsSurfaceInput = false;
  let needsInputComponents = false;
  let needsCameraPostProcess = false;
  let needsAudio = false;
  let needsWebSurfaces = false;
  let needsSpatialWeb = false;
  let checkPrimaryCanvas = false;
  try {
    manifest = join(await realpath(resolve(directory)), 'app.manifest.json');
    const data = await readJsonFile(manifest, manifestLimit);
    if (!object(data) || data.format !== 'domiro.app/1' || !nonempty(data.projectId) || !Array.isArray(data.tools)) {
      throw Error('expected a domiro.app/1 manifest with projectId and tools');
    }
    projectId = data.projectId;
    needsWebSurfaces = Object.hasOwn(data, 'webSurfaces');
    needsSpatialWeb = Array.isArray(data.webSurfaces) && data.webSurfaces.some(page => object(page) && page.spatial === true);
    if (needsWebSurfaces && (!desktop || !supportsDesktopSurfaces))
      throw Error('web surfaces require a Windows or Linux x64 desktop Player (--desktop)');
    needsInputComponents = Object.hasOwn(data,'inputComponents');
    needsCameraPostProcess = Array.isArray(data.cameras) && data.cameras.some(camera => object(camera) && Object.hasOwn(camera, 'postProcess'));
    needsAudio = Object.hasOwn(data,'audio');
    checkPrimaryCanvas = data.canvasItems === true && primaryCanvasNeedsInputComponents(data.display);
    hasScript = Object.hasOwn(data, 'behavior');
    if (hasScript) {
      const bytes = readPackedBehaviorSource(dirname(manifest), data.behavior);
      needsSurfaceInput = packedBehaviorHasSurfaceInput(JSON.parse(new TextDecoder('utf-8', {fatal:true}).decode(bytes)));
    }
    hasShaders = Object.hasOwn(data, 'shaderPrograms');
    hasNative = Object.hasOwn(data, 'nativeFrame');
    if (hasNative) {
      const descriptor = readNativeFrameDescriptor(data.nativeFrame, data.tools, data);
      needsNativeBindings = nativeFrameBindingsRequired({ nativeFrame: descriptor });
      needsSurfaceInput ||= descriptor.modules.some(row => hasSurfaceInputCapabilities(row.capabilities));
      if (!desktop) {
        const unsupported = nativeFrameHeadlessError(descriptor);
        if (unsupported) throw Error(unsupported);
      }
    } else if (Array.isArray(data.events) && data.events.some(event => nativePublisher(event) !== undefined)) {
      throw Error('native program publisher requires a native frame descriptor');
    }
    if (needsAudio && desktop && !windows) throw Error('action audio requires the Windows desktop Player');
    if (needsSurfaceInput && (!desktop || !windows))
      throw Error('surface input requires the Windows desktop Player (--desktop)');
    if (needsInputComponents && (!desktop || !supportsDesktopSurfaces))
      throw Error('input components require a Windows or Linux x64 desktop Player (--desktop)');
    if (watched && (data.revision !== watched.revision || manifest !== requested)) {
      throw Error('watched preview path or revision differs from the validated package');
    }
  } catch (error) {
    throw Error(`${requested}: ${message(error)}`);
  }

  const bin = cliBinDir;
  const component = desktop ? 'domiro-player' : 'domiro-host';
  const label = desktop ? 'Desktop Run player' : 'Native Run host';
  const executable = nativeExecutable(component);
  try {
    if (!(await lstat(executable)).isFile()) throw Error('expected a regular file, not a link');
  } catch (error) {
    throw Error(`${label} is required beside the Domiro CLI (${executable}): ${message(error)}`);
  }
  if (!desktop && (hasScript || hasNative)) {
    const checked = spawnSync(executable, ['--capabilities'], {
      cwd: bin, env: { SystemRoot: process.env.SystemRoot }, windowsHide: true, encoding: 'utf8',
      timeout: startupTimeout, maxBuffer: 64 * 1024,
    });
    if (checked.error || checked.status !== 0)
      throw Error(`Cannot check Native Run host for packaged behavior: ${checked.error?.message ?? checked.stderr.trim()}`);
    let report: unknown;
    try { report = JSON.parse(checked.stdout); } catch { /* The attestation below fails closed. */ }
    if (!object(report) || report.protocol !== 'domiro.run/1' || report.directExecution !== 1)
      throw Error('Direct execution requires an updated Native Run host beside the CLI');
    if (needsNativeBindings) validateNativeFrameHostBindings(report, executable);
  }
  if (desktop && (profile || hasShaders || hasScript || hasNative || needsAudio || needsInputComponents || needsCameraPostProcess || checkPrimaryCanvas || needsWebSurfaces)) {
    const checked = spawnSync(executable, ['--check-manifest', manifest], {
      cwd: bin, env: { SystemRoot: process.env.SystemRoot }, windowsHide: true, encoding: 'utf8',
      timeout: runtimeTimeout(needsWebSurfaces, 15_000), maxBuffer: 64 * 1024,
    });
    if (checked.error || checked.status !== 0) {
      const purpose = needsWebSurfaces ? 'packaged web surfaces' : needsNativeBindings ? 'native frame bindings' :
        hasShaders ? 'packaged shaders' : hasScript || hasNative ? 'packaged behavior' : 'frame profiling';
      throw Error(`Cannot check Desktop Run player for ${purpose}: ${checked.error?.message ?? checked.stderr.trim()}`);
    }
    let capabilities: unknown;
    try { capabilities = JSON.parse(checked.stdout); } catch { /* Report an unpaired player below. */ }
    if ((hasScript || hasNative || hasShaders) && (!object(capabilities) ||
        capabilities.format !== 'domiro.player-check/1' || capabilities.directExecution !== 1))
      throw Error('Direct execution requires an updated Desktop Run player beside the CLI');
    if (profile && (!object(capabilities) || capabilities.format !== 'domiro.player-check/1' || capabilities.frameProfiler !== 1))
      throw Error('The Desktop Run player does not support --profile-frames; update the CLI and player together');
    if (hasShaders && (!object(capabilities) || capabilities.materialShader !== 1))
      throw Error('The Desktop Run player does not support authenticated packaged shaders; update the CLI and player together');
    if (needsWebSurfaces && (!object(capabilities) || capabilities.format !== 'domiro.player-check/1' || capabilities.webSurfaces !== 1))
      throw Error('The Desktop Run player does not support packaged web surfaces; install the web-enabled Player');
    if (needsSpatialWeb && (!object(capabilities) || capabilities.format !== 'domiro.player-check/1' || capabilities.spatialWeb !== 1))
      throw Error('The Desktop Run player does not support spatial web textures; update the CLI and player together');
    if (needsNativeBindings && (!object(capabilities) || capabilities.format !== 'domiro.player-check/1' || capabilities.nativeFrameBindings !== 1))
      throw Error('The Desktop Run player does not support packaged native frame bindings; update the CLI and player together');
    if (needsCameraPostProcess && (!object(capabilities) || capabilities.format !== 'domiro.player-check/1' || capabilities.cameraPostProcess !== 1))
      throw Error('The Desktop Run player does not support camera post-processing; update the CLI and player together');
    if (needsAudio && (!object(capabilities) || capabilities.format !== 'domiro.player-check/1' || capabilities.actionAudio !== 1))
      throw Error('The Desktop Run player does not support action audio; update the CLI and player together');
    if (needsSurfaceInput && (!object(capabilities) || capabilities.format !== 'domiro.player-check/1' || capabilities.surfaceInput !== 1))
      throw Error('The Desktop Run player does not support packaged surface input; update the CLI and player together');
    if ((!object(capabilities) || capabilities.format !== 'domiro.player-check/1' || capabilities.inputComponents !== 1) &&
        (needsInputComponents || (checkPrimaryCanvas &&
         sceneHasPrimaryCanvas(boundedRegularFile(join(dirname(manifest),'scene.render'),128 * 1024 * 1024).toString('utf8')))))
      throw Error('The Desktop Run player does not support packaged input components or transparent canvas; update the CLI and player together');
  }

  signal?.throwIfAborted();
  // Only the installed authoring CLI can populate the optional local cache.
  // Neither a project nor a standalone release chooses a compiler/helper path.
  if (hasScript) {
    const helper = join(bin, 'domiro-prepare-behavior-cache' + (windows ? '.exe' : ''));
    const entry = await lstat(helper).catch(error => {
      if (errorCode(error) !== 'ENOENT') throw error;
      return undefined;
    });
    if (entry) {
      if (!entry.isFile()) throw Error('invalid installed behavior cache helper');
      const result = spawnSync(helper, [manifest], {
        cwd: bin, env: windows ? { SystemRoot: process.env.SystemRoot } : {},
        stdio: ['ignore','pipe','pipe'], encoding:'utf8', shell:false, windowsHide:true, timeout:runtimeTimeout(needsWebSurfaces, 15_000),
      });
      if (result.error || result.status !== 0)
        throw Error(`behavior preparation: ${result.error?.message ?? result.stderr.trim()}`);
    }
  }

  const registry = await RunRegistry.open();
  const runId = randomUUID();
  const record = { runId, projectId };
  const endpoint = registry.endpoint(runId);
  const env: NodeJS.ProcessEnv = {};
  if (windows && process.env.SystemRoot) env.SystemRoot = process.env.SystemRoot;
  if (profile) env.DOMIRO_WIN_PROFILE_FRAMES = profile;
  if (desktop && process.platform === 'linux') {
    for (const key of ['DISPLAY', 'XAUTHORITY', 'WAYLAND_DISPLAY', 'XDG_RUNTIME_DIR']) {
      const value = process.env[key];
      if (value !== undefined) env[key] = value;
    }
  }
  signal?.throwIfAborted();
  watched?.beforeSpawn();
  const argv = ['--manifest', manifest, '--run', runId, '--endpoint', endpoint];
  const child = spawn(executable, argv, {
    cwd: bin, env, shell: false,
    detached: true, stdio: ['ignore', 'ignore', 'pipe'], windowsHide: !desktop,
  });
  const exit = watched && Promise.withResolvers<void>();
  let childExited = false;
  child.once('exit', () => { childExited = true; exit?.resolve(); });
  function awaitExit(ms: number): Promise<boolean> {
    if (childExited || child.pid === undefined) return Promise.resolve(true);
    const done = Promise.withResolvers<boolean>();
    const timer = setTimeout(() => done.resolve(false), ms);
    void exit!.promise.then(() => done.resolve(true));
    return done.promise.finally(() => clearTimeout(timer));
  }
  async function terminateChild() {
    if (childExited || child.pid === undefined) return;
    child.kill('SIGKILL');
    if (!await awaitExit(2_000)) throw Error(`Watcher-owned Run ${runId} did not exit after termination`);
  }
  async function stopOwned() {
    if (!childExited) {
      try { await exchange(endpoint, runId, 'runs.stop', {}, 750); }
      catch { /* A dead or busy endpoint must not strand a child. */ }
      if (!await awaitExit(750)) await terminateChild();
    }
    await registry.remove(runId);
  }
  let failure: string | undefined;
  let startupError = '';
  child.stderr!.setEncoding('utf8');
  child.stderr!.on('data', (chunk: string) => {
    startupError += chunk.slice(0, 4096 - startupError.length);
  });
  child.once('error', error => { failure = error.message; });
  child.once('close', (code, signal) => { failure ??= startupError.trim() || `exit ${code ?? signal}`; });
  const deadline = performance.now() + runtimeTimeout(needsWebSurfaces, startupTimeout);
  let lastError = 'readiness timeout';
  try {
    while (!failure && performance.now() < deadline) {
      signal?.throwIfAborted();
      let status: Record<string, unknown>;
      try {
        const remaining = Math.max(1, deadline - performance.now());
        status = ready(await exchange(endpoint, runId, 'runs.status', {}, Math.min(remaining, 350), signal), record);
      } catch (error) {
        signal?.throwIfAborted();
        lastError = message(error);
        if (!failure) await delay(50);
        continue;
      }
      if (desktop && status.kind !== 'desktop') {
        throw Error('the sibling player did not report desktop capability (expected ready kind "desktop")');
      }
      if (watched && status.loadedRevision !== watched.revision) {
        throw Error('Desktop Run did not report the validated preview revision');
      }
      signal?.throwIfAborted();
      try {
        await registry.publish(record);
      } catch (error) {
        throw Error(`ready but could not publish the Run registry entry: ${message(error)}`);
      }
      return watched ? { runId, stop: stopOwned } : profile ? { ...status, frameProfile: profile } : status;
    }
    throw Error(failure ?? lastError);
  } catch (error) {
    // Only the child handle owned by this launch, never a PID or an entry discovered on disk.
    if (watched) await terminateChild();
    else if (child.exitCode === null && child.signalCode === null) child.kill();
    throw Error(`${label} for ${manifest} did not start: ${message(error)}`);
  } finally {
    child.stderr?.destroy();
    child.unref();
  }
}

function parseOptions(args: string[], values: readonly string[], switches: readonly string[] = []) {
  const options = new Map<string, string>();
  const positional: string[] = [];
  for (let index = 0; index < args.length; index++) {
    const arg = args[index];
    if (!arg.startsWith('-')) { positional.push(arg); continue; }
    if (options.has(arg)) throw Error(`Duplicate option: ${arg}`);
    if (switches.includes(arg)) { options.set(arg, ''); continue; }
    if (!values.includes(arg)) throw Error(`Unknown option: ${arg.split('=', 1)[0]}`);
    const value = args[++index];
    if (!value || value.startsWith('--')) throw Error(`${arg} requires a value`);
    options.set(arg, value);
  }
  return { options, positional };
}

async function newFrameProfilePath(requested: string): Promise<string> {
  const drivePath = /^[a-z]:\\[^:<>"/|?*\x00-\x1f]+$/i;
  const path = resolve(requested);
  if (!drivePath.test(path) || /[\\/]$/.test(requested) || /[. ]$/.test(basename(path)))
    throw Error('--profile-frames requires a new filename on a Windows drive');
  const output = join(await realpath(dirname(path)), basename(path));
  if (!drivePath.test(output)) throw Error('--profile-frames requires a new filename on a Windows drive');
  // Fast diagnostic only. CREATE_NEW in the player is the actual no-overwrite check.
  const exists = await lstat(output).catch(error => {
    if (errorCode(error) !== 'ENOENT') throw error;
    return undefined;
  });
  if (exists) throw Error(`Frame profile file already exists: ${output}`);
  return output;
}

const frameKinds = ['paced', 'refresh', 'paint', 'panel_update', 'toss'];
const threadedFrameKinds = ['render_worker', 'present'];
const frameStages = ['scene_update', 'draw_readback', 'input_partition', 'input_upload', 'visual_upload',
  'embedded_composite', 'embedded_snapshot', 'embedded_transform', 'panel_update',
  'toss_clear', 'toss_draw_image', 'toss_flush', 'toss_upload', 'toss_move',
  'embedded_clear', 'embedded_draw_image', 'embedded_flush'];
const threadedFrameStages = ['worker_render', 'scene_readback', 'coverage_readback', 'mask_readback', 'gui_present',
  'embedded_gpu_transform', 'embedded_readback'];

async function readFrameProfile(filename: string, details: boolean) {
  const file = resolve(filename);
  const data = await readBoundedFile(file, frameProfileByteLimit, true);
  // A live/abruptly stopped capture can end mid-write. Parse only fully observed groups.
  const lines = new TextDecoder('utf-8', { fatal: true }).decode(data.subarray(0, data.lastIndexOf(10) + 1)).split('\n');
  lines.pop();
  const [format, rawFps, rawFrequency, extra] = (lines[0] ?? '').split('\t');
  const invalid = () => Error(`${file}: invalid Domiro frame profile`);
  const integer = (value: string) => {
    const n = Number(value);
    if (!/^-?\d+$/.test(value) || !Number.isSafeInteger(n)) throw invalid();
    return n;
  };
  if (!frameProfileFormats.includes(format) || extra !== undefined) throw invalid();
  const threaded = format === 'domiro.frame-profile/2';
  const targetFps = integer(rawFps), frequency = integer(rawFrequency);
  if (targetFps <= 0 || frequency <= 0) throw invalid();
  const ms = (ticks: number) => ticks * 1000 / frequency;
  const summary = (samples: number[]) => {
    samples.sort((a, b) => a - b);
    const percentile = (p: number) => samples.length ? ms(samples[Math.ceil(samples.length * p) - 1]) : null;
    return { count: samples.length, p50Ms: percentile(.5), p95Ms: percentile(.95), maxMs: percentile(1) };
  };
  const spansByName = new Map<string, number[]>();
  const spansByThread = { gui: new Map<string, number[]>(), worker: new Map<string, number[]>() };
  const workByKind = new Map<string, number[]>();
  const wakeLateness: number[] = [];
  const detailsRows: { start: number; frame: Record<string, unknown> }[] = [];
  let first = Infinity;
  let captureState: 'open_or_incomplete' | 'complete' | 'limit' = 'open_or_incomplete';
  let frameCount = 0, skippedBeforeCount = 0, skippedAfterCount = 0, droppedSpans = 0;
  for (let i = 1; i < lines.length;) {
    const row = lines[i++].split('\t');
    if (row[0] === 'end') {
      if (row.length !== 2 || i !== lines.length || (row[1] !== 'complete' && row[1] !== 'limit')) throw invalid();
      captureState = row[1];
      break;
    }
    const [tag, kind, ...fields] = row;
    if (tag !== 'frame' || (!frameKinds.includes(kind) && (!threaded || !threadedFrameKinds.includes(kind))) ||
        fields.length !== (threaded ? 9 : 7) || frameCount === frameProfileGroupLimit) throw invalid();
    const thread = kind === 'render_worker' ? 'worker' : 'gui';
    const workId = threaded ? integer(fields[1]) : 0;
    if (threaded && (fields[0] !== thread || (threadedFrameKinds.includes(kind) ? workId <= 0 : workId !== 0)))
      throw invalid();
    const [start, end, deadline, skippedBefore, skippedAfter, dropped, spanCount] =
      (threaded ? fields.slice(2) : fields).map(integer);
    if (start < 0 || end < start || deadline < 0 || deadline > start || skippedBefore < 0 ||
        skippedAfter < 0 || dropped < 0 || spanCount < 0 || spanCount > 256 ||
        (kind === 'paced' ? !deadline : (deadline || skippedBefore || skippedAfter))) throw invalid();
    if (i + spanCount > lines.length) break;
    ++frameCount;
    first = Math.min(first, start);
    const work = workByKind.get(kind) ?? [];
    if (!work.length) workByKind.set(kind, work);
    work.push(end - start);
    if (deadline) wakeLateness.push(start - deadline);
    skippedBeforeCount += skippedBefore;
    skippedAfterCount += skippedAfter;
    droppedSpans += dropped;
    const frameSpans = [];
    for (let j = 0; j < spanCount; j++) {
      const [tag, name, rawSurface, rawStart, rawEnd, extra] = lines[i++].split('\t');
      if (tag !== 'span' || (!frameStages.includes(name) && (!threaded || !threadedFrameStages.includes(name))) ||
          extra !== undefined) throw invalid();
      const surface = integer(rawSurface), from = integer(rawStart), to = integer(rawEnd);
      if (surface < -1 || surface > 15 || from < start || to < from || to > end) throw invalid();
      const samples = spansByName.get(name) ?? [];
      if (!samples.length) spansByName.set(name, samples);
      samples.push(to - from);
      if (threaded) {
        const threadSamples = spansByThread[thread].get(name) ?? [];
        if (!threadSamples.length) spansByThread[thread].set(name, threadSamples);
        threadSamples.push(to - from);
      }
      if (details) frameSpans.push({ name, surface: surface === -1 ? null : surface,
                                   startMs: ms(from - start), wallMs: ms(to - from) });
    }
    if (details) detailsRows.push({ start, frame: { index: frameCount, kind, wallMs: ms(end - start),
      ...(threaded ? { thread, ...(workId ? { workId } : {}) } : {}),
      ...(deadline ? { wakeLatenessMs: ms(start - deadline), skippedBefore, skippedAfter } : {}),
      droppedSpans: dropped, spans: frameSpans } });
  }
  return { format, file, captureState, targetFps, targetFrameBudgetMs: 1000 / targetFps, frameCount, droppedSpans,
    timeScope: `${threaded ? 'GUI and render-worker' : 'GUI-thread'} wall time (including waits); not CPU utilization, GPU timing, DWM composition or scanout`,
    frameWallMs: Object.fromEntries([...workByKind].map(([kind, samples]) => [kind, summary(samples)])),
    pacing: { wakeLateness: summary(wakeLateness), skippedBefore: skippedBeforeCount, skippedAfter: skippedAfterCount },
    spanWallMs: Object.fromEntries([...spansByName].map(([name, samples]) => [name, summary(samples)])),
    ...(threaded ? { spanWallMsByThread: Object.fromEntries(Object.entries(spansByThread).map(([thread, samples]) =>
      [thread, Object.fromEntries([...samples].map(([name, values]) => [name, summary(values)]))])) } : {}),
    ...(details ? { frames: detailsRows.map(({ start, frame }) => ({ ...frame, startMs: ms(start - first) })) } : {}) };
}

export const invokeAction: InvokeAction = async (runId, name, args, emit, signal) => {
  const connection = await openRunConnection(runId, { signal });
  const id = randomUUID();
  let executionId: string | undefined;
  let started = false;
  let elapsed = 0;
  try {
    if (connection.connected.actionPlaybackLifecycle !== 1)
      throw Error(`Run ${runId} does not support action playback lifecycle; use a matched Host/Player`);
    await connection.send({ id, method: 'actions.call', params: { name, arguments: args, follow: true } });
    for (;;) {
      signal?.throwIfAborted();
      const next = await connection.read.next();
      if (next.done) throw Error('connection closed');
      const frame = next.value;
      if (frame.id === id) {
        if (executionId) throw Error('duplicate admission reply');
        if (object(frame.error) && nonempty(frame.error.code) && nonempty(frame.error.message))
          throw Object.assign(Error(frame.error.message), { code: frame.error.code });
        if (!object(frame.result) || frame.result.runId !== runId || frame.result.name !== name ||
            !nonempty(frame.result.executionId)) throw Error('invalid admission reply');
        executionId = frame.result.executionId;
        continue;
      }
      if (frame.event === 'events.batch') continue;
      if (frame.event !== 'actions.batch' || !executionId || !object(frame.data) ||
          frame.data.runId !== runId || !Array.isArray(frame.data.events) || frame.data.events.length > 2)
        throw Error('invalid action lifecycle frame');
      for (const [index, value] of frame.data.events.entries()) {
        const row = actionRecord(value, runId, executionId, name);
        const end = isActionTerminal(row);
        if (row.elapsedMs < elapsed || (row.state === 'started' && (started || row.elapsedMs !== 0)) ||
            (row.state === 'ongoing' && !started) || (end && (index + 1 !== frame.data.events.length ||
            (!started && row.state !== 'cancelled' && row.state !== 'interrupted'))))
          throw Error('invalid action lifecycle order');
        if (row.state === 'started') started = true;
        elapsed = row.elapsedMs;
        if (emit) await emitFrame(() => emit(row), row, signal);
        if (end) return row;
      }
    }
  } catch (error) {
    if (!executionId) throw error;
    throw Error(`Action ${name} (${executionId}) observation ended without terminal state: ${message(error)}; the action was not cancelled by this client`, { cause: error });
  } finally {
    connection.close();
  }
};

interface RunControlOptions {
  signal?: AbortSignal;
  /** One complete native poll reply. Waiting for the writer prevents buffering subsequent replies. */
  emit?: (frame: unknown) => void | Promise<void>;
}

const cursorNumber = (value: unknown): value is number =>
  typeof value === 'number' && Number.isSafeInteger(value) && value >= 0;

async function emitFrame(emit: NonNullable<RunControlOptions['emit']>, frame: unknown, signal?: AbortSignal) {
  if (!signal) return emit(frame);
  const { promise, resolve } = Promise.withResolvers<void>();
  const abort = () => resolve();
  signal.addEventListener('abort', abort, { once: true });
  try {
    if (!signal.aborted) await Promise.race([emit(frame), promise]);
  } finally {
    signal.removeEventListener('abort', abort);
  }
}

async function watchRun(runId: string, after: number | undefined, { emit, signal }: RunControlOptions) {
  const method = 'runs.watch';
  if (!emit) throw Error(`${method} requires a streaming output callback`);
  if (signal?.aborted) return;
  const { record, endpoint } = await selectRun(runId);
  const params: { after?: number } = {};
  let first = true;
  let failures = 0;
  while (!signal?.aborted) {
    if (after !== undefined) params.after = after;
    try {
      let frame: unknown;
      try {
        frame = await exchange(endpoint, runId, method, params, rpcTimeout, signal);
      } catch (error) {
        if (!(error instanceof RunTransportError) || ++failures > 3) throw error;
        // Retry a dropped/busy pipe against the same Run and cursor, never against a newer Run.
        await delay(100 * failures, undefined, { signal });
        continue;
      }
      failures = 0;
      if (!object(frame) || frame.runId !== runId || frame.version !== 1 ||
          !cursorNumber(frame.cursor) || !Array.isArray(frame.events)) {
        throw Error(`Invalid ${method} event envelope from Run ${runId}`);
      }
      const gap = frame.gap;
      if (gap !== undefined && (!object(gap) || after === undefined || gap.after !== after || !cursorNumber(gap.oldest))) {
        throw Error(`Invalid ${method} gap from Run ${runId}`);
      }
      if (after !== undefined && gap === undefined && frame.cursor < after) {
        throw Error(`${method} cursor moved backward without a gap from Run ${runId}`);
      }
      if ((after === undefined || gap !== undefined) &&
          (!object(frame.snapshot) || frame.snapshot.runId !== runId || frame.snapshot.projectId !== record.projectId)) {
        throw Error(`Missing ${method} recovery snapshot from Run ${runId}`);
      }
      let last = gap === undefined ? after ?? 0 : 0;
      for (const event of frame.events) {
        if (!object(event) || event.runId !== runId || !cursorNumber(event.seq) ||
            event.seq <= last || event.seq > frame.cursor) {
          throw Error(`Invalid ${method} event scope or sequence from Run ${runId}`);
        }
        last = event.seq;
      }
      // Native cursor may skip filtered events. Only the host can report retention loss.
      if (first || frame.events.length || gap !== undefined || frame.cursor !== after) {
        await emitFrame(emit, frame, signal);
      }
      first = false;
      after = frame.cursor;
      if (!signal?.aborted) await delay(100, undefined, { signal });
    } catch (error) {
      if (signal?.aborted) return;
      throw error;
    }
  }
}

export async function runControl(args: string[], streaming: RunControlOptions = {}): Promise<unknown> {
  const [command, subcommand, ...rest] = args;
  if (command === 'run') {
    const usage = 'Usage: domiro run <built app directory> [--desktop [--profile-frames <new-file>]]';
    if (!subcommand || subcommand.startsWith('-')) throw Error(usage);
    if (!rest.length) return launch(subcommand, false);
    if (rest[0] !== '--desktop') throw Error(usage);
    const profiler = '--profile-frames';
    if (rest.slice(1).includes('--desktop')) throw Error(usage);
    const { options, positional } = parseOptions(rest.slice(1), [profiler]);
    if (positional.length) throw Error(usage);
    const profile = options.get(profiler);
    if (profile && !windows) throw Error('Frame profile capture requires Windows');
    return launch(subcommand, true, undefined, profile ? await newFrameProfilePath(profile) : undefined);
  }
  if (command === 'profile') {
    if (subcommand !== 'frames' || !rest[0] || rest[0].startsWith('-') ||
        (rest.length !== 1 && (rest.length !== 2 || rest[1] !== '--frames'))) {
      throw Error('Usage: domiro profile frames <file> [--frames]');
    }
    return readFrameProfile(rest[0], rest.length === 2);
  }
  if (command === 'runs' && subcommand === 'list') {
    if (rest.length) throw Error('Usage: domiro runs list');
    return (await RunRegistry.open()).discover();
  }
  if (command === 'events' && (subcommand === 'grant' || subcommand === 'revoke')) {
    // No unauthenticated RPC can reveal the restricted catalog. The host intersects
    // each stored grant with its own declarations before returning anything.
    return eventGrantCommand([subcommand, ...rest]);
  }
  if (command === 'runs' && subcommand === 'connect') {
    const { options, positional } = parseOptions(rest, ['--run', '--after', '--type', '--ticket-file'], ['--read-only', '--attach']);
    const runId = options.get('--run');
    if (!runId || positional.length || !streaming.emit) throw Error('Usage: domiro runs connect --run <id> [--after <seq>] [--type <event>] [--read-only | --ticket-file <file>] [--attach]');
    const cursor = options.get('--after');
    const after = cursor === undefined ? undefined : Number(cursor);
    if (cursor !== undefined && (!/^\d+$/.test(cursor) || !cursorNumber(after))) throw Error('--after requires a non-negative safe integer sequence');
    const path = options.get('--ticket-file');
    const readOnly = options.has('--read-only');
    const attach = options.has('--attach');
    if ((path !== undefined && readOnly) || (attach && (readOnly || path !== undefined)))
      throw Error('--attach requires read-write access; choose at most one of --read-only and --ticket-file');
    if (streaming.signal?.aborted) return;
    const channel = await openRunConnection(runId, {after, type:options.get('--type'), readOnly, attach,
      ticket:path === undefined ? undefined : loadTicket(path), signal:streaming.signal});
    return connectStdio(channel, process.stdin, streaming.emit, streaming.signal);
  }

  const method = `${command}.${subcommand}`;
  const call = method === 'actions.call';
  const execution = method === 'actions.status' || method === 'actions.cancel';
  const watch = method === 'runs.watch';
  const status = method === 'runs.status';
  if (!call && !execution && !watch && method !== 'actions.list' && !status &&
      method !== 'runs.stop' && method !== 'events.list') {
    throw Error('Usage: domiro run <built app directory> [--desktop] | runs <list|status|stop|watch|connect> | actions <list|call|status|cancel> | events <list|grant|revoke>');
  }
  const { options, positional } = parseOptions(rest,
    call ? ['--run', '--args'] : execution ? ['--run', '--execution'] :
      method === 'events.list' ? ['--run', '--ticket-file'] : watch ? ['--run', '--after'] :
      status ? ['--run', '--instance', '--clip'] : ['--run'],
    call ? ['--wait'] : status ? ['--resources'] : []);
  const runId = options.get('--run');
  if (!runId) throw Error(`${command} ${subcommand} requires --run <runId>`);
  checkRunId(runId);
  if (positional.length !== (call ? 1 : 0) || (call && !nonempty(positional[0]))) {
    throw Error(`Unexpected positional arguments: ${command} ${subcommand}${call ? ' requires exactly one tool name' : ' accepts only options'}`);
  }
  if (watch) {
    const cursor = options.get('--after');
    const after = cursor === undefined ? undefined : Number(cursor);
    if (cursor !== undefined && (!/^\d+$/.test(cursor) || !cursorNumber(after))) {
      throw Error('--after requires a non-negative safe integer sequence');
    }
    return watchRun(runId, after, streaming);
  }
  if (method === 'events.list') {
    const path = options.get('--ticket-file');
    let result: unknown;
    if (path === undefined) {
      result = await requestRun(runId, method);
    } else {
      const ticket = loadTicket(path);
      const { endpoint } = await selectRun(runId);
      result = await scopedEventRequest(endpoint, runId, method, {}, ticket);
    }
    if (!object(result) || result.runId !== runId || result.version !== 1 || !Array.isArray(result.events)) {
      throw Error(`Invalid public event catalog from Run ${runId}`);
    }
    return result;
  }
  if (method === 'runs.stop') return stopRun(runId);
  if (status) {
    const instance = options.get('--instance'), clip = options.get('--clip');
    if (instance !== undefined || clip !== undefined) {
      if (!nonempty(instance) || !nonempty(clip)) throw Error('Clip status requires both --instance and --clip');
      if (options.has('--resources')) throw Error('Clip status cannot be combined with --resources');
      return playbackStatus(runId, instance, clip);
    }
    if (options.has('--resources')) return resourceStatus(runId);
  }
  if (execution) {
    const executionId = options.get('--execution');
    if (!nonempty(executionId)) throw Error(`${command} ${subcommand} requires --execution <executionId>`);
    return requestRun(runId, method, { executionId });
  }
  if (!call) return requestRun(runId, method);

  let params: unknown;
  try { params = JSON.parse(options.get('--args') ?? '{}'); } catch { throw Error('--args requires a valid JSON object'); }
  if (!object(params)) throw Error('--args requires a valid JSON object');
  if (!options.has('--wait')) return requestRun(runId, method, { name: positional[0], arguments: params });
  const terminal = await invokeAction(runId, positional[0], params, streaming.emit, streaming.signal);
  if (terminal.state !== 'completed') throw Error(actionError(terminal));
  return streaming.emit ? undefined : terminal;
}
