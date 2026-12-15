import fs from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { dirname, isAbsolute, join, relative, sep } from 'node:path';
import { type SceneInspection } from './assets';
import { behaviorBinDir, compileScopedCapabilities, type BehaviorCapabilityInventory, type ScopedBehaviorCapabilities } from './behavior';
import { boundedRegularFile, contentDigest, isDigest } from './release-behavior';
import { isRecord } from './settings';
import { captureProjectDirectory } from './project-identity';
import { compileInputComponents, hasSurfaceInputCapabilities, surfaceInputInventory } from './surface-input';

export const nativeFrameFormat = 'domiro.app.native-frame/1';
export const nativeImageLimit = 64 * 1024 * 1024;
const extension = process.platform === 'win32' ? '.dll' : '.so';

type Ref = { alias: string; model: string; writable: boolean };
type NativeCapabilities = ScopedBehaviorCapabilities & { positions?: 'read' };
type Binding = {
  model: string; controller?: true; library: string; sha256: string; refs: Ref[]; actions?: string[];
  capabilities?: NativeCapabilities;
};
export type CompiledNativeFrame = {
  descriptor: { format: typeof nativeFrameFormat; modules: Binding[] };
  files: Map<string, Uint8Array>;
};

function fields(value: unknown, keys: string[], where: string, optional: string[] = []): Record<string, unknown> {
  if (!isRecord(value) || !keys.every(key => Object.hasOwn(value, key)) || Object.keys(value).some(key => !keys.includes(key) && !optional.includes(key))) {
    throw Error(`${where}: invalid native frame declaration`);
  }
  return value;
}

function declarations(value: unknown, where: string): unknown[] {
  if (!Array.isArray(value) || !value.length || value.length > 16) throw Error(`${where}: expected 1–16 native frame modules`);
  return value;
}

function stableId(value: unknown): value is string {
  return typeof value === 'string' && value.length > 0 && Buffer.byteLength(value) <= 128 && !/[\x00-\x1f\x7f\uD800-\uDFFF]/u.test(value);
}

function controllerId(value: unknown): value is string {
  return typeof value === 'string' && /^[A-Za-z0-9_.-]{1,128}$/.test(value);
}

function actionAllowlist(entry: Record<string, unknown>, tools: ReadonlySet<string>, where: string): { actions?: string[] } {
  if (!Object.hasOwn(entry, 'actions')) return {};
  const { actions } = entry;
  if (!Array.isArray(actions) || actions.length > 64) throw Error(`${where}: expected 0–64 native frame action IDs`);
  const seen = new Set<string>();
  return { actions: Array.from(actions, (id: unknown, index) => {
    const at = `${where}[${index}]`;
    if (!stableId(id) || id.includes('*')) throw Error(`${at}: invalid native frame action ID`);
    if (seen.has(id)) throw Error(`${at}: duplicate native frame action ID ${JSON.stringify(id)}`);
    if (!tools.has(id)) throw Error(`${at}: undeclared tool ${JSON.stringify(id)}`);
    seen.add(id);
    return id;
  }) };
}

function references(value: unknown, self: string, modelIds: ReadonlySet<string> | undefined, where: string): Ref[] {
  if (!Array.isArray(value) || value.length > 32) throw Error(`${where}: expected 0–32 native frame references`);
  const aliases = new Set<string>(), targets = new Set<string>();
  return value.map((entry: unknown, index) => {
    const at = `${where}[${index}]`;
    const { alias, model, writable } = fields(entry, ['alias', 'model', 'writable'], at);
    if (!stableId(alias) || aliases.has(alias) || !stableId(model) || model === self || targets.has(model) ||
      (modelIds && !modelIds.has(model)) || typeof writable !== 'boolean') throw Error(`${at}: invalid or duplicate native frame reference`);
    aliases.add(alias); targets.add(model);
    return { alias, model, writable };
  });
}

function inside(base: string, path: string) {
  const offset = relative(base, path);
  return offset !== '..' && !offset.startsWith(`..${sep}`) && !isAbsolute(offset);
}

function sourceFile(root: string, value: unknown, where: string): string {
  if (typeof value !== 'string' || !value.split('/').every(part => /^[\w.-]+$/.test(part) && part !== '.' && part !== '..' && !part.endsWith('.')) ||
      !/\.(?:c|cpp)$/.test(value)) throw Error(`${where}: expected a portable project-relative .c or .cpp file`);
  const path = join(root, value);
  const canonical = fs.realpathSync.native(path);
  if (!inside(root, canonical) || canonical !== path || !fs.lstatSync(path).isFile()) {
    throw Error(`${where}: expected a canonical regular source inside the project`);
  }
  return path;
}

