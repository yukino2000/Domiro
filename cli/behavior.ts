import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { dirname, extname, isAbsolute, join, relative, resolve, sep } from 'node:path';
import { inspectScene, type SceneInspection } from './assets';
import { lowerBehaviorTypeScript } from './behavior-typescript';
import { isRecord, listProject } from './settings';
import { captureProjectDirectory } from './project-identity';
import { selectEngine } from './engine-store';
import { localBehaviorEventTypes } from './config-metadata';
import { canonicalSurfaceKey, isSurfaceInputType, parseSurfaceInputSelector, surfaceInputNamespace, type SurfaceInputSelector } from './surface-input';
import { webSurfaceIdPattern } from './web-surfaces';
import { cliBinDir } from './runtime-paths';

const usage = 'domiro behavior preview [--project <root>] | domiro behavior build --output <new-directory> [--project <root>]';
const windows = process.platform === 'win32';
const executable = windows ? '.exe' : '';
const libraryExtension = windows ? '.dll' : '.so';
const jsLimit = 128 * 1024;
const decoder = new TextDecoder('utf-8', { fatal: true });
export const behaviorBinDir = cliBinDir;
const binDir = behaviorBinDir;

export type LocalBehaviorEvent = { panel: string; node: string; type: typeof localBehaviorEventTypes[number] };
export type BehaviorTextScope = { panel: string; node: string };
export const frameworkEventTypes = [
  'action.started','action.completed','action.interrupted','action.cancelled','action.failed',
  'animation.started','animation.completed','animation.interrupted',
  'property.started','property.completed','property.interrupted',
  'panel.shown','panel.hidden','connection.changed',
  'web.message',
] as const;
export type FrameworkEventSelector = { type: string; action?: string; instance?: string; clip?: string; panel?: string;
  surface?: string; key?: string; component?: string; page?: string };
export const reservedBehaviorEventType = (type: string) =>
  type.startsWith('message.') || surfaceInputNamespace(type) || frameworkEventTypes.some(name => name === type);
export type BehaviorProjectionScope = { viewport: string } & ({world: true} | {instance: string; mesh: string; joint: string});
export type BehaviorCapabilityInventory = {
  events: ReadonlySet<string>;
  actions: ReadonlySet<string>;
  localEvent?: (selector: LocalBehaviorEvent) => boolean;
  uiText?: (scope: BehaviorTextScope) => boolean;
  projection?: (scope: BehaviorProjectionScope) => boolean;
  frameworkEvent?: (selector: FrameworkEventSelector) => boolean;
  surfaceInput?: (selector: SurfaceInputSelector, where: string) => void;
  webPages?: ReadonlySet<string>;
};
export type ScopedBehaviorCapabilities = { events?: string[]; localEvents?: LocalBehaviorEvent[];
  frameworkEvents?: FrameworkEventSelector[]; uiText?: BehaviorTextScope[]; projection?: BehaviorProjectionScope[] };
type Capabilities = ScopedBehaviorCapabilities & { events: string[]; actions: string[]; positions?: 'read' };
type Script = { model: string; controller?: true; label: string; source: string; refs: string[]; capabilities?: Capabilities };
type Native = { model: string; initial: number; deltas: number[] } & ({ sources: string[] } | { library: string });

function object(value: unknown, allowed: string[], where: string): Record<string, unknown> {
  if (!isRecord(value)) throw Error(`${where}: expected object`);
  for (const key of Object.keys(value)) {
    if (!allowed.includes(key)) throw Error(`${where}: unsupported field ${JSON.stringify(key)}`);
  }
  return value;
}

function capabilityIds(value: unknown, allowed: ReadonlySet<string> | undefined, where: string): string[] {
  if (!Array.isArray(value) || value.length > 16) throw Error(`${where}: expected at most 16 exact capability IDs`);
  const unique = new Set<string>();
  for (const id of value) {
    if (typeof id !== 'string' || id.length === 0 || Buffer.byteLength(id) > 128 || /[\0*\uD800-\uDFFF]/u.test(id) ||
        unique.has(id) || !allowed?.has(id)) throw Error(`${where}: invalid, duplicate or undeclared capability ID ${JSON.stringify(id)}`);
    unique.add(id);
  }
  return [...unique];
}