// Manifest-level references only; the Player validates hydrated nodes/joints.
type PackedCapabilityInventory = {
  events?: unknown; panels?: unknown; viewports?: unknown; deformation?: unknown;
  propertyClips?: unknown; inboundMessages?: unknown;
  behaviorModels?: unknown; display?: unknown; inputComponents?: unknown;
  webSurfaces?: unknown;
};

function packedCapabilities(manifest: PackedCapabilityInventory, tools: ReadonlySet<string>): BehaviorCapabilityInventory {
  const has = (rows: unknown, key: string, id: string) =>
    Array.isArray(rows) && rows.some(row => isRecord(row) && row[key] === id);
  const panel = (id: string) => has(manifest.panels, 'id', id);
  const surfaceInput = surfaceInputInventory(manifest.display,
    compileInputComponents(manifest.inputComponents,manifest.display,manifest.webSurfaces));
  return {
    events: new Set(Array.isArray(manifest.events) ? manifest.events.flatMap(row =>
      isRecord(row) && typeof row.type === 'string' ? [row.type] : []) : []),
    actions: tools,
    localEvent: scope => panel(scope.panel),
    uiText: scope => stableId(scope.panel) && stableId(scope.node) && panel(scope.panel),
    projection: scope => stableId(scope.viewport) && has(manifest.viewports, 'id', scope.viewport) &&
      ('world' in scope || (stableId(scope.instance) && stableId(scope.joint) &&
        Array.isArray(manifest.deformation) && manifest.deformation.some(row =>
          isRecord(row) && row.instance === scope.instance && row.mesh === scope.mesh))),
    frameworkEvent: ({type, action, instance, clip, panel: panelId}) =>
      action !== undefined ? tools.has(action) : instance !== undefined ? has(manifest.deformation, 'instance', instance)
        : clip !== undefined ? has(manifest.propertyClips, 'id', clip) : panelId !== undefined ? panel(panelId)
        : type === 'connection.changed' || (type.startsWith('message.') && has(manifest.inboundMessages, 'type', type.slice(8))),
    surfaceInput: surfaceInput.check,
    webPages: new Set(Array.isArray(manifest.webSurfaces) ? manifest.webSurfaces.flatMap(row =>
      isRecord(row) && typeof row.id === 'string' ? [row.id] : []) : []),
  };
}

function capabilities(entry: Record<string, unknown>, inventory: BehaviorCapabilityInventory, where: string, controller: boolean) {
  if (!Object.hasOwn(entry, 'capabilities')) return {};
  const at = `${where}.capabilities`;
  const scoped: NativeCapabilities = compileScopedCapabilities(entry.capabilities, inventory, at, ['positions']);
  if (isRecord(entry.capabilities) && Object.hasOwn(entry.capabilities, 'positions')) {
    if (controller || entry.capabilities.positions !== 'read')
      throw Error(`${at}.positions: only a model binding may declare "read"`);
    scoped.positions = 'read';
  }
  if (!Object.keys(scoped).length) throw Error(`${at}: expected at least one scoped capability field`);
  return { capabilities: scoped };
}

export function nativePublisher(event: unknown): string | undefined {
  if (!isRecord(event) || !isRecord(event.publisher) || !Object.hasOwn(event.publisher, 'runtime')) return;
  const {program, runtime} = fields(event.publisher, ['program', 'runtime'], 'events[].publisher');
  if (runtime !== 'native' || !stableId(program)) throw Error('events[].publisher: expected exact native program identity');
  if (Object.hasOwn(event, 'payload') || Object.hasOwn(event, 'fields'))
    throw Error('events[].publisher: native program supplies the payload');
  return program;
}

export function nativeFrameSdkSupported(built: unknown, requiresProperties: boolean, requiresCapabilities: boolean, library: string) {
  const abi = isRecord(built) ? built.sdkAbi : undefined;
  if (requiresCapabilities && abi !== 4)
    throw Error(`${library}: native frame bindings, capabilities and publication require an installed frame SDK ABI 4 toolchain`);
  if (requiresProperties && abi !== 3 && abi !== 4)
    throw Error(`${library}: native frame properties require an installed frame SDK ABI 3 or 4 toolchain`);
  if (abi !== 2 && abi !== 3 && abi !== 4)
    throw Error(`${library}: installed native frame builder does not report SDK ABI 2, 3 or 4; install a matching toolchain`);
}

export function nativeFrameCapabilitiesRequired(manifest: { nativeFrame?: CompiledNativeFrame['descriptor']; events?: unknown[] }) {
  return manifest.nativeFrame?.modules.some(row => row.capabilities &&
    Object.keys(row.capabilities).some(field => field !== 'positions')) ||
    manifest.events?.some(event => nativePublisher(event) !== undefined);
}

export function nativeFrameBindingsRequired(manifest: { nativeFrame?: CompiledNativeFrame['descriptor'] }) {
  return manifest.nativeFrame?.modules.some(row => row.controller || row.capabilities?.positions === 'read') === true;
}

export function validateNativeFrameHostBindings(response: { protocol?: unknown; nativeFrameBindings?: unknown }, location: string) {
  if (response.protocol !== 'domiro.run/1' || response.nativeFrameBindings !== 1)
    throw Error(`${location}: native host does not support packaged native frame bindings`);
}

export function nativeFrameEventsRequired(manifest: { nativeFrame?: CompiledNativeFrame['descriptor']; events?: unknown[] }) {
  return manifest.nativeFrame?.modules.some(({capabilities: c}) => c &&
    (c.events !== undefined || c.localEvents !== undefined || c.frameworkEvents !== undefined)) ||
    manifest.events?.some(event => nativePublisher(event) !== undefined);
}

export function nativeFrameHeadlessError(descriptor: CompiledNativeFrame['descriptor']): string | undefined {
  for (const { capabilities: c } of descriptor.modules) {
    if (!c) continue;
    if (hasSurfaceInputCapabilities(c))
      return 'surface input requires the Windows desktop Player (--desktop)';
    if (c.projection || c.uiText || c.localEvents?.length)
      return 'native frame desktop capabilities require the desktop Player (--desktop)';
    if (c.frameworkEvents?.some(({type}) => type === 'web.message' || /^(animation|property|panel)\./.test(type)))
      return 'native frame desktop framework events require the desktop Player (--desktop)';
  }
}

export function readNativeFrameDescriptor(value: unknown, packedTools: unknown,
  manifest: PackedCapabilityInventory = {}): CompiledNativeFrame['descriptor'] {
  const group = fields(value, ['format', 'modules'], 'nativeFrame');
  if (group.format !== nativeFrameFormat) throw Error('invalid native frame release format');
  const names = new Map<string, number>();
  if (Array.isArray(packedTools)) for (const tool of packedTools) {
    if (isRecord(tool) && Object.hasOwn(tool, 'name') && typeof tool.name === 'string') {
      names.set(tool.name, (names.get(tool.name) ?? 0) + 1);
    }
  }
  const tools = new Set([...names].filter(([, count]) => count === 1).map(([name]) => name));
  const inventory = packedCapabilities(manifest, tools);
  const rows = manifest.behaviorModels;
  const modelIds = Array.isArray(rows) ? new Set(rows.map(row => {
    if (!isRecord(row) || typeof row.id !== 'string' || !row.id) throw Error('invalid native frame model inventory');
    return row.id;
  })) : undefined;
  if (Array.isArray(rows) && (modelIds!.size !== rows.length || rows.length > 64))
    throw Error('invalid or duplicate native frame model inventory');
  const self = new Set<string>();
  const modules = declarations(group.modules, 'nativeFrame.modules').map((entry, index) => {
    const at = `nativeFrame.modules[${index}]`;
    const binding = fields(entry, ['model', 'library', 'sha256', 'refs'], at, ['actions', 'capabilities', 'controller']);
    const { model, library, sha256, refs } = binding;
    const controller = Object.hasOwn(binding, 'controller');
    const scope = capabilities(binding, inventory, at, controller);
    if ((controller || scope.capabilities?.positions === 'read') && !modelIds)
      throw Error(`${at}: native frame binding requires a declared model inventory (which may be empty for controllers)`);
    if (!stableId(model) || self.has(model) || library !== `native-frame-${index}${extension}` || !isDigest(sha256) ||
        (controller ? binding.controller !== true || !controllerId(model) || modelIds?.has(model)
          : modelIds && !modelIds.has(model))) {
      throw Error(`${at}: invalid or duplicate native frame release identity`);
    }
    self.add(model);
    const referencesForBinding = references(refs, model, modelIds, `${at}.refs`);
    if (controller && referencesForBinding.length) throw Error(`${at}.refs: native controller cannot hold model references`);
    return { model, ...(controller && { controller: true as const }), library, sha256, refs: referencesForBinding,
      ...actionAllowlist(binding, tools, `${at}.actions`), ...scope };
  });
  if (Array.isArray(manifest.events)) for (const event of manifest.events) {
    const program = nativePublisher(event);
    if (program !== undefined && !self.has(program))
      throw Error('native program publisher references an unknown native frame model or controller');
  }
  return { format: nativeFrameFormat, modules };
}