function localBehaviorEvents(value: unknown, inventory: BehaviorCapabilityInventory | undefined, where: string) {
  if (!Array.isArray(value) || value.length > 16) throw Error(`${where}: expected at most 16 local control selectors`);
  const unique = new Set<string>();
  return value.map((entry, index): LocalBehaviorEvent => {
    const at = `${where}[${index}]`;
    const { panel, node, type } = object(entry, ['panel', 'node', 'type'], at);
    if (typeof panel !== 'string' || typeof node !== 'string' ||
        !/^[A-Za-z0-9._:-]{1,96}$/.test(panel) || !/^[A-Za-z0-9._:-]{1,96}$/.test(node) ||
        !localBehaviorEventTypes.some(allowed => type === allowed))
      throw Error(`${at}: expected exact panel, node and local control type`);
    const selector = { panel, node, type: type as LocalBehaviorEvent['type'] };
    const key = JSON.stringify(selector);
    if (unique.has(key) || !inventory?.localEvent?.(selector))
      throw Error(`${at}: duplicate or unsupported local control selector`);
    unique.add(key);
    return selector;
  });
}

function frameworkBehaviorEvents(value: unknown, inventory: BehaviorCapabilityInventory | undefined, where: string) {
  if (!Array.isArray(value) || value.length < 1 || value.length > 16) throw Error(`${where}: expected 1–16 exact framework selectors`);
  const unique = new Set<string>();
  return value.map((entry, index): FrameworkEventSelector => {
    const at = `${where}[${index}]`;
    if (!isRecord(entry)) throw Error(`${at}: expected object`);
    const {type} = entry;
    if (typeof type === 'string' && isSurfaceInputType(type)) {
      const selector = parseSurfaceInputSelector(entry, type, at);
      const key = JSON.stringify([type, selector.surface,
        selector.type === 'input.key' ? canonicalSurfaceKey(selector.key) : selector.component]);
      if (unique.has(key)) throw Error(`${at}: duplicate surface input selector`);
      if (!inventory?.surfaceInput) throw Error(`${at}: surface input requires the packaged desktop Player`);
      inventory.surfaceInput(selector, at);
      unique.add(key);
      return selector;
    }
    if (type === 'web.message') {
      const {page} = object(entry, ['type', 'page'], at);
      if (typeof page !== 'string' || !webSurfaceIdPattern.test(page) || !inventory?.webPages?.has(page))
        throw Error(`${at}.page: expected an exact declared web surface ID`);
      const key = JSON.stringify([type,page]);
      if (unique.has(key)) throw Error(`${at}: duplicate web message selector`);
      unique.add(key);
      return {type,page};
    }
    if (typeof type !== 'string' || surfaceInputNamespace(type) || !reservedBehaviorEventType(type))
      throw Error(`${at}: unknown framework event type`);
    const fields = type.startsWith('action.') ? ['action'] : type.startsWith('animation.') ? ['instance','clip']
      : type.startsWith('property.') ? ['clip'] : type.startsWith('panel.') ? ['panel'] : [];
    const row = object(entry,['type',...fields],at);
    const selector: FrameworkEventSelector = {type};
    for (const field of fields as ('action'|'instance'|'clip'|'panel')[]) {
      const id = row[field];
      if (typeof id !== 'string' || !id.length || Buffer.byteLength(id)>128 || /[\0*]/.test(id))
        throw Error(`${at}.${field}: expected an exact declared ID`);
      selector[field]=id;
    }
    const key=JSON.stringify(selector);
    if (unique.has(key) || !inventory?.frameworkEvent?.(selector)) throw Error(`${at}: duplicate or undeclared framework route`);
    unique.add(key);
    return selector;
  });
}

export const scopedCapabilityFields = ['events', 'localEvents', 'frameworkEvents', 'uiText', 'projection'] as const;

export function compileScopedCapabilities(value: unknown, inventory: BehaviorCapabilityInventory | undefined, at: string,
  otherFields: string[] = []): ScopedBehaviorCapabilities {
  const requested = object(value, [...scopedCapabilityFields, ...otherFields], at);
  const scoped: ScopedBehaviorCapabilities = {};
  if (Object.hasOwn(requested, 'events')) {
    scoped.events = capabilityIds(requested.events, inventory?.events, `${at}.events`);
    if (scoped.events.some(type => reservedBehaviorEventType(type) || localBehaviorEventTypes.some(name => name === type)))
      throw Error(`${at}.events: internal event types require exact localEvents or frameworkEvents selectors`);
  }
  if (Object.hasOwn(requested, 'localEvents'))
    scoped.localEvents = localBehaviorEvents(requested.localEvents, inventory, `${at}.localEvents`);
  if (Object.hasOwn(requested, 'frameworkEvents'))
    scoped.frameworkEvents = frameworkBehaviorEvents(requested.frameworkEvents, inventory, `${at}.frameworkEvents`);
  if (Object.hasOwn(requested,'uiText')) {
    if (!Array.isArray(requested.uiText) || !requested.uiText.length || requested.uiText.length > 16)
      throw Error(`${at}.uiText: expected 1–16 exact text search scopes`);
    const seen = new Set<string>();
    scoped.uiText = requested.uiText.map((value,index) => {
      const where = `${at}.uiText[${index}]`;
      const {panel,node} = object(value,['panel','node'],where);
      if (typeof panel !== 'string' || typeof node !== 'string' || !inventory?.uiText?.({panel,node}))
        throw Error(`${where}: expected a declared searchable panel node`);
      const key = JSON.stringify([panel,node]);
      if (seen.has(key)) throw Error(`${where}: duplicate UI text scope`);
      seen.add(key);
      return {panel,node};
    });
  }
  if (Object.hasOwn(requested,'projection')) {
    if (!Array.isArray(requested.projection) || !requested.projection.length || requested.projection.length > 16)
      throw Error(`${at}.projection: expected 1–16 exact projection scopes`);
    const seen = new Set<string>();
    scoped.projection = requested.projection.map((value,index) => {
      const where = `${at}.projection[${index}]`;
      const shape = object(value,['viewport','world','instance','mesh','joint'],where);
      const {viewport,world,instance,mesh,joint} = shape;
      if (typeof viewport !== 'string') throw Error(`${where}: expected a viewport ID`);
      let scope: BehaviorProjectionScope;
      if (world === true && !['instance','mesh','joint'].some(key => Object.hasOwn(shape, key)))
        scope = {viewport, world};
      else if (!Object.hasOwn(shape, 'world') && typeof instance === 'string' && typeof mesh === 'string' &&
               typeof joint === 'string' && Buffer.byteLength(mesh) <= 512)
        scope = {viewport, instance, mesh, joint};
      else throw Error(`${where}: expected world:true or an exact instance/mesh/joint`);
      const key = JSON.stringify(scope);
      if (seen.has(key) || !inventory?.projection?.(scope))
        throw Error(`${where}: duplicate or unknown projection scope (a viewport with a declared camera is required)`);
      seen.add(key);
      return scope;
    });
  }
  const types = new Set([...(scoped.events ?? []), ...(scoped.localEvents ?? []).map(selector => selector.type),
    ...(scoped.frameworkEvents ?? []).map(selector => selector.type)]);
  if (types.size > 16) throw Error(`${at}: expected at most 16 distinct public, local and framework event types`);
  return scoped;
}

function int32(value: unknown, where: string): number {
  if (typeof value !== 'number' || !Number.isInteger(value) || value < -2147483648 || value > 2147483647) {
    throw Error(`${where}: expected signed 32-bit integer`);
  }
  return value;
}

function inside(root: string, target: string): boolean {
  const offset = relative(root, target);
  return offset !== '..' && !offset.startsWith(`..${sep}`) && !isAbsolute(offset);
}

function projectFile(root: string, value: unknown, where: string): string {
  if (typeof value !== 'string' || !value || /[\\:\x00-\x1f]/.test(value) ||
    value.split('/').some(part => !part || part === '.' || part === '..' || /[ .]$/.test(part))) {
    throw Error(`${where}: expected a portable project-relative file path`);
  }
  const absolute = fs.realpathSync.native(resolve(root, value));
  if (!inside(root, absolute) || absolute === root || !fs.statSync(absolute).isFile()) {
    throw Error(`${where}: expected a regular file inside the project root`);
  }
  return absolute;
}

function readScript(root: string, path: string, where: string, typed: boolean): string {
  try {
    const fd = fs.openSync(projectFile(root, path, where), 'r');
    try {
      const stat = fs.fstatSync(fd);
      if (!stat.isFile() || stat.size > jsLimit) throw Error('expected regular behavior source of at most 128 KiB');
      const bytes = Buffer.allocUnsafe(jsLimit + 1);
      let size = 0;
      while (size <= jsLimit) {
        const n = fs.readSync(fd, bytes, size, bytes.length - size, null);
        if (n === 0) break;
        size += n;
      }
      if (size > jsLimit) throw Error('behavior source exceeds 128 KiB');
      const source = decoder.decode(bytes.subarray(0, size));
      if (source.includes('\0')) throw Error('behavior source contains a NUL');
      const js = typed ? lowerBehaviorTypeScript(source, root) : source;
      if (Buffer.byteLength(js) > jsLimit) throw Error('generated JavaScript exceeds 128 KiB');
      return js;
    } finally {
      fs.closeSync(fd);
    }
  } catch (error) {
    throw Error(`${where} ${JSON.stringify(path)}: ${error instanceof Error ? error.message : String(error)}`);
  }
}