export function compileNativeFrame(canonicalRoot: string, authored: unknown, scene: SceneInspection, tools: ReadonlySet<string>,
  requiresProperties = false, inventory: BehaviorCapabilityInventory = {events: new Set(), actions: tools},
  publishers: ReadonlySet<string> = new Set()): CompiledNativeFrame | undefined {
  if (authored === undefined) return undefined;
  const {root, recheck} = captureProjectDirectory(canonicalRoot, 'native frame compilation');
  if (canonicalRoot !== root) throw Error('native frame compilation requires the canonical authored project root');
  const group = fields(authored, ['modules'], 'nativeFrame');
  const modelIds = new Set(scene.instances.map(instance => instance.id));
  if (modelIds.size > 64) throw Error('native frame supports at most 64 scene instances');
  const seen = new Set<string>();
  const plan = declarations(group.modules, 'nativeFrame.modules').map((entry, index) => {
    const at = `nativeFrame.modules[${index}]`;
    const declaration = fields(entry, ['sources'], at, ['model', 'program', 'refs', 'actions', 'capabilities']);
    const controller = Object.hasOwn(declaration, 'program');
    const { sources, refs } = declaration;
    const model = controller ? declaration.program : declaration.model;
    if (!stableId(model) || seen.has(model) || (controller
      ? Object.hasOwn(declaration, 'model') || !controllerId(model) || modelIds.has(model)
      : !modelIds.has(model))) throw Error(`${at}: expected one unique scene model or native controller program`);
    if (controller && Object.hasOwn(declaration, 'refs')) throw Error(`${at}.refs: native controller cannot declare model references`);
    seen.add(model);
    if (!Array.isArray(sources) || !sources.length || sources.length > 32) throw Error(`${at}.sources: expected 1–32 sources`);
    const files = sources.map((source, i) => sourceFile(root, source, `${at}.sources[${i}]`));
    if (new Set(files).size !== files.length) throw Error(`${at}.sources: duplicate source`);
    return { model, controller, files, refs: references(refs ?? [], model, modelIds, `${at}.refs`),
      ...actionAllowlist(declaration, tools, `${at}.actions`), ...capabilities(declaration, inventory, at, controller) };
  });
  const installation = dirname(behaviorBinDir);
  const api = join(installation, 'native.cjs');
  if (!fs.lstatSync(join(installation, 'installation.json'), { throwIfNoEntry: false })?.isFile() ||
      !fs.lstatSync(api, { throwIfNoEntry: false })?.isFile()) {
    throw Error('native frame compilation requires an installed verified private C/C++ toolchain');
  }
  recheck();
  const adapter: unknown = createRequire(import.meta.url)(api);
  if (!isRecord(adapter) || typeof adapter.buildNativeFrame !== 'function') throw Error('installed package has no verified native frame builder');
  const { buildNativeFrame } = adapter;
  const temporary = fs.realpathSync.native(tmpdir());
  if (inside(root, temporary)) throw Error('native frame compiler scratch must be outside the project');
  const scratch = fs.mkdtempSync(join(temporary, 'domiro-native-frame-'));
  const files = new Map<string, Uint8Array>();
  let imageBytes = 0;
  try {
    const modules = plan.map(({ model, controller, files: inputs, refs, actions, capabilities }, index) => {
      const library = `native-frame-${index}${extension}`;
      const output = join(scratch, library);
      recheck();
      const built: unknown = buildNativeFrame(installation, output, inputs);
      nativeFrameSdkSupported(built, requiresProperties, controller || capabilities !== undefined || publishers.has(model), library);
      const bytes = boundedRegularFile(output, nativeImageLimit - imageBytes);
      if (!bytes.length) throw Error('native frame builder produced an empty image');
      imageBytes += bytes.length;
      files.set(library, bytes);
      return { model, ...(controller && { controller: true as const }), library, sha256: contentDigest(bytes), refs,
        ...(actions !== undefined && { actions }), ...(capabilities !== undefined && { capabilities }) };
    });
    recheck();
    return { descriptor: { format: nativeFrameFormat, modules }, files };
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }
}