export function planAuthoredBehavior(root: string, projectId: string, declarationGroup: unknown,
  inspection: SceneInspection, allowNative: boolean, inventory?: BehaviorCapabilityInventory) {
  const group = object(declarationGroup, ['modules', 'fixedStep'], 'behaviors');
  if (!Array.isArray(group.modules) || group.modules.length < 1 || group.modules.length > 64) {
    throw Error('behaviors.modules: expected 1–64 declarations');
  }
  const { dt, steps } = group.fixedStep === undefined ? { dt: 1 / 60, steps: 1 } :
    object(group.fixedStep, ['dt', 'steps'], 'behaviors.fixedStep');
  if (typeof dt !== 'number' || !(dt > 0 && dt <= 1) || typeof steps !== 'number' ||
    !Number.isInteger(steps) || steps < 1 || steps > 120) {
    throw Error('behaviors.fixedStep: expected 0 < dt <= 1 and 1–120 integer steps');
  }
  const scene = { models: inspection.instances.map(({ id, transform }) => ({
    id, position: [transform[3], transform[7], transform[11]],
  })) };
  if (scene.models.length > 64) throw Error('behavior host supports at most 64 scene instances');
  const ids = new Set(scene.models.map(model => model.id));
  const bound = new Set<string>();
  const behaviors: Script[] = [];
  const native: Native[] = [];
  group.modules.forEach((value: unknown, i) => {
    const where = `behaviors.modules[${i}]`;
    const declaration = object(value, ['model', 'program', 'module', 'refs', 'sources', 'initial', 'deltas', 'capabilities'], where);
    const { program, module, sources, initial, deltas } = declaration;
    const controller = Object.hasOwn(declaration, 'program');
    const model = controller ? program : declaration.model;
    if (typeof model !== 'string' || bound.has(model) ||
        (controller ? Object.hasOwn(declaration, 'model') || ids.has(model) || !/^[A-Za-z0-9_.-]{1,128}$/.test(model) : !ids.has(model))) {
      throw Error(`${where}: expected one unique model or app program identity`);
    }
    bound.add(model);
    const suffix = typeof module === 'string' ? extname(module) : '';
    if (typeof module === 'string' && (suffix === '.js' || suffix === '.ts') && !module.endsWith('.d.ts')) {
      if (Buffer.byteLength(module) > 127) throw Error(`${where}.module: script path must fit in 127 UTF-8 bytes`);
      if (sources !== undefined || initial !== undefined || deltas !== undefined) throw Error(`${where}: unexpected native fields on script behavior`);
      const refs = declaration.refs === undefined ? [] : declaration.refs;
      if (!Array.isArray(refs) || refs.length > 64 || refs.some(ref => typeof ref !== 'string' || !ids.has(ref)) ||
        new Set(refs).size !== refs.length) throw Error(`${where}.refs: expected unique scene instance IDs`);
      if (controller && refs.length) throw Error(`${where}.refs: app programs cannot hold model handles`);
      const at = `${where}.capabilities`;
      let capabilities: Capabilities | undefined;
      if (declaration.capabilities !== undefined) {
        const otherFields = ['actions', 'positions', 'properties'];
        const requested = object(declaration.capabilities, [...scopedCapabilityFields, ...otherFields], at);
        const {events, localEvents, frameworkEvents, uiText, projection} =
          compileScopedCapabilities({ ...requested, events: requested.events ?? [] }, inventory, at, otherFields);
        if (Object.hasOwn(requested, 'properties') && !inventory)
          throw Error(`${at}.properties: requires the packaged scene runtime`);
        const hasPositions = Object.hasOwn(requested, 'positions');
        if (hasPositions && requested.positions !== 'read') throw Error(`${at}.positions: expected "read"`);
        capabilities = {
          events: events ?? [],
          actions: capabilityIds(requested.actions ?? [], inventory?.actions, `${at}.actions`),
          ...(hasPositions ? { positions: 'read' } : {}),
          ...(localEvents !== undefined && { localEvents }),
          ...(frameworkEvents !== undefined && { frameworkEvents }),
          ...(uiText !== undefined && { uiText }),
          ...(projection !== undefined && { projection }),
        };
      }
      behaviors.push({ model, ...(controller && {controller:true as const}), label: module,
        source: readScript(root, module, where, suffix === '.ts'), refs, ...(capabilities && { capabilities }) });
      return;
    }
    if (!allowNative || controller) throw Error(`${where}: standalone release compilation only accepts .js or .ts behavior source`);
    if (declaration.refs !== undefined || declaration.capabilities !== undefined || (sources !== undefined && module !== undefined) ||
      (sources === undefined && (typeof module !== 'string' || extname(module) !== libraryExtension))) {
      throw Error(`${where}: expected .js, .ts, ${libraryExtension}, or native sources (no mixed module fields)`);
    }
    if (!Array.isArray(deltas) || deltas.length > 4096) throw Error(`${where}.deltas: expected 0–4096 signed integers`);
    const calls = { model, initial: int32(initial, `${where}.initial`), deltas: deltas.map(delta => int32(delta, `${where}.deltas`)) };
    if (sources === undefined) {
      const library = projectFile(root, module, `${where}.module`);
      if (extname(library) !== libraryExtension) throw Error(`${where}.module: canonical file must end in ${libraryExtension}`);
      native.push({ ...calls, library });
      return;
    }
    if (!Array.isArray(sources) || !sources.length || sources.length > 64) throw Error(`${where}.sources: expected 1–64 C/C++ sources`);
    const files = sources.map((source, index) => {
      const file = projectFile(root, source, `${where}.sources[${index}]`);
      if (!['.c', '.cpp'].includes(extname(file))) throw Error(`${where}.sources[${index}]: expected .c or .cpp`);
      return file;
    });
    if (new Set(files).size !== files.length) throw Error(`${where}.sources: duplicate canonical file`);
    native.push({ ...calls, sources: files });
  });
  if (scene.models.length + behaviors.filter(binding => binding.controller).length > 64)
    throw Error('behavior host supports at most 64 scene instances and app programs combined');
  const input = { format: 'domiro.behavior.input/1', scene, behaviors, fixedStep: { dt, steps } };
  const releaseId = createHash('sha256').update(JSON.stringify([projectId, input])).digest('hex');
  return { projectId, input: { ...input, releaseId }, native };
}

function projectPlan(root: string) {
  projectFile(root, 'domiro.project.json', 'project marker');
  const { projectId, groups } = listProject(root);
  return planAuthoredBehavior(root, projectId, groups.behaviors, inspectScene(root), true);
}

function binary(name: string): string {
  const directory = name === 'domiro-behavior' ? selectEngine(binDir, 'js') : binDir;
  const path = join(directory, `${name}${executable}`);
  if (!fs.lstatSync(path, { throwIfNoEntry: false })?.isFile()) throw Error(`missing installed behavior host: ${path}`);
  return path;
}

function runHost(path: string, input: unknown, inputLimit: number, scratch: string, recheck: () => void): unknown {
  const bytes = Buffer.from(JSON.stringify(input));
  if (bytes.length > inputLimit) throw Error(`${path}: behavior input exceeds host limit`);
  const env = { PATH: binDir, TMPDIR: scratch, TEMP: scratch, TMP: scratch, LC_ALL: 'C',
    ...(windows ? { SystemRoot: process.env.SystemRoot } : {}) };
  recheck(); // Must immediately precede launching the executable that consumes project code.
  const child = spawnSync(path, ['--stdin-v1'], {
    cwd: scratch, input: bytes, env, windowsHide: true, maxBuffer: 4 * 1024 * 1024, timeout: 30_000,
  });
  if (child.error) throw child.error;
  const stderr = child.stderr.toString('utf8').trim();
  let result: unknown;
  try { result = JSON.parse(decoder.decode(child.stdout)); } catch { /* malformed or absent host result */ }
  if (child.status !== 0) {
    const error = isRecord(result) && isRecord(result.error) ? JSON.stringify(result.error) : JSON.stringify(stderr);
    throw Error(`${path}: behavior host failed (${child.status ?? child.signal}): ${error}`);
  }
  return result;
}

function runNative(entry: Native, index: number, scratch: string, runner: string, recheck: () => void) {
  const file = `native-${index}${libraryExtension}`;
  const library = join(scratch, file);
  if ('sources' in entry) {
    const installation = dirname(binDir);
    const api = join(installation, 'native.cjs');
    if (!fs.lstatSync(join(installation, 'installation.json'), { throwIfNoEntry: false })?.isFile() ||
      !fs.lstatSync(api, { throwIfNoEntry: false })?.isFile()) {
      throw Error('native behavior sources require an installed Domiro package with a verified private C/C++ toolchain');
    }
    recheck();
    const adapter: unknown = createRequire(import.meta.url)(api);
    if (!isRecord(adapter) || typeof adapter.buildNative !== 'function') throw Error('installed package has no native behavior build adapter');
    // buildNative verifies packageToolchain and never falls back to PATH or project commands.
    recheck();
    adapter.buildNative(installation, library, entry.sources);
  } else {
    fs.copyFileSync(entry.library, library, fs.constants.COPYFILE_EXCL);
  }
  const { model, initial, deltas } = entry;
  const result = runHost(runner, { library, initial, deltas }, 65_536, scratch, recheck);
  if (!isRecord(result) || !Array.isArray(result.values) || result.values.length !== deltas.length) {
    throw Error(`native behavior ${JSON.stringify(model)}: invalid values returned by installed host`);
  }
  const values = result.values.map(value => int32(value, `native behavior ${JSON.stringify(model)} result`));
  return { replay: { model, library: file, initial, deltas }, result: { model, values } };
}

export function behaviorCommand(args: string[]): unknown {
  const [action, ...opts] = args;
  const flags = new Map<string, string>();
  if (action !== 'preview' && action !== 'build') throw Error(usage);
  for (let i = 0; i < opts.length; i += 2) {
    const [name, value] = [opts[i], opts[i + 1]];
    if (!name || (name !== '--project' && (action !== 'build' || name !== '--output')) ||
      flags.has(name) || !value || value.startsWith('--')) throw Error(usage);
    flags.set(name, value);
  }
  const outputArg = flags.get('--output');
  if (action === 'build' && !outputArg) throw Error(usage);
  const requested = flags.get('--project') ?? '.';
  const {root, recheck} = captureProjectDirectory(requested, 'behavior preparation');
  const plan = projectPlan(root);
  const jsHost = plan.input.behaviors.length ? binary('domiro-behavior') : undefined;
  const nativeHost = plan.native.length ? binary('domiro-native-behavior') : undefined;
  const output = outputArg ? resolve(outputArg) : undefined;
  if (output && fs.lstatSync(output, { throwIfNoEntry: false })) throw Error(`behavior output already exists: ${output}`);
  const temp = fs.realpathSync.native(tmpdir());
  if (inside(root, temp)) throw Error('behavior scratch directory must be outside the project');
  const scratch = fs.mkdtempSync(join(temp, 'domiro-behavior-'));
  try {
    const js = jsHost ? runHost(jsHost, plan.input, 2 * 1024 * 1024, scratch, recheck) : null;
    if (jsHost && (!isRecord(js) || js.format !== 'domiro.behavior.result/1' || js.ok !== true ||
      js.releaseId !== plan.input.releaseId || js.stepsCompleted !== plan.input.fixedStep.steps || !Array.isArray(js.snapshot))) {
      throw Error('invalid success result from behavior host');
    }
    const native = nativeHost ? plan.native.map((entry, index) => runNative(entry, index, scratch, nativeHost, recheck)) : [];
    const result = { projectRoot: root, projectId: plan.projectId, js, native: native.map(entry => entry.result) };
    if (!output) return result;
    recheck();
    fs.mkdirSync(output); // No overwrite, including a concurrently created empty directory.
    const published: string[] = [];
    try {
      for (const { replay } of native) {
        const destination = join(output, replay.library);
        fs.copyFileSync(join(scratch, replay.library), destination, fs.constants.COPYFILE_EXCL);
        published.push(destination);
      }
      const replay = { format: 'domiro.behavior.build/1', projectId: plan.projectId, js: jsHost ? plan.input : null,
        native: native.map(entry => entry.replay) };
      fs.writeFileSync(join(output, 'behavior.json'), JSON.stringify(replay, null, 2) + '\n', { flag: 'wx' });
    } catch (error) {
      for (const file of published) fs.rmSync(file, { force: true });
      try { fs.rmdirSync(output); } catch { /* never erase unexpected files */ }
      throw error;
    }
    return { ...result, output };
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }
}
