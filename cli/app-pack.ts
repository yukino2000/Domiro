import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { spawnSync } from 'node:child_process';
import { basename, dirname, isAbsolute, join, relative, resolve, sep } from 'node:path';
import license from '../LICENSE' with { type: 'text' };
import hostLicense from '../runtime-host/vendor/nlohmann-json.LICENSE' with { type: 'text' };
import panelNotices from '../ui-panel/THIRD_PARTY_NOTICES' with { type: 'text' };
import layoutNotices from '../ui-layout/THIRD_PARTY_NOTICES' with { type: 'text' };
import runtimeNotices from '../runtime/THIRD_PARTY_NOTICES' with { type: 'text' };
import { engineFiles, webEngineFiles as requiredWebEngineFiles } from '../packaging/engine-catalogue.cjs';
import { inspectScene, meshDrawRows, transformPosition, type MeshBuildSession, type SceneInspection } from './assets';
import { compilePoseAssets, type CompiledPoseAssets } from './pose-assets';
import { compileRenderScene } from './render-scene';
import { PackedGeometry } from './packed-geometry';
import {unitVector} from './render-materials';
import { compileCameraTextures } from './camera-textures';
import { inspectDrawableFormats, inspectTextureBlits } from './render-blit';
import { compileCanvasMounts, type CanvasMotionIds, type RawCanvasPanel } from './canvas-mounts';
import { compileWebSurfaces, packageFileTree, validateWebCanvasTargets, type PackedWebSurface } from './web-surfaces';
import { createShaderInspector, discreteUniform, shaderUniformColumns, shaderUniformType, shaderUniformValue, shaderUniformWidths, type ShaderDiscrete, type ShaderUniformComponent,
  type ShaderUniformType, type ShaderToolOptions } from './render-shader';
import { parseShaderGlobals, reflectedUniformType, shaderGlobalRecords, shaderHostKeys, validateShaderGlobals,
  type HostUniformProperty, type ShaderGlobals, type ShaderHost, type ShaderPropertyInventory } from './shader-host-properties';
import { engineNotices } from './engine-store';
import { behaviorComponentFile, createFileVerifier, type EngineFile, resolveEngine, behaviorSourceFile, boundedRegularFile, compileReleasedBehavior, contentDigest,
  readPackedBehaviorSource, type ReleasedBehavior } from './release-behavior';
import { cliBinDir, runtimeTimeout } from './runtime-paths';
import { reservedBehaviorEventType, type BehaviorCapabilityInventory } from './behavior';
import { compileNativeFrame, nativeFrameBindingsRequired, nativeFrameCapabilitiesRequired, nativeFrameEventsRequired, nativePublisher,
  validateNativeFrameHostBindings, type CompiledNativeFrame } from './native-frame-release';
import { hasQualityEffects, needsRichRenderQuality, resolveRenderQuality, selectProjectProfile, type RenderQuality } from './settings';
import { cameraDefaults, fovLimit, localBehaviorEventTypes, panelTransformLimits, panelTransformModes, profileBuildFields, projections,
  projectRootFields, removedPanelOps, renderingSettings, shadingStyles, surfaceFixedDip } from './config-metadata';
import { parseEnvironment, readGlobalEnvironment, resolveEnvironment, type AmbientEnvironment } from './environment';
import { compileInputComponents, hasSurfaceInputCapabilities, primaryCanvasNeedsInputComponents, sceneHasPrimaryCanvas,
  surfaceInputInventory, surfaceInputNamespace, type InputComponent } from './surface-input';

type JsonObject = Record<string, unknown>;
type ClipWait = { op: 'playUntilMarker'; instance: string; clip: string; marker: string; timeoutMs: number };
type ActionNode =
  | { op: 'sequence' | 'parallel'; children: ActionNode[] }
  | { op: 'wait'; durationMs: number }
  | { op: 'emit'; marker: string }
  | ClipWait;
type Channel = { target: string; name: string };
type Plan = { lane: 'foreground' | 'background'; channels: Channel[]; root: ActionNode };
type Action = { durationMs: number } | { plan: Plan };
type Tool = {
  name: string;
  inputSchema: JsonObject;
  description: string;
} & Action;
type GripPublisher = { grab: { instance: string; phase: 'pressed' | 'released' | 'cancelled' } };
type StaticPublisher = GripPublisher | { action: string; marker: string };
type PublicEvent = {
  type: string;
  description: string;
  payloadSchema: JsonObject;
  visibility: 'public';
  scope: 'current-user' | { permission: string; session: string };
} & (
  | { publisher: StaticPublisher; payload: JsonObject }
  | { publisher: { program: string; runtime?: 'native' } }
);
type InboundMessage = { type: string; description: string; payloadSchema: JsonObject };
type Display = { surfaces: [JsonObject, ...JsonObject[]] };
type CameraVector = [number, number, number];
type Camera = {
  id: string; projection: 'orthographic' | 'perspective'; eye: CameraVector; target: CameraVector; up: CameraVector;
  orthoHeight?: number; fovYDegrees?: number; near?: number; far?: number;
  cullMask?: number;
  exposure?: number;
  postProcess?: string;
  environment?: {ambient: Partial<AmbientEnvironment>};
};
type Viewport = { id: string; camera: string };
type Visual<Binding = PresentationBinding> = {
  display?: Display; presentation?: { bindings: Binding[] }; cameras?: Camera[]; viewports?: Viewport[];
};
type TriangleRange = { triangleOffset: number; triangleCount: number };
type HierarchyRow = TriangleRange & { id: string; parent: string | null };
type BehaviorModel = TriangleRange & { id: string; translation: [number, number, number] };
type CompileOptions = { behavior?: 'release'; nativeFrame?: 'preview'; meshSession?: MeshBuildSession; profile?: string;
  shaderTools?: ShaderToolOptions; indexedGeometry?: boolean; webSurfaces?: 'deny' };
type Span = { offset: number; count: number };
type Grab = { instance: string; mesh: string; face: string; ranges: Span[] } & (
  | { mode: 'static'; moveRanges: Span[] }
  | { mode: 'rig'; body: string; point: [number, number, number] }
);
type Interaction = { grabs: Grab[]; rigs?: JsonObject[] };
type ChainVector = [number, number, number];
type ChainMotion = { translation?: string; rotation?: string; pivot?: ChainVector };
type JointChain = { instance: string; mesh: string; joints: string[]; tip?: ChainVector; stiffness?: number; motion?: ChainMotion } & JsonObject;
type Attachment = {
  instance: string; mesh: string; ranges: Span[];
  source: { instance: string; mesh: string; joint: string }; jointFromModel: number[]; modelFromWorld: number[];
};
type Deformation = CompiledPoseAssets['bindings'][number] & TriangleRange;
type PanelTransform = { position?: [number, number]; scale?: [number, number]; rotation?: number; space?: 'travel' };
type PanelTransformMode = 'live' | 'snapshot';
type Panel = { id: string; resource: string; size?: [number, number]; styledContent?: true; borderless?: true;
  inSurface?: {surface: string; rect: [number, number, number, number]}; transform?: PanelTransform; transformMode?: PanelTransformMode;
  nodeTransforms?: true; nodeTransformModes?: true; localPointer?: true; scrollTree?: true };
type PanelNodeTarget = { type: unknown; root: boolean; pointer: boolean; selectable: boolean; templates: JsonObject; canvasSurface: boolean };
type PanelNodes = Map<string, Map<string, PanelNodeTarget>>;
type PanelUpdate = { op: 'panel.update'; panel: string; target: string } & (
  | { mutation: 'setText' | 'appendText'; textArg: string; keyArg?: string; node?: string }
  | { mutation: 'putChild'; keyArg: string; template: string }
  | { mutation: 'removeChild'; keyArg: string }
  | { mutation: 'setPresence'; stateArg: string }
);
type PoseControl = { instance: string } & (
  | { op: 'animation.parameter'; parameter: string; valueFrom: string }
  | ({ op: 'animation.ik'; ik: string } & ({ targetFrom: string; poleFrom: string } | { clear: true }))
  | ({ op: 'animation.morph'; morph: string } & ({ weightFrom: string } | { clear: true }))
);
type PoseDocument = {
  rig: { joints?: { id: string }[] };
  graph?: { parameters?: JsonObject };
  ik?: { id?: unknown }[];
  mesh: { vertices: { morphs?: JsonObject }[] };
  clips: Record<string, { duration?: unknown }>;
};
function isPoseControl(op: unknown): op is PoseControl['op'] {
  return op === 'animation.parameter' || op === 'animation.ik' || op === 'animation.morph';
}
type ClipTransport = { instance: string; clip: string } & (
  | { op: 'animation.pause' | 'animation.resume' }
  | { op: 'animation.seek'; seconds: number }
  | { op: 'animation.rate'; rate: number }
);
function isClipTransport(op: unknown): op is ClipTransport['op'] {
  return op === 'animation.pause' || op === 'animation.resume' || op === 'animation.seek' || op === 'animation.rate';
}

type ModelProperty = 'model.position' | 'model.scale' | 'model.rotation';
type PanelProperty = ({ kind: 'panel.position'; space?: 'travel' } | { kind: 'panel.scale' | 'panel.rotation' }) &
  { id: string; node?: string };
type UniformProperty = { kind: 'material.uniform'; id: string; slot: number; name: string; components: 1 | 2 | 3 | 4;
  instance?: string; scalar?: ShaderDiscrete; columns?: 2|3|4 };
type MaterialUniformOverride = { instance: string; slot: number; uniforms: Record<string, ShaderUniformComponent | ShaderUniformComponent[]> };
type PropertyTarget =
  | { kind: 'camera.view'; id: string; projection: Camera['projection'] }
  | ({ kind: ModelProperty; id: string; pivot: CameraVector; basis: number[]; parentBasis: number[] } & TriangleRange)
  | { kind: 'material.opacity'; id: string; slot: number }
  | UniformProperty
  | HostUniformProperty
  | PanelProperty
  | {kind:'canvasLight.position'|'canvasLight.enabled'|'canvasOccluder.position'|'canvasOccluder.enabled'; id:string}
  | {kind:'light.position'|'light.direction'; id:string};
type PropertyClip = {
  id: string; duration: number; tracks: {
    target: PropertyTarget; interpolation?: 'linear' | 'step';
    keys: { time: number; value: ShaderUniformComponent | ShaderUniformComponent[] }[];
  }[];
};
type MaterialTintValue = { rgb: [number, number, number] } | { clear: true };
type MaterialTint = { op: 'material.tint'; instance: string; slot: number } & TriangleRange & MaterialTintValue;
type AuthoredTint = { action: string; marker: string; op: 'material.tint'; instance: string; material: string } & MaterialTintValue;
type DraftBinding = Exclude<PresentationBinding, MaterialTint> | AuthoredTint;
type PresentationBinding = { action: string; marker: string } & (
  | { op: 'surface.show' | 'surface.hide'; surface: string }
  | { op: 'panel.show' | 'panel.hide'; panel: string }
  | PanelUpdate
  | { op: 'animation.play'; instance: string; clip: string; loop?: boolean }
  | ClipTransport
  | { op: 'model.mount' | 'model.unmount'; instance: string }
  | MaterialTint
  | { op: 'property.play'; clip: string; loop?: boolean }
  | PoseControl
  | { op: 'camera.activate'; viewport: string; camera: string }
);
type Presentation = { bindings: PresentationBinding[] };
type ScriptPropertyTarget = PropertyTarget | { kind: 'panel.text'; id: string; node: string } | {kind:'component.rect'; id:string};
type ScriptPropertyGrant = { program: string; runtime: 'js' | 'native'; target: ScriptPropertyTarget; access: 'read' | 'write' | 'readWrite' };
type CompilePropertyTarget = (value: unknown, where: string) => PropertyTarget;
type Manifest = {
  format: 'domiro.app/1';
  projectId: string;
  revision: string;
  scene: 'scene.tri';
  renderScene?: 'scene.render';
  readonly shaderPrograms?: { sceneSha256: string; programs: string[]; textures?: string[] };
  readonly particleSources?: true;
  readonly canvasItems?: true;
  readonly webSurfaces?: PackedWebSurface[];
  readonly audio?: AudioCue[];
  readonly inputComponents?: InputComponent[];
  readonly textureBlits?: true;
  readonly materialOutline?: true;
  readonly materialMask?: true;
  readonly materialInteriorInk?: true;
  readonly textureResidency?: true;
  readonly renderQuality?: RenderQuality;
  readonly environmentLighting?: true;
  pose: 'rest';
  tools: Tool[];
  events?: PublicEvent[];
  inboundMessages?: InboundMessage[];
  display?: Display;
  presentation?: Presentation;
  deformation?: Deformation[];
  panels?: Panel[];
  cameras?: Camera[];
  viewports?: Viewport[];
  behavior?: ReleasedBehavior['descriptor'];
  webComponentSha256?: string;
  webEngineFiles?: WebEngineFile[];
  nativeFrame?: CompiledNativeFrame['descriptor'];
  behaviorModels?: BehaviorModel[];
  lifecycleModels?: (TriangleRange & { id: string })[];
  interaction?: Interaction;
  jointChains?: JointChain[];
  attachments?: Attachment[];
  propertyClips?: PropertyClip[];
  scriptProperties?: ScriptPropertyGrant[];
  materialUniformOverrides?: MaterialUniformOverride[];
  hierarchy?: HierarchyRow[];
};

const marker = 'domiro.project.json';
const decoder = new TextDecoder('utf-8', { fatal: true });
const triangleLimit = 1_000_000;

function failure(where: string, reason: string): never {
  throw Error(`${where}: ${reason}`);
}

const message = (error: unknown) => error instanceof Error ? error.message : String(error);

function record(value: unknown, where: string, fields: readonly string[]): JsonObject {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) failure(where, 'expected an object');
  const object = value as JsonObject;
  for (const key of Object.keys(object)) {
    if (!fields.includes(key)) failure(where, `unsupported field ${JSON.stringify(key)}`);
  }
  return object;
}

function list(value: unknown, where: string): unknown[] {
  if (!Array.isArray(value)) failure(where, 'expected an array');
  return value;
}

function text(value: unknown, where: string): string {
  if (typeof value !== 'string' || !value.trim()) failure(where, 'expected a non-empty string');
  return value;
}

function hostText(value: unknown, where: string, maxBytes: number): string {
  if (typeof value !== 'string' || /[\uD800-\uDFFF]/u.test(value) || Buffer.byteLength(value, 'utf8') > maxBytes) {
    failure(where, `expected Unicode text up to ${maxBytes} UTF-8 bytes`);
  }
  return value;
}

function insideProject(root: string, value: unknown, where: string): string {
  const path = text(value, where).replaceAll('\\', '/');
  if (path.startsWith('/') || path.includes(':') || path.includes('\0') || path.split('/').includes('..')) {
    failure(where, `expected a project-root-relative path without parent traversal, got ${JSON.stringify(value)}`);
  }
  let absolute: string;
  try {
    absolute = fs.realpathSync.native(resolve(root, path));
  } catch (error) {
    return failure(where, `cannot resolve ${JSON.stringify(value)}: ${message(error)}`);
  }
  const fromRoot = relative(root, absolute);
  if (!fromRoot || fromRoot === '..' || fromRoot.startsWith(`..${sep}`) || isAbsolute(fromRoot)) {
    failure(where, `expected a file inside the project root, got ${JSON.stringify(value)}`);
  }
  return absolute;
}

function readJson(file: string): unknown {
  try {
    if (!fs.statSync(file).isFile()) throw Error('expected a regular file');
    return JSON.parse(decoder.decode(fs.readFileSync(file)));
  } catch (error) {
    return failure(file, message(error));
  }
}

function parseRendering(value: unknown, where: string): JsonObject {
  const rendering = record(value, where, Object.keys(renderingSettings));
  if (Object.hasOwn(rendering, 'style') && rendering.style !== shadingStyles[0]) {
    failure(`${where}.style`, 'native rendering supports only toon shading');
  }
  return rendering;
}

function loadProject(root: string): JsonObject {
  const project = record(readJson(insideProject(root, marker, root)), marker, Object.keys(projectRootFields));
  if (project.format !== projectRootFields.format.allowed[0]) failure(marker, 'expected format "domiro.project/1"');
  record(project.application, `${marker}: application`, ['id', 'entryScene']);
  return project;
}

type AudioCue = {
  id: string; action: string; source: string; volumeDb: number; loop: boolean;
  spatial?: { position: number[]; unitSize: number; maxDistance: number; panningStrength: number };
};

function compileAudio(root: string, value: unknown, actions: Set<string>) {
  const files = new Map<string, Buffer>();
  if (value === undefined) return { cues: undefined, files };
  const rows = list(value,'audio');
  if (!rows.length || rows.length>16) failure('audio','expected 1..16 cues');
  const ids = new Set<string>();
  const sources = new Map<string, string>();
  let budget = 32*1024*1024;
  const cues = rows.map((raw,i): AudioCue => {
    const at = `audio[${i}]`;
    const row = record(raw,at,['id','action','source','volumeDb','loop','spatial']);
    const number = (v: unknown, name: string, min: number, max: number) => {
      if (typeof v !== 'number' || !Number.isFinite(v) || v<min || v>max)
        failure(`${at}.${name}`,`expected ${min}..${max}`);
      return v;
    };
    const id = text(row.id,at+'.id'), action = text(row.action,at+'.action');
    if (!/^[A-Za-z0-9._:-]{1,96}$/.test(id) || ids.has(id)) failure(at,'invalid or duplicate cue ID');
    ids.add(id);
    if (!actions.has(action)) failure(at,'unknown action tool');
    if (row.loop !== undefined && typeof row.loop !== 'boolean') failure(at,'loop must be boolean');
    const path = insideProject(root,row.source,at+'.source');
    let source = sources.get(path);
    if (!source) {
      const stat = fs.statSync(path);
      if (!stat.isFile() || stat.size>32*1024*1024) failure(at,'expected a WAV file up to 32 MiB');
      const data = fs.readFileSync(path);
      const digest = createHash('sha256').update(data).digest('hex');
      source = `audio-${digest}.wav`;
      if (!files.has(source)) {
        budget -= data.length;
        if (budget<0) failure(at,'audio package exceeds 32 MiB');
        files.set(source,data);
      }
      sources.set(path,source);
    }
    // The paired Player validates RIFF structure and channel layout before publication.
    const cue: AudioCue = {id,action,source,loop:row.loop===true,
      volumeDb:number(row.volumeDb===undefined ? 0 : row.volumeDb,'volumeDb',-80,0)};
    if (row.spatial !== undefined) {
      const s = record(row.spatial,at+'.spatial',['position','unitSize','maxDistance','panningStrength']);
      const position = list(s.position,at+'.spatial.position').map(v=>number(v,'spatial.position',-1e8,1e8));
      if (position.length!==3) failure(at,'spatial.position requires three coordinates');
      const unitSize = number(s.unitSize===undefined ? 1 : s.unitSize,'spatial.unitSize',0.001,1e8);
      cue.spatial = {position,unitSize,
        maxDistance:number(s.maxDistance===undefined ? 0 : s.maxDistance,'spatial.maxDistance',0,1e8),
        panningStrength:number(s.panningStrength===undefined ? 1 : s.panningStrength,'spatial.panningStrength',0,1)};
    }
    return cue;
  });
  return {cues,files};
}

function triangleStream(scene: SceneInspection, ranges?: Map<string, TriangleRange>, modelsOut?: Map<string, BehaviorModel>,
    releaseBindings?: CompiledPoseAssets['bindings']) {
  const models = new Map(scene.models.map(model => [model.path, model]));
  const meshes = new Map(scene.meshes.map(mesh => [mesh.path, mesh]));
  // Tiny diagnostic scenes cost less as text. For larger releases, avoid
  // allocating either of the two expanded per-corner text streams.
  const counts = new Map(scene.models.map(model => [model.path, model.meshes.reduce((n,path) => {
    const mesh = meshes.get(path)!;
    return n + (mesh.points ? Math.ceil(mesh.vertices.length/3) : mesh.triangles.length);
  },0)]));
  const total = scene.instances.reduce((n,i) => n + counts.get(i.model)!,0);
  if (total > triangleLimit) failure(scene.scene, `expanded geometry exceeds the ${triangleLimit}-row renderer limit`);
  const packed = releaseBindings && total>=64 ? new PackedGeometry(scene,releaseBindings) : undefined;
  let cursor=0;
  const lines = ['DOMIRO_TRIANGLES 1'];
  for (const instance of scene.instances) {
    const triangleOffset = cursor;
    for (const meshPath of models.get(instance.model)!.meshes) {
      const mesh = meshes.get(meshPath)!;
      const rows = meshDrawRows(mesh);
      ranges?.set(JSON.stringify([instance.id, meshPath]), { triangleOffset:cursor, triangleCount: rows.length });
      cursor+=rows.length;
      if (packed) {
        if (rows.length) packed.add(instance,mesh);
        continue;
      }
      const where = `${scene.scene}: instance ${JSON.stringify(instance.id)}, mesh ${meshPath}`;
      const positions = mesh.vertices.map(({ position }) => transformPosition(instance.transform, position, where).map(value => {
        const rounded = Math.fround(value);
        if (!Number.isFinite(rounded) || (rounded === 0 && value !== 0)) {
          failure(where, 'position is outside the native renderer float range');
        }
        return rounded;
      }).join(' '));
      for (const { indices } of rows) {
        lines.push(indices.map(index => positions[index]).join(' '));
      }
    }
    if (modelsOut) {
      const { transform, id } = instance;
      modelsOut.set(id, { id, triangleOffset, triangleCount: cursor - triangleOffset,
        translation: [transform[3], transform[7], transform[11]] });
    }
  }
  return packed ?? `${lines.join('\n')}\n`;
}

/** Legacy position-only export; never substitute for a project that needs its authored render state. */
export function sceneTriangles(root: string): string {
  const { manifest, files } = compileScenePackage(root);
  if (manifest.renderQuality || manifest.renderScene || manifest.cameras || manifest.deformation?.length || manifest.interaction || manifest.propertyClips) {
    failure(manifestFile, 'this scene requires native player rendering; the triangle stream alone omits authored render state');
  }
  return files.get(manifest.scene) as string;
}

const planDepth = 14;
const planNodes = 256;
const channelLimit = 32;
const maxDuration = 3_600_000;

function waitDuration(value: unknown, where: string): number {
  if (typeof value !== 'number' || !Number.isInteger(value) || value < 0 || value > maxDuration) {
    failure(where, `durationMs must be an integer from 0 to ${maxDuration}`);
  }
  return value === 0 ? 0 : value;
}

function actionPlan(value: unknown, where: string, validateClip: (clip: ClipWait, at: string) => void): Plan {
  const plan = record(value, where, ['lane', 'channels', 'root']);
  const { lane } = plan;
  if (lane !== 'foreground' && lane !== 'background') {
    failure(`${where}.lane`, 'expected foreground or background');
  }
  const rawChannels = list(plan.channels, `${where}.channels`);
  if (rawChannels.length > channelLimit) failure(`${where}.channels`, `expected at most ${channelLimit} channels`);
  const seen = new Set<string>();
  const channels = rawChannels.map((value, index) => {
    const at = `${where}.channels[${index}]`;
    const channel = record(value, at, ['target', 'name']);
    const target = hostText(text(channel.target, `${at}.target`), `${at}.target`, 128);
    const name = hostText(text(channel.name, `${at}.name`), `${at}.name`, 128);
    const key = JSON.stringify([target, name]);
    if (seen.has(key)) failure(at, 'duplicate channel target and name');
    seen.add(key);
    return { target, name };
  });

  let visited = 0;
  let primitiveNodes = 0;
  function node(value: unknown, at: string, depth: number): { node: ActionNode; duration: number; targets?: Map<string, string> } {
    if (depth > planDepth) failure(at, `action plan exceeds depth ${planDepth}`);
    if (++visited > planNodes) failure(at, `action plan exceeds ${planNodes} nodes`);
    rejectRemovedMotion(value, at);
    const object = record(value, at, ['op', 'children', 'durationMs', 'marker', 'instance', 'clip', 'timeoutMs']);
    const { op } = object;
    switch (op) {
      case 'wait': {
        record(object, at, ['op', 'durationMs']);
        const duration = waitDuration(object.durationMs, `${at}.durationMs`);
        return { node: { op, durationMs: duration }, duration };
      }
      case 'emit': {
        record(object, at, ['op', 'marker']);
        const marker = hostText(text(object.marker, `${at}.marker`), `${at}.marker`, 256);
        return { node: { op, marker }, duration: 0 };
      }
      case 'playUntilMarker': {
        record(object, at, ['op', 'instance', 'clip', 'marker', 'timeoutMs']);
        if (++primitiveNodes > 128) failure(at, 'action plan exceeds 128 clip operations');
        const bounded = (key: 'instance' | 'clip' | 'marker', max: number) => {
          const name = hostText(object[key], `${at}.${key}`, max);
          if (!name || (key === 'marker' ? /[\u0000-\u001f\u007f]/.test(name) : name.includes('\0'))) {
            failure(`${at}.${key}`, 'expected a nonempty presentation identifier without forbidden characters');
          }
          return name;
        };
        const target = bounded('instance', 128);
        const channelKey = JSON.stringify([target, 'clipPlayback']);
        seen.add(channelKey);
        if (seen.size > channelLimit) failure(`${where}.channels`, `presentation actions exceed ${channelLimit} merged channels`);
        const { timeoutMs } = object;
        if (typeof timeoutMs !== 'number' || !Number.isInteger(timeoutMs) || timeoutMs < 1 || timeoutMs > maxDuration) {
          failure(`${at}.timeoutMs`, `expected an integer from 1 to ${maxDuration}`);
        }
        const marker = bounded('marker', 256);
        const targets = new Map([[channelKey, `parallel clip waits compete for instance ${JSON.stringify(target)}`]]);
        const clipWait = { op, instance: target, clip: bounded('clip', 128), marker, timeoutMs } as const;
        validateClip(clipWait, at);
        return { node: clipWait, duration: timeoutMs, targets };
      }
      case 'sequence':
      case 'parallel': {
        record(object, at, ['op', 'children']);
        const source = list(object.children, `${at}.children`);
        if (!source.length) failure(`${at}.children`, `${op} requires at least one child`);
        let duration = 0;
        let targets: Map<string, string> | undefined;
        const children = source.map((child, index) => {
          const compiled = node(child, `${at}.children[${index}]`, depth + 1);
          duration = op === 'sequence' ? duration + compiled.duration : Math.max(duration, compiled.duration);
          if (duration > maxDuration) failure(at, `action duration exceeds ${maxDuration} ms`);
          if (compiled.targets) {
            if (!targets) targets = compiled.targets;
            else for (const [key, conflict] of compiled.targets) {
              if (op === 'parallel' && targets.has(key)) failure(at, conflict);
              targets.set(key, conflict);
            }
          }
          return compiled.node;
        });
        return { node: { op, children }, duration, targets };
      }
      default: return failure(`${at}.op`, 'expected sequence, parallel, wait, emit or playUntilMarker');
    }
  }
  return { lane, channels, root: node(plan.root, `${where}.root`, 1).node };
}

// Schema semantics live in the native Host. Check only the JSON transport and
// top-level object shape here, before serializing the authored schema.
function validateSchemaJson(value: unknown, where: string, depth: number): void {
  if (depth >= 32) failure(where, 'exceeds the native manifest JSON nesting limit');
  if (typeof value === 'number' && !Number.isFinite(value)) failure(where, 'expected a finite JSON number');
  if (typeof value === 'string') {
    if (/[\uD800-\uDFFF]/u.test(value)) failure(where, 'expected Unicode text');
  } else if (value !== null && typeof value === 'object') {
    for (const [key, child] of Object.entries(value)) {
      if (/[\uD800-\uDFFF]/u.test(key)) failure(where, 'expected Unicode object keys');
      validateSchemaJson(child, `${where}[${JSON.stringify(key)}]`, depth + 1);
    }
  }
}

function clipWaitValidator(pose: CompiledPoseAssets) {
  const timelines = new Map<string, { duration: number; markers: { time: number; name: string }[] }>();
  const resources = new Map(pose.resources.map(row => [row.path, row.content]));
  const docs = new Map<string, { clips: Record<string, JsonObject> }>();
  return ({ instance, clip, marker: awaited }: ClipWait, where: string) => {
    const rows = pose.bindings.filter(row => row.instance === instance);
    if (!rows.length) failure(`${where}.instance`, `unknown deformable instance ${JSON.stringify(instance)}`);
    let baseline: string | undefined;
    for (const row of rows) {
      const key = JSON.stringify([row.resource, clip]);
      let timeline = timelines.get(key);
      if (!timeline) {
        let doc = docs.get(row.resource);
        if (!doc) {
          doc = JSON.parse(resources.get(row.resource)!) as { clips: Record<string, JsonObject> };
          docs.set(row.resource, doc);
        }
        if (!Object.hasOwn(doc.clips, clip)) failure(`${where}.clip`, `unknown clip ${JSON.stringify(clip)} on ${row.mesh}`);
        const { duration, markers } = doc.clips[clip]!;
        if (typeof duration !== 'number' || !Number.isFinite(duration) || duration < 0) {
          failure(`${where}.clip`, `invalid clip duration on ${row.mesh}`);
        }
        const at = `${where}.clip (${row.mesh}) markers`;
        const table = markers === undefined ? [] : list(markers, at);
        if (table.length > 256) failure(at, 'expected at most 256 clip markers');
        let previous = -1;
        const names = new Set<string>();
        const compiled = table.map((value, index) => {
          const itemAt = `${at}[${index}]`;
          const item = record(value, itemAt, ['time', 'name']);
          const name = hostText(item.name, `${itemAt}.name`, 256);
          const { time } = item;
          if (!name || /[\u0000-\u001f\u007f]/.test(name)) failure(itemAt, 'invalid clip marker name');
          if (typeof time !== 'number' || !Number.isFinite(time) || time < 0 || time < previous || time > duration) {
            failure(itemAt, 'clip marker time must be nondecreasing and within the clip duration');
          }
          if (time !== previous) names.clear();
          if (names.has(name)) failure(itemAt, 'duplicate clip marker at the same time');
          names.add(name);
          previous = time;
          return { time, name };
        });
        timeline = { duration, markers: compiled };
        timelines.set(key, timeline);
      }
      if (!timeline.markers.some(item => item.name === awaited)) {
        failure(`${where}.marker`, `unknown clip marker ${JSON.stringify(awaited)} on ${row.mesh}`);
      }
      const signature = JSON.stringify(timeline);
      if (baseline !== undefined && signature !== baseline) {
        failure(`${where}.clip`, 'clip duration and marker timeline must match on every bound mesh');
      }
      baseline = signature;
    }
  };
}

function compileTools(root: string, project: JsonObject, pose: CompiledPoseAssets): Tool[] {
  const validateClip = clipWaitValidator(pose);
  const actions = new Map<string, Action>();
  if (Object.hasOwn(project, 'actions')) {
    const actionGroup = record(project.actions, `${marker}: actions`, ['sources']);
    list(actionGroup.sources, `${marker}: actions.sources`).forEach((source, index) => {
      const file = insideProject(root, source, `${marker}: actions.sources[${index}]`);
      const authored = readJson(file);
      rejectRemovedMotion(authored, file);
      const action = record(authored, file, ['format', 'id', 'op', 'durationMs', 'plan']);
      if (action.format !== 'domiro.action/1') failure(file, 'expected format "domiro.action/1"');
      const id = text(action.id, `${file}: id`);
      if (actions.has(id)) failure(file, `duplicate action ID ${JSON.stringify(id)}`);
      if (Object.hasOwn(action, 'plan')) {
        record(action, file, ['format', 'id', 'plan']);
        actions.set(id, { plan: actionPlan(action.plan, `${file}: plan`, validateClip) });
      } else {
        if (action.op !== 'wait') failure(file, 'standalone action shorthand requires op: wait; use plan for other actions');
        actions.set(id, { durationMs: waitDuration(action.durationMs, `${file}: durationMs`) });
      }
    });
  }
  if (!Object.hasOwn(project, 'mcp')) return [];
  const mcp = record(project.mcp, `${marker}: mcp`, ['tools']);
  const names = new Set<string>();
  const tools = list(mcp.tools, `${marker}: mcp.tools`);
  if (tools.length > 64) failure(`${marker}: mcp.tools`, 'native host supports at most 64 tools');
  return tools.map((value, index) => {
    const where = `${marker}: mcp.tools[${index}]`;
    const tool = record(value, where, ['name', 'action', 'inputSchema', 'description']);
    const name = hostText(text(tool.name, `${where}.name`), `${where}.name`, 128);
    if (names.has(name)) failure(where, `duplicate tool name ${JSON.stringify(name)}`);
    names.add(name);
    const action = text(tool.action, `${where}.action`);
    const compiled = actions.get(action) ?? failure(where, `unresolved action ${JSON.stringify(action)}`);
    const inputSchema = objectSchema(tool.inputSchema, `${where}.inputSchema`);
    const description = Object.hasOwn(tool, 'description') ? hostText(tool.description, `${where}.description`, 4096) : '';
    return { name, description, inputSchema, ...compiled };
  });
}

function objectSchema(value: unknown, where: string): JsonObject {
  if (value === null || typeof value !== 'object' || Array.isArray(value) || (value as JsonObject).type !== 'object') {
    failure(where, 'expected an object schema with type: object');
  }
  validateSchemaJson(value, where, 3);
  return value as JsonObject;
}

function emits(node: ActionNode, marker: string): boolean {
  if (node.op === 'emit') return node.marker === marker;
  return 'children' in node && node.children.some(child => emits(child, marker));
}

function rejectRemovedMotion(value: unknown, where: string) {
  if (value === null || typeof value !== 'object') return;
  const { op } = value as JsonObject;
  if (removedPanelOps.some(removed => op === removed)) {
    failure(`${where}.op`, `${op} was removed; author panel transform tracks in propertyClips and trigger them with emit + property.play`);
  }
}

function hasActionOp(tools: Tool[], op: ActionNode['op']): boolean {
  const contains = (node: ActionNode): boolean => node.op === op ||
    ('children' in node && node.children.some(contains));
  return tools.some(tool => 'plan' in tool && contains(tool.plan.root));
}

function compileInboundMessages(project: JsonObject): InboundMessage[] | undefined {
  if (!Object.hasOwn(project,'messages')) return;
  const at = `${marker}: messages.inbound`;
  const rows = list(record(project.messages,`${marker}: messages`,['inbound']).inbound,at);
  if (!rows.length || rows.length > 64) failure(at,'expected 1–64 inbound messages');
  const seen = new Set<string>();
  return rows.map((value,index) => {
    const where = `${at}[${index}]`;
    const row = record(value,where,['type','description','payloadSchema']);
    const type = text(row.type,`${where}.type`);
    if (!/^[A-Za-z0-9._-]{1,120}$/.test(type) || seen.has(type)) failure(`${where}.type`,'invalid or duplicate inbound message type');
    if (surfaceInputNamespace(type)) failure(`${where}.type`,'input.* is reserved for surface input');
    seen.add(type);
    const description = row.description === undefined ? '' : hostText(row.description,`${where}.description`,4096);
    const payloadSchema = objectSchema(row.payloadSchema,`${where}.payloadSchema`);
    if (payloadSchema.additionalProperties !== false) failure(`${where}.payloadSchema`,'inbound payload schema must close additional properties');
    return {type,description,payloadSchema};
  });
}

function compileEvents(project: JsonObject, tools: Tool[], interaction?: Interaction): PublicEvent[] {
  if (!Object.hasOwn(project, 'events')) return [];
  const group = record(project.events, `${marker}: events`, ['public']);
  const declarations = list(group.public, `${marker}: events.public`);
  if (declarations.length > 64) failure(`${marker}: events.public`, 'native host supports at most 64 public event types');
  const types = new Set<string>();
  const gripRoutes = new Set<string>();
  const grabbable = new Set(interaction?.grabs.map(row => row.instance));
  const byName = new Map(tools.map(tool => [tool.name, tool]));
  const modules = project.behaviors as {modules?: unknown} | undefined;
  const programs = new Set((Array.isArray(modules?.modules) ? modules.modules : []).flatMap((value: unknown) => {
    const binding = value as JsonObject | null;
    return binding && typeof binding.module === 'string' && /\.(?:js|ts)$/.test(binding.module) &&
      !binding.module.endsWith('.d.ts') ? [binding.program ?? binding.model] : [];
  }));
  const native = project.nativeFrame as {modules?: unknown} | undefined;
  const nativePrograms = new Set((Array.isArray(native?.modules) ? native.modules : []).map(binding => binding?.program ?? binding?.model));
  return declarations.map((value, index) => {
    const at = `${marker}: events.public[${index}]`;
    const event = record(value, at, ['type', 'description', 'payloadSchema', 'visibility', 'scope', 'publisher', 'payload']);
    const type = hostText(text(event.type, `${at}.type`), `${at}.type`, 128);
    if (localBehaviorEventTypes.some(local => local === type) || reservedBehaviorEventType(type))
      failure(`${at}.type`, 'local UI event types and framework event types cannot be public');
    if (types.has(type)) failure(`${at}.type`, `duplicate public event type ${JSON.stringify(type)}`);
    types.add(type);
    if (event.visibility !== 'public') failure(at, 'expected visibility public');
    let scope: PublicEvent['scope'] = 'current-user';
    if (event.scope !== 'current-user') {
      const pair = record(event.scope, `${at}.scope`, ['permission', 'session']);
      const key = (k: string) => {
        const v = pair[k];
        if (typeof v !== 'string' || !/^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$/.test(v) || /[\r\n]/.test(v)) {
          failure(`${at}.scope.${k}`, 'expected a literal permission or session ID');
        }
        return v;
      };
      scope = { permission: key('permission'), session: key('session') };
    }
    const description = Object.hasOwn(event, 'description') ? hostText(event.description, `${at}.description`, 4096) : '';
    const payloadSchema = objectSchema(event.payloadSchema, `${at}.payloadSchema`);
    if (payloadSchema.additionalProperties !== false) {
      failure(`${at}.payloadSchema`, 'public payload schemas must declare additionalProperties: false');
    }
    const common = { type, description, payloadSchema, visibility: 'public', scope } as const;
    const where = `${at}.publisher`;
    const raw = record(event.publisher, where, ['action', 'marker', 'grab', 'program', 'runtime']);
    if (Object.hasOwn(raw, 'runtime')) {
      const program = nativePublisher(event)!;
      if (!nativePrograms.has(program)) failure(`${where}.program`, 'expected a declared native frame model or controller');
      return { ...common, publisher: { program, runtime: 'native' } };
    }
    if (Object.hasOwn(raw, 'program')) {
      const declaration = record(raw, where, ['program']);
      const program = hostText(text(declaration.program, `${where}.program`), `${where}.program`, 128);
      if (!programs.has(program)) failure(`${where}.program`, 'expected a declared script program or behavior model');
      if (Object.hasOwn(event, 'payload')) failure(at, 'program events require the script to supply the payload');
      return { ...common, publisher: { program } };
    }
    let publisher: StaticPublisher;
    if (Object.hasOwn(raw, 'grab')) {
      record(raw, where, ['grab']);
      const grab = record(raw.grab, `${where}.grab`, ['instance', 'phase']);
      const instance = visualId(grab.instance, `${where}.grab.instance`);
      if (!grabbable.has(instance)) failure(`${where}.grab.instance`, 'expected a declared grabbable instance');
      const { phase } = grab;
      if (phase !== 'pressed' && phase !== 'released' && phase !== 'cancelled') {
        failure(`${where}.grab.phase`, 'expected pressed, released or cancelled');
      }
      const route = JSON.stringify([instance, phase]);
      if (gripRoutes.has(route)) failure(where, 'duplicate public grab publisher route');
      gripRoutes.add(route);
      publisher = { grab: { instance, phase } };
    } else {
      const action = text(raw.action, `${where}.action`);
      const markerName = text(raw.marker, `${where}.marker`);
      const tool = byName.get(action);
      if (!tool || !('plan' in tool) || !emits(tool.plan.root, markerName)) {
        failure(where, 'expected a public tool and an exact marker emitted by its plan');
      }
      publisher = { action, marker: markerName };
    }
    const payloadAt = `${at}.payload`;
    const payload = event.payload;
    if (payload === null || typeof payload !== 'object' || Array.isArray(payload)) {
      failure(payloadAt, 'expected a static JSON object');
    }
    validateSchemaJson(payload, payloadAt, 3);
    if (Buffer.byteLength(JSON.stringify(payload), 'utf8') > 2048) failure(payloadAt, 'exceeds 2048 UTF-8 bytes');
    return { ...common, publisher, payload: payload as JsonObject };
  });
}

function compilePanels(root: string, project: JsonObject):
  { panels: Panel[]; resources: CompiledPoseAssets['resources']; nodes: PanelNodes; canvasPanels: RawCanvasPanel[] } {
  const nodes: PanelNodes = new Map();
  const canvasPanels: RawCanvasPanel[] = [];
  if (!Object.hasOwn(project, 'ui')) return { panels: [], resources: [], nodes, canvasPanels };
  const where = `${marker}: ui`;
  const ui = record(project.ui, where, ['panels']);
  const ids = new Set<string>();
  const resources: CompiledPoseAssets['resources'] = [];
  const entries = list(ui.panels, `${where}.panels`);
  if (entries.length > 256) failure(`${where}.panels`, 'native player supports at most 256 panels');
  const panels = entries.map((value, index) => {
    const at = `${where}.panels[${index}]`;
    const declaration = record(value, at, ['id', 'source', 'size', 'borderless', 'inSurface', 'transform', 'transformMode', 'canvasShaders']);
    const transform = Object.hasOwn(declaration, 'transform') ? compilePanelTransform(declaration.transform, `${at}.transform`, true) : undefined;
    const transformMode = Object.hasOwn(declaration, 'transformMode') ? compilePanelTransformMode(declaration.transformMode, `${at}.transformMode`) : undefined;
    if (Object.hasOwn(declaration, 'borderless') && typeof declaration.borderless !== 'boolean')
      failure(`${at}.borderless`, 'expected a boolean');
    let inSurface: Panel['inSurface'];
    if (declaration.inSurface !== undefined) {
      if (declaration.size !== undefined || declaration.borderless !== undefined)
        failure(at, 'inSurface takes its size from rect and cannot declare popup chrome');
      const placement = record(declaration.inSurface, `${at}.inSurface`, ['surface', 'rect']);
      const surface = visualId(placement.surface, `${at}.inSurface.surface`);
      const rect = list(placement.rect, `${at}.inSurface.rect`);
      if (rect.length !== 4 || !rect.every((n,i) => typeof n === 'number' && Number.isInteger(n) &&
          (i < 2 ? n >= 0 && n <= 16384 : n > 0 && n <= 4096)))
        failure(at, 'expected inSurface.rect [x,y,width,height] in DIP (0..16384 origins, 1..4096 sizes)');
      inSurface = {surface, rect: rect as [number, number, number, number]};
    }
    let size: [number, number] | undefined;
    if (declaration.size !== undefined) {
      const pair = list(declaration.size, `${at}.size`);
      if (pair.length !== 2 || !pair.every(n => typeof n === 'number' && Number.isInteger(n) && n >= 1 && n <= 4096))
        failure(`${at}.size`, 'expected width and height in DIP (integers 1..4096)');
      size = pair as [number, number];
    }
    const id = hostText(text(declaration.id, `${at}.id`), `${at}.id`, 96);
    if (!/^[A-Za-z0-9._:-]+$/.test(id)) failure(`${at}.id`, 'expected a portable ASCII identifier');
    if (ids.has(id)) failure(`${at}.id`, `duplicate panel ID ${JSON.stringify(id)}`);
    ids.add(id);
    if (Object.hasOwn(declaration, 'canvasShaders')) canvasPanels.push({id, shaders: declaration.canvasShaders});
    const source = insideProject(root, declaration.source, `${at}.source`);
    let content: string;
    let document: unknown;
    try {
      const stat = fs.statSync(source);
      if (!stat.isFile()) throw Error('expected a regular file');
      if (stat.size > 256 * 1024) throw Error('panel source exceeds 256 KiB');
      const bytes = fs.readFileSync(source);
      if (bytes.length > 256 * 1024) throw Error('panel source exceeds 256 KiB');
      content = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(bytes);
      document = JSON.parse(content.charCodeAt(0) === 0xfeff ? content.slice(1) : content);
    } catch (error) {
      return failure(source, message(error));
    }
    const doc = record(document, source, ['id', 'title', 'root', 'theme']);
    if (doc.id !== id) failure(source, `panel document ID must match declaration ${JSON.stringify(id)}`);
    // Build only the cross-resource reference index here; native validates the
    // full tree, including node types and unique IDs.
    const byNode = new Map<string, PanelNodeTarget>();
    const styleKeys = ['backgroundColor','borderColor','focusBorderColor','borderWidth','cornerRadius','padding','shadow',
      'hoverBackgroundColor','pressedBackgroundColor','disabledBackgroundColor'];
    const usesPaint = (s: unknown) => s != null && typeof s === 'object' && styleKeys.some(key => Object.hasOwn(s,key));
    const theme = doc.theme as {styles?: object; defaults?: object} | undefined;
    let styled = [...Object.values(theme?.styles ?? {}), ...Object.values(theme?.defaults ?? {})].some(usesPaint);
    let nodeTransforms = false;
    let nodeTransformModes = false;
    let localPointer = false;
    let scrollTree = false;
    const stack: {value: unknown; scope: Map<string, PanelNodeTarget>; template: boolean}[] =
      [{value: doc.root, scope: byNode, template: false}];
    while (stack.length) {
      const {value, scope, template} = stack.pop()!;
      if (value === null || typeof value !== 'object' || Array.isArray(value)) continue;
      const node = value as JsonObject;
      if (node.type === 'form' || ['on', 'roleAction', 'required', 'clearOnSubmit'].some(key => Object.hasOwn(node, key)))
        failure(source, 'forms are not supported; use local control events in the script');
      const root = value === doc.root;
      scrollTree ||= node.type === 'scrollList' || node.selectable === true;
      if (Object.hasOwn(node, 'transform')) {
        const nodeAt = `${source}: node ${JSON.stringify(node.id ?? '(unnamed)')}.transform`;
        if (root) failure(nodeAt, 'root node cannot declare transform; use ui.panels[].transform');
        compilePanelTransform(node.transform, nodeAt, false);
        requirePanelMotionPlatform(nodeAt, false);
        nodeTransforms = true;
      }
      if (Object.hasOwn(node, 'transformMode')) {
        const nodeAt = `${source}: node ${JSON.stringify(node.id ?? '(unnamed)')}.transformMode`;
        if (root) failure(nodeAt, 'root node cannot declare transformMode; use ui.panels[].transformMode');
        compilePanelTransformMode(node.transformMode, nodeAt);
        requirePanelMotionPlatform(nodeAt, false);
        nodeTransformModes = true;
      }
      if (Object.hasOwn(node, 'pointer')) {
        const nodeAt = `${source}: node ${JSON.stringify(node.id ?? '(unnamed)')}.pointer`;
        if (node.pointer !== true) failure(nodeAt, 'expected true');
        if (process.platform !== 'win32') failure(nodeAt, 'local pointer input requires Windows');
        localPointer = true;
      }
      styled ||= usesPaint(node.style) || Object.hasOwn(node, 'multiline');
      if (['findIn', 'presentation', 'items', 'followEnd'].some(key => Object.hasOwn(node, key)))
        failure(source, 'use scrollList children, scroll settings, selectable text and local search');
      if (Object.hasOwn(node, 'selectable') && (node.type !== 'text' || typeof node.selectable !== 'boolean'))
        failure(source, 'selectable requires a boolean on text');
      let templates: JsonObject = {};
      if (Object.hasOwn(node, 'templates')) {
        if (node.type !== 'scrollList' || template) failure(source, 'templates require an authored scrollList');
        if (!node.templates || typeof node.templates !== 'object' || Array.isArray(node.templates))
          failure(source, 'expected templates object');
        templates = node.templates as JsonObject;
        if (Object.keys(templates).length > 32) failure(source, 'at most 32 child templates');
        for (const [name, value] of Object.entries(templates)) {
          panelUpdateKey(name, `${source}: template name`);
          if (!value || typeof value !== 'object' || Array.isArray(value)) failure(source, 'expected a child template node');
          stack.push({value, scope: new Map(), template: true});
        }
      }
      if (Object.hasOwn(node, 'scroll')) {
        if (node.type !== 'scrollList') failure(source, 'scroll requires scrollList');
        const s = record(node.scroll, `${source}: scroll`, ['enabled', 'axis', 'bar', 'followEnd']);
        for (const flag of ['enabled','followEnd']) if (Object.hasOwn(s, flag) && typeof s[flag] !== 'boolean')
          failure(source, `scroll.${flag} must be boolean`);
        if (Object.hasOwn(s,'axis') && !['vertical','horizontal','both'].some(v => v === s.axis))
          failure(source, 'invalid scroll axis');
        if (Object.hasOwn(s,'bar') && !['auto','always','hidden'].some(v => v === s.bar))
          failure(source, 'invalid scrollbar mode');
      }
      if (typeof node.id === 'string') {
        if (node.id.startsWith('#node-')) failure(source, 'reserved panel node ID');
        if (scope.has(node.id)) failure(source, `duplicate panel node ID ${JSON.stringify(node.id)}`);
        scope.set(node.id, { type: node.type, root, pointer: node.pointer === true,
          selectable: node.selectable === true, templates, canvasSurface: usesPaint(node.style) &&
            ['panel','row','column','scrollList'].includes(node.type as string) });
      }
      if (Array.isArray(node.children)) for (const child of node.children) stack.push({value: child, scope, template});
    }
    nodes.set(id, byNode);
    // Keep the native Definition parser as the only widget/layout schema validator.
    const resource = `panel-${createHash('sha256').update(content).digest('hex')}.json`;
    resources.push({ path: resource, content });
    return { id, resource, ...(size ? {size} : {}), ...(styled ? {styledContent:true as const} : {}),
      ...(inSurface ? {inSurface} : {}),
      ...(transform ? { transform } : {}), ...(nodeTransforms ? { nodeTransforms: true as const } : {}),
      ...(transformMode ? { transformMode } : {}), ...(nodeTransformModes ? { nodeTransformModes: true as const } : {}),
      ...(localPointer ? { localPointer: true as const } : {}),
      ...(scrollTree ? { scrollTree: true as const } : {}),
      ...(declaration.borderless === true ? {borderless: true as const} : {}) };
  });
  return { panels, resources, nodes, canvasPanels };
}

function visualId(value: unknown, where: string): string {
  if (typeof value !== 'string' || !/^[A-Za-z0-9._:-]{1,96}$/.test(value)) {
    failure(where, 'expected a portable ASCII identifier');
  }
  return value;
}

function cameraVector(value: unknown, where: string): CameraVector {
  if (!Array.isArray(value) || value.length !== 3 ||
      !value.every(v => typeof v === 'number' && Number.isFinite(Math.fround(v)))) {
    failure(where, 'expected three finite renderer coordinates');
  }
  return value.map(Math.fround) as CameraVector;
}

function compileCamera(row: JsonObject, where: string): Camera {
  const id = visualId(row.id, `${where}.id`);
  const { projection } = row;
  if (projection !== projections[0] && projection !== projections[1]) {
    failure(`${where}.projection`, 'expected orthographic or perspective');
  }
  const eye = cameraVector(row.eye, `${where}.eye`);
  const target = cameraVector(row.target, `${where}.target`);
  const up = cameraVector(row.up, `${where}.up`);
  const x = target[0] - eye[0], y = target[1] - eye[1], z = target[2] - eye[2];
  if (Math.hypot(y * up[2] - z * up[1], z * up[0] - x * up[2], x * up[1] - y * up[0]) === 0) {
    failure(where, 'camera view direction and up vector must be nonzero and nonparallel');
  }
  const camera: Camera = { id, projection, eye, target, up };
  for (const name of ['orthoHeight', 'fovYDegrees', 'near', 'far'] as const) {
    if (!Object.hasOwn(row, name)) continue;
    const value = row[name];
    if (typeof value !== 'number' || !Number.isFinite(value) || value <= 0 ||
        (name === 'fovYDegrees' && value >= fovLimit)) {
      failure(`${where}.${name}`, 'expected a finite positive value (FOV must be below 180°)');
    }
    camera[name] = value;
  }
  if ((camera.near ?? cameraDefaults.near) >= (camera.far ?? cameraDefaults.far)) failure(where, 'near must be less than far');
  if (projection === 'orthographic' ? camera.fovYDegrees !== undefined : camera.orthoHeight !== undefined) {
    failure(where, 'projection size belongs to the other projection kind');
  }
  if (Object.hasOwn(row, 'environment')) {
    const ambient = parseEnvironment(row.environment, `${where}.environment`);
    if (Object.keys(ambient).length) camera.environment = {ambient};
  }
  if (Object.hasOwn(row, 'cullMask')) {
    const mask = row.cullMask;
    if (typeof mask !== 'number' || !Number.isInteger(mask) || mask < 0 || mask > 0xffff_ffff) {
      failure(`${where}.cullMask`, 'expected an unsigned 32-bit mask');
    }
    camera.cullMask = mask;
  }
  if (Object.hasOwn(row, 'exposure')) {
    const exposure = row.exposure;
    if (typeof exposure !== 'number' || !(Math.fround(exposure) > 0 && exposure <= 65504)) {
      failure(`${where}.exposure`, 'expected a linear exposure multiplier in (0,65504]');
    }
    camera.exposure = Math.fround(exposure);
  }
  if (Object.hasOwn(row, 'postProcess')) camera.postProcess = visualId(row.postProcess, `${where}.postProcess`);
  return camera;
}

function compileViews(project: JsonObject, viewports: ReadonlySet<string>): Pick<Visual, 'cameras' | 'viewports'> {
  if (Object.hasOwn(project, 'camera')) {
    const where = `${marker}: camera`;
    const legacy = record(project.camera, where, ['projection', 'eye', 'target', 'up', 'verticalSize', 'orthoHeight', 'fovYDegrees', 'near', 'far', 'environment', 'cullMask', 'exposure']);
    if (Object.hasOwn(project, 'cameras') || Object.hasOwn(project, 'viewports')) {
      failure(where, 'cannot combine legacy camera with cameras or viewports');
    }
    const projection = Object.hasOwn(legacy, 'projection') ? legacy.projection : projections[0];
    if (projection === 'orthographic' && Object.keys(legacy).every(key => key === 'projection')) return {};
    if (viewports.size !== 1) failure(where, 'multiple surfaces require named cameras and a camera for each viewport');
    if (Object.hasOwn(legacy, 'verticalSize') && Object.hasOwn(legacy, 'orthoHeight')) {
      failure(where, 'cannot declare both verticalSize and orthoHeight');
    }
    const defaultCamera = { id: 'default', eye: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0] };
    const camera = compileCamera({ ...defaultCamera, ...legacy, projection,
      ...(Object.hasOwn(legacy, 'verticalSize') ? { orthoHeight: legacy.verticalSize } : {}) }, where);
    return { cameras: [camera], viewports: [{ id: [...viewports][0]!, camera: camera.id }] };
  }
  if (!Object.hasOwn(project, 'cameras') && !Object.hasOwn(project, 'viewports')) return {};
  const cameraAt = `${marker}: cameras`;
  const source = list(project.cameras, cameraAt);
  if (!source.length || source.length > 64) failure(cameraAt, 'expected 1 to 64 cameras');
  const ids = new Set<string>();
  const cameras = source.map((value, index) => {
    const where = `${cameraAt}[${index}]`;
    const camera = compileCamera(record(value, where, ['id', 'projection', 'eye', 'target', 'up', 'orthoHeight', 'fovYDegrees', 'near', 'far', 'environment', 'cullMask', 'exposure', 'postProcess']), where);
    if (ids.has(camera.id)) failure(`${where}.id`, `duplicate camera ${JSON.stringify(camera.id)}`);
    ids.add(camera.id);
    return camera;
  });
  const where = `${marker}: viewports`;
  const views = list(project.viewports, where);
  if (views.length !== viewports.size) failure(where, 'expected one active camera for each surface viewport');
  const seen = new Set<string>();
  return { cameras, viewports: views.map((row, index) => {
    const at = `${where}[${index}]`;
    const view = record(row, at, ['id', 'camera']);
    const id = visualId(view.id, `${at}.id`);
    if (!viewports.has(id)) failure(`${at}.id`, `viewport must match a player surface viewport: ${JSON.stringify(id)}`);
    if (seen.has(id)) failure(`${at}.id`, `duplicate active viewport ${JSON.stringify(id)}`);
    seen.add(id);
    const camera = visualId(view.camera, `${at}.camera`);
    if (!ids.has(camera)) failure(`${at}.camera`, `unknown camera ${JSON.stringify(camera)}`);
    return { id, camera };
  }) };
}

function panelUpdateKey(value: unknown, where: string): string {
  const key = hostText(text(value, where), where, 128);
  if (/[\u0000-\u001f]/.test(key)) failure(where, 'expected a panel key without control characters');
  return key;
}

function numberTuple<N extends 2 | 3>(value: unknown, length: N, where: string):
  N extends 2 ? [number, number] : [number, number, number] {
  const values = list(value, where);
  if (values.length !== length || !values.every(item => typeof item === 'number' && Number.isFinite(item))) {
    failure(where, `expected ${length} finite coordinates`);
  }
  return values as N extends 2 ? [number, number] : [number, number, number];
}

function embeddedPanelLayer(primary: JsonObject | undefined, panel: Panel): 'regular' | 'overlay' | undefined {
  if (!panel.inSurface || !primary || primary.id !== panel.inSurface.surface) return undefined;
  if (primary.layer === 'regular' && primary.transparent !== true) return 'regular';
  if (primary.layer === 'overlay' && primary.transparent !== false) return 'overlay';
}

function requirePanelMotionPlatform(where: string, regularRootPosition: boolean) {
  if (process.platform !== 'win32' && !(process.platform === 'linux' && regularRootPosition)) {
    failure(where, 'panel transforms require Windows except live root position in relative DIP on a regular primary inSurface panel on Linux');
  }
}

function compilePanelTransformMode(value: unknown, where: string): PanelTransformMode {
  if (value !== panelTransformModes[0] && value !== panelTransformModes[1]) failure(where, 'expected live or snapshot');
  return value;
}

function panelPosition(value: unknown, where: string, space?: 'travel'): [number, number] {
  const pair = numberTuple(value, 2, where);
  if (space === 'travel' ? pair.some(n => n < 0 || n > 1) : pair.some(n => Math.abs(n) > panelTransformLimits.positionDip)) {
    failure(where, space === 'travel' ? 'travel position components must be in [0,1]' : 'position must be within ±16384 DIP');
  }
  return pair;
}

function panelScale(value: unknown, where: string): [number, number] {
  const pair = numberTuple(value, 2, where);
  if (pair.some(n => n <= 0 || n > panelTransformLimits.scale)) failure(where, 'scale components must be in (0,8]');
  return pair;
}

function panelRotation(value: unknown, where: string): number {
  if (typeof value !== 'number' || !(Math.abs(value) <= panelTransformLimits.rotationDegrees)) failure(where, 'rotation must be within ±360000 degrees');
  return value;
}

function compilePanelTransform(value: unknown, where: string, allowTravel: boolean): PanelTransform {
  const row = record(value, where, allowTravel ? ['position', 'scale', 'rotation', 'space'] : ['position', 'scale', 'rotation']);
  const transform: PanelTransform = {};
  if (Object.hasOwn(row, 'space')) {
    if (row.space !== 'travel' || !Object.hasOwn(row, 'position')) failure(`${where}.space`, 'expected travel with position');
    transform.space = 'travel';
  }
  if (Object.hasOwn(row, 'position')) transform.position = panelPosition(row.position, `${where}.position`, transform.space);
  if (Object.hasOwn(row, 'scale')) transform.scale = panelScale(row.scale, `${where}.scale`);
  if (Object.hasOwn(row, 'rotation')) transform.rotation = panelRotation(row.rotation, `${where}.rotation`);
  return transform;
}

function compilePoseControl(binding: JsonObject, op: PoseControl['op'], where: string, tool: Tool,
  deformation: Deformation[], getPose: (resource: string) => PoseDocument): PoseControl {
  const key = op === 'animation.parameter' ? 'parameter' : op === 'animation.ik' ? 'ik' : 'morph';
  const clear = op !== 'animation.parameter' && Object.hasOwn(binding, 'clear');
  const fields = clear ? ['clear'] : op === 'animation.parameter' ? ['valueFrom'] :
    op === 'animation.ik' ? ['targetFrom', 'poleFrom'] : ['weightFrom'];
  record(binding, where, ['action', 'marker', 'op', 'instance', key, ...fields]);
  if (clear && binding.clear !== true) failure(`${where}.clear`, 'expected true or omit clear');
  const instance = visualId(binding.instance, `${where}.instance`);
  const controlName = (value: unknown, at: string) => {
    const name = hostText(text(value, at), at, 128);
    if (name.includes('\0')) failure(at, 'pose control name must not contain NUL');
    return name;
  };
  const target = controlName(binding[key], `${where}.${key}`);
  const rows = deformation.filter(row => row.instance === instance);
  if (!rows.length) failure(`${where}.instance`, `unknown deformable instance ${JSON.stringify(instance)}`);

  let parameterType: 'number' | 'boolean' | undefined;
  for (const row of rows) {
    const pose = getPose(row.resource);
    if (op === 'animation.parameter') {
      const parameters = pose.graph?.parameters ?? {};
      const type = Object.hasOwn(parameters, target) ? typeof parameters[target] : undefined;
      if ((type !== 'number' && type !== 'boolean') || (parameterType && parameterType !== type)) {
        failure(`${where}.${key}`, 'expected a graph parameter of the same type on every bound mesh');
      }
      parameterType = type;
    } else {
      const found = op === 'animation.ik'
        ? Array.isArray(pose.ik) && pose.ik.some(chain => chain?.id === target)
        : pose.mesh.vertices.some(vertex => vertex.morphs && Object.hasOwn(vertex.morphs, target));
      if (!found) failure(`${where}.${key}`, `unknown ${key} ${JSON.stringify(target)} on a bound mesh`);
    }
  }

  const argument = (field: string, type: 'number' | 'boolean' | 'numeric array') => {
    const at = `${where}.${field}`;
    const name = controlName(binding[field], at);
    const { properties, required } = tool.inputSchema;
    const property = properties !== null && typeof properties === 'object' && !Array.isArray(properties) &&
      Object.hasOwn(properties, name) ? (properties as JsonObject)[name] as JsonObject | undefined : undefined;
    const matches = type === 'numeric array' ? property?.type === 'array' && (property.items as JsonObject)?.type === 'number' &&
      property.minItems === 3 && property.maxItems === 3 : property?.type === type;
    if (!matches) failure(at, `expected a declared ${type === 'numeric array' ? 'three-number array' : type} input property of ${JSON.stringify(tool.name)}`);
    if (!Array.isArray(required) || !required.includes(name)) failure(at, `input property ${JSON.stringify(name)} must be required`);
    return name;
  };
  if (op === 'animation.parameter') return { op, instance, parameter: target, valueFrom: argument('valueFrom', parameterType!) };
  if (op === 'animation.ik') return clear ? { op, instance, ik: target, clear: true }
    : { op, instance, ik: target, targetFrom: argument('targetFrom', 'numeric array'), poleFrom: argument('poleFrom', 'numeric array') };
  return clear ? { op, instance, morph: target, clear: true }
    : { op, instance, morph: target, weightFrom: argument('weightFrom', 'number') };
}

function compileVisual(root: string, project: JsonObject, tools: Tool[], deformation: Deformation[],
  poseResources: CompiledPoseAssets['resources'], panelNodes: PanelNodes): Visual<DraftBinding> {
  let display: Display | undefined;
  const surfaceIds = new Set<string>();
  const viewportIds = new Set<string>();
  if (Object.hasOwn(project, 'display')) {
    const at = `${marker}: display`;
    const group = record(project.display, at, ['surfaces']);
    const surfaces = list(group.surfaces, `${at}.surfaces`);
    if (!surfaces.length || surfaces.length > 16) failure(`${at}.surfaces`, 'expected 1 to 16 surfaces');
    const compileSurface = (row: unknown, index: number) => {
      const where = `${at}.surfaces[${index}]`;
      const surface = record(row, where, [
        'id', 'viewport', 'layer', 'extent', 'borderless', 'transparent', 'windowMovable', 'resizable',
      ]);
      const id = visualId(surface.id, `${where}.id`);
      const viewport = visualId(surface.viewport, `${where}.viewport`);
      if (surfaceIds.has(id)) failure(`${where}.id`, `duplicate surface ID ${JSON.stringify(id)}`);
      if (viewportIds.has(viewport)) failure(`${where}.viewport`, `duplicate surface viewport ${JSON.stringify(viewport)}`);
      surfaceIds.add(id);
      viewportIds.add(viewport);
      if (surface.layer !== 'regular' && surface.layer !== 'overlay' && surface.layer !== 'wallpaper') {
        failure(`${where}.layer`, 'expected regular, overlay or wallpaper');
      }
      const extent = record(surface.extent, `${where}.extent`, ['mode', 'width', 'height', 'unit']);
      if (extent.mode === 'monitor') {
        record(extent, `${where}.extent`, ['mode']);
        if (surface.borderless === false || surface.windowMovable === true || surface.resizable === true) {
          failure(where, 'monitor extent requires a borderless, nonmovable, nonresizable surface');
        }
      } else {
        if (extent.mode !== 'fixed' || extent.unit !== 'dip') failure(`${where}.extent`, 'expected fixed DIP or monitor extent');
        if (surface.layer === 'wallpaper') failure(`${where}.extent`, 'wallpaper requires monitor extent');
        for (const axis of ['width', 'height']) {
          const size = extent[axis];
          if (typeof size !== 'number' || !Number.isInteger(size) || size < surfaceFixedDip.minimum || size > surfaceFixedDip.maximum) {
            failure(`${where}.extent.${axis}`, 'expected an integer from 16 to 2048 DIP');
          }
        }
      }
      for (const key of ['borderless', 'transparent', 'windowMovable', 'resizable']) {
        if (Object.hasOwn(surface, key) && typeof surface[key] !== 'boolean') {
          failure(`${where}.${key}`, 'expected a boolean');
        }
      }
      return surface;
    };
    const [primary, ...secondary] = surfaces.map(compileSurface);
    display = { surfaces: [primary!, ...secondary] };
  } else {
    surfaceIds.add('main');
    viewportIds.add('desktop');
  }
  const views = compileViews(project, viewportIds);
  const visual = { ...(display ? { display } : {}), ...views };
  if (!Object.hasOwn(project, 'presentation')) return visual;
  const at = `${marker}: presentation`;
  const group = record(project.presentation, at, ['bindings']);
  const named = new Map(tools.map(tool => [tool.name, tool]));
  const source = list(group.bindings, `${at}.bindings`);
  if (source.length > 256) failure(`${at}.bindings`, 'native player supports at most 256 presentation bindings');
  // Resolve names from the exact published pose assets, never authored sidecar paths.
  const posesByResource = new Map<string, PoseDocument>();
  const getPose = (resource: string) => {
    let pose = posesByResource.get(resource);
    if (!pose) {
      pose = JSON.parse(poseResources.find(row => row.path === resource)!.content) as PoseDocument;
      posesByResource.set(resource, pose);
    }
    return pose;
  };
  const seen = new Set<string>();
  const clipsByInstance = new Map<string, Set<string>>();
  for (const row of deformation) {
    const clips = clipsByInstance.get(row.instance);
    if (clips) {
      const names = new Set(row.clips);
      for (const clip of clips) if (!names.has(clip)) clips.delete(clip);
    } else {
      clipsByInstance.set(row.instance, new Set(row.clips));
    }
  }
  const bindings = source.map((value, index): DraftBinding => {
    const where = `${at}.bindings[${index}]`;
    rejectRemovedMotion(value, where);
    const binding = record(value, where, ['action', 'marker', 'op', 'surface', 'panel', 'instance', 'clip', 'loop', 'viewport', 'camera',
      'mutation', 'target', 'textArg', 'keyArg', 'stateArg', 'template', 'node',
      'parameter', 'valueFrom', 'ik', 'targetFrom', 'poleFrom', 'morph', 'weightFrom', 'clear', 'seconds', 'rate', 'material', 'rgb']);
    const action = text(binding.action, `${where}.action`);
    const markerName = text(binding.marker, `${where}.marker`);
    const tool = named.get(action);
    const key = JSON.stringify([action, markerName]);
    if (seen.has(key)) failure(where, 'duplicate surface marker binding');
    if (!tool || !('plan' in tool) || !emits(tool.plan.root, markerName)) {
      failure(where, 'expected a public tool and an exact marker emitted by its plan');
    }
    seen.add(key);
    const { op } = binding;
    if (op === 'material.tint') {
      record(binding, where, ['action', 'marker', 'op', 'instance', 'material', 'rgb', 'clear']);
      const instance = visualId(binding.instance, `${where}.instance`);
      const material = relative(root, insideProject(root, binding.material, `${where}.material`)).split(sep).join('/');
      const common = { action, marker: markerName, op, instance, material } as const;
      if (Object.hasOwn(binding, 'clear')) {
        if (binding.clear !== true || Object.hasOwn(binding, 'rgb')) failure(where, 'expected either rgb or clear: true, not both');
        return { ...common, clear: true };
      }
      const rgb = numberTuple(binding.rgb, 3, `${where}.rgb`);
      if (rgb.some(value => value < 0 || value > 1)) failure(`${where}.rgb`, 'expected linear RGB components in [0, 1]');
      return { ...common, rgb };
    }
    if (op === 'model.mount' || op === 'model.unmount') {
      record(binding, where, ['action', 'marker', 'op', 'instance']);
      return { action, marker: markerName, op, instance: visualId(binding.instance, `${where}.instance`) };
    }
    if (op === 'surface.show' || op === 'surface.hide') {
      record(binding, where, ['action', 'marker', 'op', 'surface']);
      const surface = text(binding.surface, `${where}.surface`);
      if (!surfaceIds.has(surface)) failure(`${where}.surface`, `unknown surface ${JSON.stringify(surface)}`);
      return { action, marker: markerName, op, surface };
    }
    if (op === 'panel.show' || op === 'panel.hide') {
      record(binding, where, ['action', 'marker', 'op', 'panel']);
      const panel = text(binding.panel, `${where}.panel`);
      if (!panelNodes.has(panel)) failure(`${where}.panel`, `unknown panel ${JSON.stringify(panel)}`);
      return { action, marker: markerName, op, panel };
    }
    if (op === 'panel.update') {
      const { mutation } = binding;
      if (mutation !== 'setText' && mutation !== 'appendText' &&
          mutation !== 'setPresence' && mutation !== 'putChild' && mutation !== 'removeChild')
        failure(`${where}.mutation`, 'expected setText, appendText, putChild, removeChild or setPresence');
      const scoped = Object.hasOwn(binding, 'node');
      const fields = mutation === 'setPresence' ? ['stateArg'] :
        mutation === 'setText' || mutation === 'appendText' ? ['textArg', ...(scoped ? ['node', 'keyArg'] : [])] :
        mutation === 'putChild' ? ['keyArg', 'template'] : ['keyArg'];
      record(binding, where, ['action', 'marker', 'op', 'panel', 'target', 'mutation', ...fields]);
      const panel = text(binding.panel, `${where}.panel`);
      const nodes = panelNodes.get(panel) ?? failure(`${where}.panel`, `unknown panel ${JSON.stringify(panel)}`);
      const target = panelUpdateKey(binding.target, `${where}.target`);
      const node = nodes.get(target) ?? failure(`${where}.target`, `unknown node ${JSON.stringify(target)} in panel ${JSON.stringify(panel)}`);
      const child = mutation === 'putChild' || mutation === 'removeChild' || scoped;
      const textMutation = mutation === 'setText' || mutation === 'appendText';
      if (scoped && !textMutation) failure(where, 'node requires setText or appendText');
      const kind = mutation === 'setPresence' ? 'button' : textMutation && !child ? 'text' : 'scrollList';
      if (node.type !== kind) failure(`${where}.target`, `${mutation} requires a ${kind} node`);
      if (mutation === 'appendText' && !scoped && !node.selectable) failure(`${where}.target`, 'appendText requires selectable text');
      const local = scoped ? panelUpdateKey(binding.node, `${where}.node`) : undefined;
      if (local !== undefined) {
        const pending = [...Object.values(node.templates)];
        let valid = false;
        while (pending.length) {
          const value = pending.pop();
          if (!value || typeof value !== 'object' || Array.isArray(value)) continue;
          const shape = value as JsonObject;
          if (shape.id === local && shape.type === 'text' && (mutation === 'setText' || shape.selectable === true)) valid = true;
          if (Array.isArray(shape.children)) pending.push(...shape.children);
        }
        if (!valid) failure(`${where}.node`, 'unknown or incompatible text node in scrollList templates');
      }
      const argument = (field: string, mustBeRequired: boolean) => {
        const at = `${where}.${field}`;
        const name = panelUpdateKey(binding[field], at);
        const { properties, required } = tool.inputSchema;
        const property = properties !== null && typeof properties === 'object' && !Array.isArray(properties) &&
          Object.hasOwn(properties, name) ? (properties as JsonObject)[name] : undefined;
        if (property === null || typeof property !== 'object' || Array.isArray(property) || (property as JsonObject).type !== 'string') {
          failure(at, `expected a declared string input property of ${JSON.stringify(action)}`);
        }
        if (mustBeRequired && (!Array.isArray(required) || !required.includes(name))) {
          failure(at, `input property ${JSON.stringify(name)} must be required`);
        }
        return name;
      };
      const common = { action, marker: markerName, op, panel, target } as const;
      if (mutation === 'setText' || mutation === 'appendText') return { ...common, mutation,
        textArg: argument('textArg', true), ...(local === undefined ? {} : {node: local, keyArg: argument('keyArg', true)}) };
      if (mutation === 'setPresence') return { ...common, mutation, stateArg: argument('stateArg', true) };
      const keyArg = argument('keyArg', true);
      if (mutation === 'putChild') {
        const template = panelUpdateKey(binding.template, `${where}.template`);
        if (!Object.hasOwn(node.templates, template)) failure(`${where}.template`, 'unknown child template');
        return { ...common, mutation, keyArg, template };
      }
      return { ...common, mutation, keyArg };
    }
    if (isPoseControl(op)) {
      return { action, marker: markerName, ...compilePoseControl(binding, op, where, tool, deformation, getPose) };
    }
    if (isClipTransport(op)) {
      record(binding, where, ['action', 'marker', 'op', 'instance', 'clip',
        ...(op === 'animation.seek' ? ['seconds'] : op === 'animation.rate' ? ['rate'] : [])]);
      const instance = visualId(binding.instance, `${where}.instance`);
      const clip = text(binding.clip, `${where}.clip`);
      const clips = clipsByInstance.get(instance);
      if (!clips) failure(`${where}.instance`, `unknown deformable instance ${JSON.stringify(instance)}`);
      if (!clips.has(clip)) failure(`${where}.clip`, `clip ${JSON.stringify(clip)} is not available on every bound mesh of ${JSON.stringify(instance)}`);
      let duration: number | undefined;
      for (const row of deformation) {
        if (row.instance !== instance) continue;
        const staged = getPose(row.resource).clips;
        const next = Object.hasOwn(staged, clip) ? staged[clip]?.duration : undefined;
        if (typeof next !== 'number' || !Number.isFinite(next) || next < 0) {
          failure(`${where}.clip`, `missing clip or invalid clip duration on ${row.mesh}`);
        }
        if (duration !== undefined && duration !== next) failure(`${where}.clip`, 'clip duration must match on every bound mesh');
        duration = next;
      }
      const common = { action, marker: markerName, instance, clip };
      if (op === 'animation.seek') {
        const { seconds } = binding;
        if (typeof seconds !== 'number' || !(seconds >= 0 && seconds <= duration!)) {
          failure(`${where}.seconds`, `expected finite seconds in [0, ${duration}]`);
        }
        return { ...common, op, seconds };
      }
      if (op === 'animation.rate') {
        const { rate } = binding;
        if (typeof rate !== 'number' || !(rate >= 0.125 && rate <= 8)) {
          failure(`${where}.rate`, 'expected a finite rate in [0.125, 8]');
        }
        return { ...common, op, rate };
      }
      return { ...common, op };
    }
    if (op === 'animation.play') {
      record(binding, where, ['action', 'marker', 'op', 'instance', 'clip', 'loop']);
      const instance = text(binding.instance, `${where}.instance`);
      const clips = clipsByInstance.get(instance);
      if (!clips) failure(`${where}.instance`, `unknown deformable instance ${JSON.stringify(instance)}`);
      const clip = text(binding.clip, `${where}.clip`);
      if (!clips.has(clip)) failure(`${where}.clip`, `clip ${JSON.stringify(clip)} is not available on every bound mesh of ${JSON.stringify(instance)}`);
      const { loop } = binding;
      if (Object.hasOwn(binding, 'loop') && typeof loop !== 'boolean') failure(`${where}.loop`, 'expected a boolean');
      return { action, marker: markerName, op, instance, clip, ...(typeof loop === 'boolean' ? { loop } : {}) };
    }
    if (op === 'property.play') {
      record(binding, where, ['action', 'marker', 'op', 'clip', 'loop']);
      const clip = visualId(binding.clip, `${where}.clip`);
      const { loop } = binding;
      if (Object.hasOwn(binding, 'loop') && typeof loop !== 'boolean') failure(`${where}.loop`, 'expected a boolean');
      return { action, marker: markerName, op, clip, ...(typeof loop === 'boolean' ? { loop } : {}) };
    }
    if (op === 'camera.activate') {
      record(binding, where, ['action', 'marker', 'op', 'viewport', 'camera']);
      const viewport = visualId(binding.viewport, `${where}.viewport`);
      if (!views.viewports?.some(view => view.id === viewport)) failure(`${where}.viewport`, `unknown active viewport ${JSON.stringify(viewport)}`);
      const camera = visualId(binding.camera, `${where}.camera`);
      if (!views.cameras?.some(item => item.id === camera)) failure(`${where}.camera`, `unknown camera ${JSON.stringify(camera)}`);
      return { action, marker: markerName, op, viewport, camera };
    }
    return failure(`${where}.op`, 'expected a supported surface, panel, animation, property, material or camera presentation operation');
  });
  return { ...visual, presentation: { bindings } };
}

function lowerMaterialTints(visual: Visual<DraftBinding>, scene: SceneInspection, models: ReadonlyMap<string, BehaviorModel> | undefined,
  materialSlots: ReadonlyMap<string, number> | undefined, propertyClips: PropertyClip[] | undefined,
  mutable: ReadonlySet<string>): Visual {
  const { presentation, ...rest } = visual;
  if (!presentation) return rest;
  const resolved = (row: DraftBinding): row is Exclude<DraftBinding, AuthoredTint> => row.op !== 'material.tint';
  if (presentation.bindings.every(resolved)) return { ...rest, presentation: { bindings: presentation.bindings } };
  const sourceModels = new Map(scene.instances.map(row => [row.id, row.model]));
  const meshesByModel = new Map(scene.models.map(row => [row.path, row.meshes]));
  const meshes = new Map(scene.meshes.map(row => [row.path, row]));
  const usedByModel = new Map<string, Set<string>>();
  const opacitySlots = new Set(propertyClips?.flatMap(clip => clip.tracks.flatMap(({ target }) =>
    target.kind === 'material.opacity' ? [target.slot] : [])));
  return { ...rest, presentation: { bindings: presentation.bindings.map((row, i): PresentationBinding => {
    if (row.op !== 'material.tint') return row;
    const where = `${marker}: presentation.bindings[${i}]`;
    const occurrence = models?.get(row.instance);
    if (!occurrence?.triangleCount) failure(`${where}.instance`, 'expected a declared model occurrence with geometry');
    if (mutable.has(row.instance)) failure(where, 'material.tint conflicts with model lifecycle');
    if (scene.instances.some(v=>v.id===row.instance && v.bakedGI))
      failure(where,'material.tint is not supported on baked GI participants');
    const slot = materialSlots?.get(row.material);
    if (!slot) failure(`${where}.material`, 'unknown rendered material');
    const sourceMaterial = scene.materials?.find(material => material.path === row.material);
    if (sourceMaterial?.shadowOnly || sourceMaterial?.shader?.shadowToOpacity) failure(where, 'shadow compositor materials do not support material.tint');
    if (opacitySlots.has(slot)) failure(where, 'material.tint conflicts with material.opacity on the same slot');
    const model = sourceModels.get(row.instance)!;
    let materials = usedByModel.get(model);
    if (!materials) {
      materials = new Set<string>();
      for (const mesh of meshesByModel.get(model)!) {
        for (const triangle of meshes.get(mesh)!.triangles) if (triangle.material !== undefined) materials.add(triangle.material);
      }
      usedByModel.set(model, materials);
    }
    if (!materials.has(row.material)) failure(`${where}.material`, 'no rendered triangle uses this material in the selected instance');
    const { action, marker: markerName, op, instance } = row;
    const { triangleOffset, triangleCount } = occurrence;
    return { action, marker: markerName, op, instance, slot, triangleOffset, triangleCount,
      ...('clear' in row ? { clear: true as const } : { rgb: row.rgb }) };
  }) } };
}

// A hierarchy can produce shear (nonuniform parent scale followed by local rotation).
// Only consumers which require R*S should use this decomposition.
function rotationBasis(transform: SceneInspection['instances'][number]['transform'], where: string): number[] {
  const columns = [0, 1, 2].map(c => {
    const xyz = [transform[c]!, transform[c + 4]!, transform[c + 8]!];
    const length = Math.hypot(...xyz);
    return xyz.map(v => v / length);
  });
  if (!columns.flat().every(Number.isFinite)) failure(where, 'singular world transform');
  const dot = (a: number[], b: number[]) => a.reduce((sum, v, i) => sum + v * b[i]!, 0);
  if (Math.abs(dot(columns[0]!, columns[1]!)) > 1e-6 || Math.abs(dot(columns[0]!, columns[2]!)) > 1e-6 ||
      Math.abs(dot(columns[1]!, columns[2]!)) > 1e-6) failure(where, 'sheared world transform is not supported');
  return [0, 1, 2].flatMap(r => columns.map(col => col[r]!));
}

function validateHierarchyNormals(scene: SceneInspection, deformation: Deformation[]) {
  const meshesWithNormals = new Set(scene.meshes.filter(mesh => mesh.vertices.some(vertex => vertex.normal)).map(mesh => mesh.path));
  if (!meshesWithNormals.size) return;
  const models = new Map(scene.models.map(model => [model.path, model.meshes]));
  const dynamic = new Set(deformation.map(({ instance, mesh }) => JSON.stringify([instance, mesh])));
  for (const instance of scene.instances) {
    if (instance.parent === undefined) continue;
    const mesh = models.get(instance.model)!.find(mesh =>
      meshesWithNormals.has(mesh) && !dynamic.has(JSON.stringify([instance.id, mesh])));
    if (mesh) rotationBasis(instance.transform, `${scene.scene}: authored normals for ${instance.id}/${mesh}`);
  }
}

function uniformValue(type: ShaderUniformType, raw: unknown, where: string): ShaderUniformComponent | ShaderUniformComponent[] {
  const values = shaderUniformValue(type, raw, where);
  return shaderUniformWidths[type] === 1 ? values[0]! : values;
}

function uniformShape(type:ShaderUniformType) {
  const scalar=discreteUniform(type), columns=shaderUniformColumns(type);
  return {components:shaderUniformWidths[type], ...(scalar===undefined?{}:{scalar}), ...(columns===1?{}:{columns})};
}

function shaderUniformSelectors(root: string, scene: SceneInspection, materialSlots: ReadonlyMap<string, number> | undefined) {
  type Declarations = NonNullable<NonNullable<SceneInspection['materials']>[number]['shader']>['uniforms'];
  const byPath = new Map(scene.materials?.map(m => [m.path, m]));
  const occurrences = new Map(scene.instances.map(i => [i.id, i.model]));
  const meshes = new Map(scene.meshes.map(m => [m.path, m]));
  const models = new Map(scene.models.map(m => [m.path, m.meshes]));
  const used = new Map<string, Set<string>>();
  function select(row: JsonObject, where: string) {
    const id = relative(root, insideProject(root, row.material, `${where}.material`)).split(sep).join('/');
    const slot = materialSlots?.get(id);
    if (!slot) failure(where, 'unknown rendered material');
    const declarations = byPath.get(id)?.shader?.uniforms;
    if (!declarations) failure(where, 'material has no shader uniform declarations');
    const instance = Object.hasOwn(row, 'instance') ? visualId(row.instance, `${where}.instance`) : undefined;
    if (instance !== undefined) {
      const model = occurrences.get(instance);
      if (!model) failure(`${where}.instance`, 'unknown model occurrence');
      let materials = used.get(model);
      if (!materials) {
        materials = new Set();
        for (const path of models.get(model)!) for (const t of meshes.get(path)!.triangles) {
          if (t.material !== undefined) materials.add(t.material);
        }
        used.set(model, materials);
      }
      if (!materials.has(id)) failure(`${where}.material`, 'material is not rendered in the selected occurrence');
    }
    return { id, slot, instance, declarations };
  }
  function type(declarations: Declarations, name: string, scope: 'material' | 'instance', where: string): ShaderUniformType {
    return reflectedUniformType(declarations,name,[scope],where);
  }
  return { select, type };
}

function compileUniformOverrides(root: string, project: JsonObject, scene: SceneInspection,
  materialSlots: ReadonlyMap<string, number> | undefined): MaterialUniformOverride[] | undefined {
  if (!Object.hasOwn(project, 'materialUniformOverrides')) return;
  const selectors = shaderUniformSelectors(root, scene, materialSlots);
  const at = `${marker}: materialUniformOverrides`;
  const rows = list(project.materialUniformOverrides, at);
  if (!rows.length || rows.length > 4096) failure(at, 'expected 1 to 4096 occurrence uniform overrides');
  const seen = new Set<string>();
  return rows.map((value, i) => {
    const where = `${at}[${i}]`;
    const row = record(value, where, ['instance', 'material', 'uniforms']);
    const {slot,instance,declarations} = selectors.select(row, where);
    if (instance === undefined) failure(`${where}.instance`, 'expected a model occurrence ID');
    const key = JSON.stringify([instance,slot]);
    if (seen.has(key)) failure(where, 'duplicate uniform override occurrence and material');
    seen.add(key);
    const overrides = Object.entries(record(row.uniforms, `${where}.uniforms`, declarations.map(u => u.name)));
    if (!overrides.length) failure(`${where}.uniforms`, 'expected at least one uniform override');
    return {instance,slot,uniforms:Object.fromEntries(overrides.map(([name, raw]) => {
      const at = `${where}.uniforms.${name}`;
      return [name, uniformValue(selectors.type(declarations,name,'instance',at),raw,at)];
    }))};
  });
}

function compileHostUniform(row: JsonObject, host: ShaderHost, inventory: ShaderPropertyInventory, where: string): HostUniformProperty {
  record(row,where,host === 'panel' ? [host,'node','property'] : [host,'property']);
  if (host === 'shaderGlobal') {
    const name=visualId(row.shaderGlobal,`${where}.shaderGlobal`);
    const declaration=inventory.globals.get(name);
    if(row.property!=='value'||!declaration)failure(where,'expected a declared shader global and property value');
    return {kind:'shader.uniform',host,id:'project',name,...uniformShape(declaration.type)};
  }
  if(typeof row.property!=='string'||!row.property.startsWith('uniforms.'))
    failure(`${where}.property`,'expected uniforms.<declared name>');
  const id=visualId(row[host],`${where}.${host}`);
  const node=host==='panel' ? panelUpdateKey(row.node,`${where}.node`) : undefined;
  const shader=node===undefined ? inventory.hosts.get(host)?.get(id) : inventory.panels.get(id)?.get(node);
  if(!shader)failure(where,'unknown shader property host');
  const name=row.property.slice('uniforms.'.length);
  const type=reflectedUniformType(shader.uniforms,name,host==='canvasItem'||host==='panel' ? ['material','instance'] : ['material'],`${where}.property`);
  return {kind:'shader.uniform',host,id,...(node===undefined?{}:{node}),name,...uniformShape(type)};
}

function propertyDestination(target: ScriptPropertyTarget) {
  if(target.kind==='shader.uniform')return [target.kind,target.host,target.id,target.node,target.name];
  if(target.kind==='material.uniform')return [target.kind,target.slot,target.instance,target.name];
  if(target.kind==='material.opacity')return [target.kind,target.slot];
  return [target.kind,target.id,'node' in target?target.node:undefined];
}

function propertyTargetCompiler(root: string, scene: SceneInspection, models: Map<string, BehaviorModel> | undefined,
  materialSlots: ReadonlyMap<string, number> | undefined, panelNodes: PanelNodes,
  blockedModels: ReadonlySet<string>, parents: ReadonlySet<string>, regularPanels: ReadonlySet<string>,
  shaderInventory:ShaderPropertyInventory, canvas:CanvasMotionIds): CompilePropertyTarget {
  const instances = new Map(scene.instances.map(instance => [instance.id, instance]));
  const materials = new Map(scene.materials?.map(material => [material.path, material]));
  const lights = new Map(scene.lights?.map(light=>[light.id,light.type]));
  const linearIndices = [0, 1, 2, 4, 5, 6, 8, 9, 10] as const;
  const uniforms = shaderUniformSelectors(root, scene, materialSlots);
  const compileTarget = (value: unknown, where: string): PropertyTarget => {
    if (value !== null && typeof value === 'object' && Object.hasOwn(value, 'kind')) {
      failure(where, 'legacy kind/id/rect targets were removed; use {panel|model|material, property} and declare panel rest placement in ui.panels');
    }
    const row = record(value, where, ['model', 'material', 'property', 'node', 'space', 'instance',
      'light','canvasLight','canvasOccluder', ...shaderHostKeys]);
    const { property } = row;
    if(Object.hasOwn(row,'light')){
      record(row,where,['light','property']);
      const id=text(row.light,`${where}.light`);
      const kind=lights.get(id);
      if(!kind)failure(where,'unknown named 3D light');
      if(property!=='position'&&property!=='direction')failure(`${where}.property`,'expected position or direction');
      if(property==='position'&&kind==='directional')failure(where,'directional 3D light has no position');
      if(property==='direction'&&kind==='omni')failure(where,'omni 3D light has no direction');
      return {kind:`light.${property}`,id};
    }
    for(const host of ['canvasLight','canvasOccluder'] as const) if(Object.hasOwn(row,host)){
      record(row,where,[host,'property']);
      const id=visualId(row[host],`${where}.${host}`);
      const kind=host==='canvasLight'?canvas.lightKinds.get(id):canvas.contourIds.has(id)?'contour':undefined;
      if(kind===undefined||(property!=='position'&&property!=='enabled')||(kind==='directional'&&property==='position'))
        failure(where,'expected a declared canvas object and relative position or enabled property');
      return {kind:`${host}.${property}`,id};
    }
    const shaderHost=shaderHostKeys.find(host=>Object.hasOwn(row,host)&&
      (host!=='panel'||(typeof property==='string'&&property.startsWith('uniforms.'))));
    if(shaderHost)return compileHostUniform(row,shaderHost,shaderInventory,where);
    const transform = property === 'transform.position' ? 'position' :
      property === 'transform.scale' ? 'scale' : property === 'transform.rotation' ? 'rotation' : undefined;
    if (Object.hasOwn(row, 'model')) {
      record(row, where, ['model', 'property']);
      if (!transform) failure(`${where}.property`, 'expected transform.position, transform.scale or transform.rotation');
      const id = visualId(row.model, `${where}.model`);
      const model = models?.get(id);
      const instance = instances.get(id);
      if (!model?.triangleCount || !instance) failure(where, 'unknown or empty model occurrence');
      if (parents.has(id)) failure(where, 'model transform track cannot target a parent instance');
      if (blockedModels.has(id)) failure(where, `competing transform writer for model ${JSON.stringify(id)}`);
      const world = instance.transform, local = instance.localTransform ?? world;
      const scale = [0, 1, 2].map(c => Math.hypot(local[c]!, local[c + 4]!, local[c + 8]!));
      const basis = linearIndices.map((n, i) => world[n] / scale[i % 3]!);
      const parent = instance.parent === undefined ? undefined : instances.get(instance.parent)!.transform;
      const parentBasis = parent ? linearIndices.map(n => parent[n]) : [1, 0, 0, 0, 1, 0, 0, 0, 1];
      if (!basis.every(Number.isFinite) || !parentBasis.every(Number.isFinite)) failure(where, 'invalid model transform basis');
      return { kind: `model.${transform}`, id, triangleOffset: model.triangleOffset, triangleCount: model.triangleCount,
        pivot: model.translation, basis, parentBasis };
    }
    if (Object.hasOwn(row, 'material')) {
      record(row, where, ['material', 'property', 'instance']);
      if (typeof property === 'string' && property.startsWith('uniforms.')) {
        const { id, slot, instance, declarations } = uniforms.select(row, where);
        const name = property.slice('uniforms.'.length);
        const type = uniforms.type(declarations, name, instance === undefined ? 'material' : 'instance', `${where}.property`);
        return { kind: 'material.uniform', id, slot, name, ...uniformShape(type),
          ...(instance === undefined ? {} : {instance}) };
      }
      if (property !== 'opacity' || Object.hasOwn(row, 'instance')) failure(`${where}.property`, 'expected shared opacity or a declared uniforms.<name>');
      const id = relative(root, insideProject(root, row.material, `${where}.material`)).split(sep).join('/');
      const slot = materialSlots?.get(id);
      if (!slot) failure(where, 'unknown rendered material');
      const material = materials.get(id);
      if (material?.alphaMode !== 'blend' || material.shadowOnly) failure(where, 'material.opacity requires alphaMode blend on an ordinary material');
      return { kind: 'material.opacity', id, slot };
    }
    if (Object.hasOwn(row, 'panel')) {
      record(row, where, ['panel', 'property', 'node', 'space']);
      if (!transform) failure(`${where}.property`, 'expected transform.position, transform.scale or transform.rotation');
      const id = visualId(row.panel, `${where}.panel`);
      const nodes = panelNodes.get(id);
      if (!nodes) failure(`${where}.panel`, `unknown panel ${JSON.stringify(id)}`);
      const node = Object.hasOwn(row, 'node') ? panelUpdateKey(row.node, `${where}.node`) : undefined;
      if (node !== undefined) {
        const target = nodes.get(node);
        if (!target || target.root) failure(`${where}.node`, 'expected an existing non-root node of the selected panel');
      }
      const scope = { id, ...(node === undefined ? {} : { node }) };
      const travel = Object.hasOwn(row, 'space');
      if (travel && (row.space !== 'travel' || transform !== 'position' || node !== undefined)) {
        failure(`${where}.space`, 'only panel position without a child node supports space: travel');
      }
      const regular = regularPanels.has(id) && node === undefined;
      const relativePosition = transform === 'position' && !travel;
      if (regular && !relativePosition) failure(where, 'regular inSurface panel root supports only relative position');
      requirePanelMotionPlatform(where, regular && relativePosition);
      if (transform === 'position') return { kind: 'panel.position', ...scope, ...(travel ? { space: 'travel' as const } : {}) };
      return { kind: `panel.${transform}`, ...scope };
    }
    return failure(where, 'expected one of panel, model or material and its property');
  };
  return compileTarget;
}

function compilePropertyClips(project: JsonObject, visual: Visual<DraftBinding>,
  compileTarget: CompilePropertyTarget): PropertyClip[] | undefined {
  const at = `${marker}: propertyClips`;
  const bindings = visual.presentation?.bindings ?? [];
  const rows = Object.hasOwn(project, 'propertyClips') ? list(project.propertyClips, at) : undefined;
  if (!rows && !bindings.some(binding => binding.op === 'property.play')) return undefined;
  if (rows && (!rows.length || rows.length > 64)) failure(at, 'expected 1 to 64 clips');
  const clips = new Set<string>();
  let keyCount = 0;
  const vector4 = (value: unknown, where: string): [number, number, number, number] => {
    const values = list(value, where);
    if (values.length !== 4 || !values.every((v): v is number => typeof v === 'number' && Number.isFinite(v))) {
      failure(where, 'expected 4 finite numbers');
    }
    return [values[0]!, values[1]!, values[2]!, values[3]!];
  };
  const compiled = rows?.map((item, i): PropertyClip => {
    const where = `${at}[${i}]`;
    const row = record(item, where, ['id', 'duration', 'tracks']);
    const id = visualId(row.id, `${where}.id`);
    if (clips.has(id)) failure(`${where}.id`, 'duplicate property clip ID');
    clips.add(id);
    const { duration } = row;
    if (typeof duration !== 'number' || !(duration > 0 && duration <= 3600)) {
      failure(`${where}.duration`, 'expected seconds in (0, 3600]');
    }
    const tracks = list(row.tracks, `${where}.tracks`);
    if (!tracks.length || tracks.length > 64) failure(`${where}.tracks`, 'expected 1 to 64 tracks');
    const targets = new Set<string>();
    return { id, duration, tracks: tracks.map((item, index) => {
      const trackAt = `${where}.tracks[${index}]`;
      const track = record(item, trackAt, ['target', 'interpolation', 'keys']);
      const targetAt=`${trackAt}.target`;
      const target:PropertyTarget = track.target && typeof track.target==='object' && Object.hasOwn(track.target,'camera') ? (()=>{
        const cameraTarget=record(track.target,targetAt,['camera','property']);
        const id=visualId(cameraTarget.camera,targetAt+'.camera');
        const camera=visual.cameras?.find(c=>c.id===id);
        if(!camera)failure(targetAt,'unknown animated camera');
        if(cameraTarget.property!=='view')failure(targetAt,'camera animation requires property view');
        return {kind:'camera.view' as const,id,projection:camera.projection};
      })() : compileTarget(track.target,targetAt);
      const targetKey = JSON.stringify(propertyDestination(target));
      if (targets.has(targetKey)) failure(`${trackAt}.target`, 'duplicate property target within this clip');
      targets.add(targetKey);
      const scalar = target.kind === 'shader.uniform' || target.kind === 'material.uniform' ? target.scalar : undefined;
      const visibility=target.kind==='canvasLight.enabled'||target.kind==='canvasOccluder.enabled';
      const interpolation = track.interpolation ?? (scalar||visibility ? 'step' : undefined);
      if ((scalar||visibility) && track.interpolation === 'linear') failure(`${trackAt}.interpolation`, 'discrete tracks require step interpolation');
      if (Object.hasOwn(track, 'interpolation') && track.interpolation !== 'linear' && track.interpolation !== 'step') {
        failure(`${trackAt}.interpolation`, 'expected linear or step');
      }
      const keys = list(track.keys, `${trackAt}.keys`);
      if (!keys.length || keys.length > 256) failure(`${trackAt}.keys`, 'expected 1 to 256 keys');
      if ((keyCount += keys.length) > 16384) failure(at, 'expected no more than 16384 total keys');
      let previous = -1;
      let previousDirection: [number,number,number] | undefined;
      return { target, ...(interpolation === 'linear' || interpolation === 'step' ? { interpolation } : {}),
        keys: keys.map((item, keyIndex) => {
          const keyAt = `${trackAt}.keys[${keyIndex}]`;
          const { time, value } = record(item, keyAt, ['time', 'value']);
          if (typeof time !== 'number' || !Number.isFinite(time) || (keyIndex === 0 && time !== 0) ||
              time <= previous || time > duration) {
            failure(`${keyAt}.time`, 'keys must start at 0 and increase strictly up to the clip duration');
          }
          previous = time;
          if (target.kind === 'material.opacity') {
            if (typeof value !== 'number' || !(value >= 0 && value <= 1)) failure(`${keyAt}.value`, 'expected opacity in [0, 1]');
            return { time, value };
          }
          if (target.kind === 'material.uniform' || target.kind === 'shader.uniform') {
            return { time, value: uniformValue(shaderUniformType(target.scalar, target.components,target.columns), value, `${keyAt}.value`) };
          }
          const where = `${keyAt}.value`;
          if(target.kind==='camera.view'){
            const lens=target.projection==='perspective'?'fovYDegrees':'orthoHeight';
            const view=record(value,where,['target','rotation','distance',lens]);
            const focus=cameraVector(view.target,where+'.target');
            const q=vector4(view.rotation,where+'.rotation');
            if(Math.abs(Math.hypot(...q)-1)>1e-5)failure(where,'camera rotation requires a unit XYZW quaternion');
            const distance=view.distance,size=view[lens];
            if(typeof distance!=='number'||!(distance>=0.001&&distance<=1e8)||focus.some(n=>Math.abs(n)>Math.min(1e8,distance*1e5)))
              failure(where,'animated camera distance outside safe coordinate range');
            if(typeof size!=='number'||!(size>=0.001&&(lens==='fovYDegrees'?size<180:size<=1e8)))
              failure(where,'invalid animated camera '+lens);
            return {time,value:[...focus,...q,distance,size]};
          }
          if(target.kind==='light.position'||target.kind==='light.direction'){
            const raw=numberTuple(value,3,where);
            if(!raw.every(n=>Math.abs(n)<=3.4028234663852886e38))failure(where,'expected finite binary32 light vector components');
            if(target.kind==='light.position')return {time,value:raw.map(Math.fround)};
            const direction=unitVector(raw,where);
            if(previousDirection&&interpolation!=='step'&&direction.reduce((dot,n,i)=>dot+n*previousDirection![i]!,0)<=-.999999)
              failure(where,'opposed light directions require an intermediate key or step interpolation');
            previousDirection=direction;
            return {time,value:direction};
          }
          if (target.kind==='canvasLight.position'||target.kind==='canvasOccluder.position') {
            const p=numberTuple(value,2,where);
            if(p.some(n=>Math.abs(n)>32768))failure(where,'canvas offset must be within -32768..32768');
            return {time,value:p};
          }
          if (visibility) {
            if(typeof value!=='boolean')failure(where,'canvas visibility requires a boolean');
            return {time,value};
          }
          if (target.kind === 'model.rotation') {
            const quaternion = vector4(value, where);
            if (Math.abs(Math.hypot(...quaternion) - 1) > 1e-5) failure(where, 'expected a unit XYZW quaternion');
            return { time, value: quaternion };
          }
          if (target.kind === 'model.position' || target.kind === 'model.scale') {
            const vector = numberTuple(value, 3, where);
            if (target.kind === 'model.scale' && vector.some(n => n <= 0)) failure(where, 'model scale components must be positive');
            return { time, value: vector };
          }
          if (target.kind === 'panel.position') return { time, value: panelPosition(value, where, target.space) };
          if (target.kind === 'panel.scale') return { time, value: panelScale(value, where) };
          return { time, value: panelRotation(value, where) };
        }) };
    }) };
  });
  for (const binding of bindings) {
    if (binding.op === 'property.play' && !clips.has(binding.clip)) {
      failure(`${marker}: presentation`, `unknown property clip ${JSON.stringify(binding.clip)}`);
    }
  }
  return compiled;
}

function compileScriptProperties(project: JsonObject, panels: PanelNodes, compileTarget: CompilePropertyTarget,
    inputComponents: readonly InputComponent[] | undefined) {
  const componentIds = new Set(inputComponents?.map(row => row.id));
  const grants: ScriptPropertyGrant[] = [];
  const writers = new Set<string>();
  for (const runtime of ['js','native'] as const) {
    const group = project[runtime === 'js' ? 'behaviors' : 'nativeFrame'];
    if (group === undefined) continue;
    const name = runtime === 'js' ? 'behaviors' : 'nativeFrame';
    for (const [index, value] of list((group as JsonObject).modules, `${name}.modules`).entries()) {
      const module = value as JsonObject;
      const rows = runtime === 'js' ? (module.capabilities as JsonObject | undefined)?.properties : module.properties;
      if (rows === undefined) continue;
      const at = `${name}.modules[${index}].${runtime === 'js' ? 'capabilities.' : ''}properties`;
      const program = hostText(text(module.program ?? module.model, at), at, 128);
      const requested = list(rows, at);
      if (!requested.length || requested.length > 16) failure(at, 'expected 1–16 exact property grants');
      const seen = new Set<string>();
      for (const [index, row] of requested.entries()) {
        const where = `${at}[${index}]`;
        const {target: source, access} = record(row, where, ['target','access']);
        if (access !== 'read' && access !== 'write' && access !== 'readWrite') failure(where, 'expected read, write or readWrite');
        let target: ScriptPropertyTarget;
        if (source && typeof source === 'object' && Object.hasOwn(source,'component')) {
          const selector = record(source,`${where}.target`,['component','property']);
          const id = visualId(selector.component,`${where}.target.component`);
          if (selector.property !== 'rect' || !componentIds.has(id))
            failure(`${where}.target`, 'expected a declared input component with property rect');
          target = {kind:'component.rect',id};
        } else if (source && typeof source === 'object' && (source as JsonObject).property === 'text') {
          const selector = record(source, `${where}.target`, ['panel','node','property']);
          const id = visualId(selector.panel, `${where}.target.panel`);
          const node = panelUpdateKey(selector.node, `${where}.target.node`);
          const kind = panels.get(id)?.get(node)?.type;
          if (kind !== 'textInput' && kind !== 'text') failure(where, 'text grant requires a declared text or textInput node');
          target = {kind:'panel.text',id,node};
        } else {
          target = compileTarget(source, `${where}.target`);
        }
        const key = JSON.stringify(propertyDestination(target));
        const selector = JSON.stringify([key,'space' in target ? target.space : undefined]);
        if (seen.has(selector)) failure(where, 'duplicate property grant');
        seen.add(selector);
        if (access !== 'read') {
          if (writers.has(key)) failure(where, 'competing script property writers');
          writers.add(key);
        }
        grants.push({program,runtime,target,access});
      }
    }
  }
  return grants.length ? grants : undefined;
}

// The rich scene is lowered before property targets receive their material slots.
// Detect the selector only for the light ID wire version; the ordinary compiler
// below remains responsible for validating all grant and track shapes.
function needsSceneLightIds(project: JsonObject): boolean {
  const rows=(raw:unknown):JsonObject[]=>Array.isArray(raw)
    ? raw.filter(row=>row!==null&&typeof row==='object'&&!Array.isArray(row)) : [];
  const light=(row:JsonObject)=>row.target!==null&&typeof row.target==='object'&&Object.hasOwn(row.target,'light');
  return rows(project.propertyClips).some(clip=>rows(clip.tracks).some(light)) ||
    rows((project.behaviors as JsonObject | undefined)?.modules)
      .some(module=>rows((module.capabilities as JsonObject | undefined)?.properties).some(light)) ||
    rows((project.nativeFrame as JsonObject | undefined)?.modules).some(module=>rows(module.properties).some(light));
}

function capturedBehavior(source: string, mixed: boolean) {
  const input: unknown = JSON.parse(source);
  if (!input || typeof input !== 'object' || !('behaviors' in input)) {
    failure(behaviorSourceFile, 'expected a captured behavior input');
  }
  if (mixed) {
    const step = 'fixedStep' in input ? input.fixedStep : undefined;
    if (!step || typeof step !== 'object' || !('dt' in step) || step.dt !== 1 / 60) {
      failure(`${marker}: behaviors.fixedStep.dt`, 'mixed native/JS behavior requires a 1/60 second fixed step');
    }
  }
  return list(input.behaviors, `${behaviorSourceFile}: behaviors`).map(value => {
    if (!value || typeof value !== 'object' || !('model' in value) || !('refs' in value)) {
      failure(behaviorSourceFile, 'expected a captured behavior binding');
    }
    const capabilities = 'capabilities' in value ? value.capabilities : undefined;
    const readonlyPositions = ('controller' in value && value.controller === true) ||
      (!!capabilities && typeof capabilities === 'object' && 'positions' in capabilities && capabilities.positions === 'read');
    const surfaceInput = hasSurfaceInputCapabilities(capabilities);
    return { model: text(value.model, behaviorSourceFile),
      refs: list(value.refs, behaviorSourceFile).map(ref => text(ref, behaviorSourceFile)), readonlyPositions,
      frameworkEvents: !!capabilities && typeof capabilities === 'object' && 'frameworkEvents' in capabilities, surfaceInput };
  });
}

function behaviorWriters(behavior?: ReleasedBehavior, nativeFrame?: CompiledNativeFrame): Set<string> {
  const owned = new Set<string>();
  if (behavior) {
    // Use the authenticated, captured source, not a reread.
    for (const entry of capturedBehavior(behavior.source, nativeFrame !== undefined)) {
      if (entry.readonlyPositions) continue;
      owned.add(entry.model);
      for (const id of entry.refs) owned.add(id);
    }
  }
  for (const module of nativeFrame?.descriptor.modules ?? []) {
    const writes = new Set(module.refs.filter(ref => ref.writable).map(ref => ref.model));
    if (!module.controller && module.capabilities?.positions !== 'read') writes.add(module.model);
    for (const id of writes) {
      if (owned.has(id)) failure(`${marker}: nativeFrame`, `conflicting behavior writers for ${JSON.stringify(id)}`);
      owned.add(id);
    }
  }
  return owned;
}

function validateAttachmentAffine(values: readonly number[], where: string) {
  if (!values.every(Number.isFinite)) failure(where, 'expected a finite row-major 3x4 affine');
  const linear = [0, 1, 2, 4, 5, 6, 8, 9, 10].map(i => values[i]!);
  // Match native readAffine: normalize before taking the determinant to avoid overflow.
  const scale = Math.max(...linear.map(Math.abs));
  if (!(scale > 0)) failure(where, 'singular attachment affine');
  const [a, b, c, d, e, f, g, h, i] = linear.map(v => v / scale) as [number, number, number, number, number, number, number, number, number];
  if (a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g) === 0) failure(where, 'singular attachment affine');
}

function compileAttachments(root: string, value: unknown, scene: SceneInspection, ranges: Map<string, TriangleRange>,
  pose: CompiledPoseAssets, writers: ReadonlySet<string>, interaction?: Interaction): Attachment[] {
  const rows = list(value, 'attachments');
  if (!rows.length || rows.length > 64) failure('attachments', 'expected 1 to 64 rigid mesh attachments');
  const used = new Set<string>();
  const path = (v: unknown, where: string) => relative(root, insideProject(root, v, where)).split(sep).join('/');
  const jointIds = new Map<string, Set<unknown>>();
  return rows.map((v, n) => {
    const where = `attachments[${n}]`;
    const row = record(v, where, ['instance','mesh','source','jointFromModel']);
    const target = visualId(row.instance, `${where}.instance`), mesh = path(row.mesh, `${where}.mesh`);
    const key = JSON.stringify([target, mesh]), range = ranges.get(key);
    if (!range?.triangleCount || used.has(key)) failure(where, 'expected a unique nonempty target mesh occurrence');
    used.add(key);
    if (pose.bindings.some(b => b.instance === target && b.mesh === mesh) ||
        interaction?.grabs.some(g => g.mode === 'static' && g.instance === target))
      failure(where, 'target mesh is already controlled by deformation or a static grab');
    const s = record(row.source, `${where}.source`, ['instance','mesh','joint']);
    const source = { instance: visualId(s.instance, `${where}.source.instance`),
      mesh: path(s.mesh, `${where}.source.mesh`), joint: visualId(s.joint, `${where}.source.joint`) };
    if (target === source.instance || writers.has(target) || writers.has(source.instance))
      failure(where, 'rigid attachment requires distinct occurrences without a competing behavior writer');
    const bound = pose.bindings.find(b => b.instance === source.instance && b.mesh === source.mesh);
    if (!bound) failure(where, 'attachment source must select an exact deformed mesh');
    let ids = jointIds.get(bound.resource);
    if (!ids) {
      const asset: PoseDocument = JSON.parse(pose.resources.find(r => r.path === bound.resource)!.content);
      ids = new Set(asset.rig.joints?.map(j => j.id)); jointIds.set(bound.resource, ids);
    }
    if (!ids.has(source.joint)) failure(where, `unknown source joint ${JSON.stringify(source.joint)}`);
    const jointFromModel = list(row.jointFromModel, `${where}.jointFromModel`);
    if (jointFromModel.length !== 12 || !jointFromModel.every((x): x is number => typeof x === 'number' && Number.isFinite(x)))
      failure(where, 'jointFromModel must be a finite row-major 3x4 affine');
    validateAttachmentAffine(jointFromModel, `${where}.jointFromModel`);
    // Authored occurrences use rotation * positive diagonal scale. The inverse
    // rows are the unit columns divided by their length, with translated origin.
    const m = scene.instances.find(i => i.id === target)!.transform;
    rotationBasis(m, `${where}.modelFromWorld`);
    const modelFromWorld: number[] = [];
    for (let c = 0; c < 3; ++c) {
      const length = Math.hypot(m[c], m[c+4], m[c+8]);
      const [x,y,z] = [m[c], m[c+4], m[c+8]].map(component => (component / length) / length);
      modelFromWorld.push(x,y,z, -(x*m[3] + y*m[7] + z*m[11]));
    }
    validateAttachmentAffine(modelFromWorld, `${where}.modelFromWorld`);
    return { instance: target, mesh, ranges: [{ offset: range.triangleOffset, count: range.triangleCount }],
      source, jointFromModel: jointFromModel as number[], modelFromWorld };
  });
}

function checkDynamics(row: JsonObject, where: string) {
  if (Object.hasOwn(row, 'gravity') && !(Array.isArray(row.gravity) && row.gravity.length === 3 &&
      row.gravity.every(v => typeof v === 'number' && Number.isFinite(v) && Math.abs(v) <= 1000))) {
    failure(`${where}.gravity`, 'expected three finite rig-space components in [-1000, 1000]');
  }
  if (Object.hasOwn(row, 'dampingPerSecond') && !(typeof row.dampingPerSecond === 'number' &&
      row.dampingPerSecond >= 0 && row.dampingPerSecond <= 1000)) {
    failure(`${where}.dampingPerSecond`, 'expected a finite number in [0, 1000]');
  }
}

function chainVector(value: unknown, where: string): ChainVector {
  if (!Array.isArray(value) || value.length !== 3 || !value.every(v => typeof v === 'number' && Number.isFinite(v)))
    failure(where, 'expected three finite components');
  return [value[0], value[1], value[2]];
}

function compileChainMotion(value: unknown, globals: ShaderGlobals, where: string): ChainMotion {
  const row = record(value, where, ['translation', 'rotation', 'pivot']);
  const motion: ChainMotion = {};
  for (const [field, type] of [['translation', 'vec3'], ['rotation', 'vec4']] as const) {
    if (!Object.hasOwn(row, field)) continue;
    const name = row[field];
    const uniform = typeof name === 'string' ? globals.get(name) : undefined;
    if (typeof name !== 'string' || uniform?.type !== type)
      failure(`${where}.${field}`, `expected the exact name of a project shaderGlobals ${type} uniform`);
    if (field === 'rotation' && uniform.value.every(v => v === 0))
      failure(`${where}.${field}`, `shaderGlobals.${name} must start with a nonzero xyzw quaternion`);
    motion[field] = name;
  }
  if (motion.translation === undefined && motion.rotation === undefined)
    failure(where, 'expected translation or rotation');
  if (Object.hasOwn(row, 'pivot')) {
    motion.pivot = chainVector(row.pivot, `${where}.pivot`);
    if (motion.pivot.some(v => Math.abs(v) > 10000)) failure(`${where}.pivot`, 'components must be in [-10000, 10000]');
  }
  return motion;
}

function compileJointChains(root: string, project: JsonObject, deformation: Deformation[], globals: ShaderGlobals): JointChain[] | undefined {
  if (!Object.hasOwn(project, 'jointChains')) return undefined;
  const at = `${marker}: jointChains`;
  const rows = list(project.jointChains, at);
  if (!rows.length || rows.length > 64) failure(at, 'expected 1 to 64 joint chains');
  // Bind the same mesh occurrence as pose compilation. Native checks
  // contiguity and final-pose ownership on the compiled skeleton.
  const motionByOccurrence = new Map<string, { key: string | undefined; where: string }>();
  return rows.map((value, i) => {
    const where = `${at}[${i}]`;
    const row = record(value, where, ['instance', 'mesh', 'joints', 'gravity', 'dampingPerSecond', 'maxSwingRadians',
      'tip', 'stiffness', 'motion']);
    const instance = visualId(row.instance, `${where}.instance`);
    const mesh = relative(root, insideProject(root, row.mesh, `${where}.mesh`)).split(sep).join('/');
    if (!deformation.some(binding => binding.instance === instance && binding.mesh === mesh))
      failure(where, 'unknown deformed mesh occurrence');
    const joints = list(row.joints, `${where}.joints`).map((v, n) => visualId(v, `${where}.joints[${n}]`));
    const tip = Object.hasOwn(row, 'tip') ? chainVector(row.tip, `${where}.tip`) : undefined;
    if (tip) {
      const length = Math.hypot(...tip);
      if (length < 1e-6 || length > 10000) failure(`${where}.tip`, 'local offset length must be in [1e-6, 10000]');
    }
    const minJoints = tip ? 1 : 2;
    if (joints.length < minJoints || joints.length > 16 || new Set(joints).size !== joints.length)
      failure(`${where}.joints`, `expected ${minJoints} to 16 distinct joints${tip ? '' : ' without tip'}`);
    if (Object.hasOwn(row,'maxSwingRadians') && !(typeof row.maxSwingRadians === 'number' && row.maxSwingRadians >= 0 && row.maxSwingRadians <= Math.PI))
      failure(`${where}.maxSwingRadians`, 'expected a finite angle between zero and pi');
    checkDynamics(row, where);
    const stiffness = row.stiffness;
    if (Object.hasOwn(row, 'stiffness') && !(typeof stiffness === 'number' && stiffness >= 0 && stiffness <= 10000))
      failure(`${where}.stiffness`, 'expected a finite number in [0, 10000]');
    const motion = Object.hasOwn(row, 'motion') ? compileChainMotion(row.motion, globals, `${where}.motion`) : undefined;
    const occurrence = JSON.stringify([instance, mesh]);
    const motionKey = motion && JSON.stringify([motion.translation, motion.rotation, motion.pivot ?? [0, 0, 0]]);
    const prior = motionByOccurrence.get(occurrence);
    if (!prior) motionByOccurrence.set(occurrence, { key: motionKey, where });
    else if (prior.key !== motionKey)
      failure(`${where}.motion`, `must match ${prior.where}.motion for the same instance and mesh`);
    return { ...row, instance, mesh, joints, ...(tip && { tip }),
      ...(typeof stiffness === 'number' && { stiffness }), ...(motion && { motion }) };
  });
}

function compileInteraction(root: string, scene: SceneInspection, project: JsonObject, deformation: Deformation[],
  ranges: Map<string, TriangleRange>, models: Map<string, BehaviorModel>): Interaction | undefined {
  if (!Object.hasOwn(project, 'interaction')) return undefined;
  const at = `${marker}: interaction`;
  const authored = record(project.interaction, at, ['grabs', 'rigs']);
  const grabs = Object.hasOwn(authored, 'grabs') ? list(authored.grabs, `${at}.grabs`) : [];
  const rigRows = Object.hasOwn(authored, 'rigs') ? list(authored.rigs, `${at}.rigs`) : [];
  if (!grabs.length || grabs.length > 256 || rigRows.length > 64)
    failure(at, 'expected 1 to 256 grabs and at most 64 rigs');
  const meshes = new Map(scene.meshes.map(mesh => [mesh.path, mesh]));
  const vertexMaterials = new Set(scene.materials?.filter(material => material.shader?.usesVertex &&
    !material.shader.colorPassthrough).map(material => material.path));
  const deformed = new Map<string, Deformation[]>();
  for (const row of deformation) {
    const rows = deformed.get(row.instance);
    if (rows) rows.push(row);
    else deformed.set(row.instance, [row]);
  }
  const byRig = new Map<string, { mesh: string; bodies: Set<string> }>();
  const rigs = rigRows.map((value, index) => {
    const where = `${at}.rigs[${index}]`;
    const rig = record(value, where, ['instance', 'mesh', 'bodies', 'joints', 'returnSeconds', 'gravity', 'dampingPerSecond']);
    const instance = visualId(rig.instance, `${where}.instance`);
    const mesh = relative(root, insideProject(root, rig.mesh, `${where}.mesh`)).split(sep).join('/');
    const occurrences = deformed.get(instance);
    if (!occurrences?.some(binding => binding.mesh === mesh)) {
      failure(where, 'rig must identify a deformed mesh of the selected instance');
    }
    if (byRig.has(instance)) failure(where, 'duplicate interactive rig instance');
    validateSchemaJson(rig, where, 3);
    checkDynamics(rig, where);
    const bodies = new Set<string>();
    list(rig.bodies, `${where}.bodies`).forEach((body, i) => {
      const bodyAt = `${where}.bodies[${i}]`;
      const row = record(body, bodyAt, ['id', 'joint', 'mass', 'inertia', 'boneFromBody']);
      const id = visualId(row.id, `${bodyAt}.id`);
      if (bodies.has(id)) failure(bodyAt, 'duplicate body ID');
      bodies.add(id);
    });
    list(rig.joints, `${where}.joints`);
    byRig.set(instance, { mesh, bodies });
    return { ...rig, instance, mesh };
  });
  const usedRigs = new Set<string>();
  const seen = new Set<string>();
  const packed = grabs.map((value, index): Grab => {
    const where = `${at}.grabs[${index}]`;
    const row = record(value, where, ['instance', 'mesh', 'face', 'mode', 'body', 'point']);
    const instance = visualId(row.instance, `${where}.instance`);
    const mesh = relative(root, insideProject(root, row.mesh, `${where}.mesh`)).split(sep).join('/');
    const range = ranges.get(JSON.stringify([instance, mesh]));
    const triangles = meshes.get(mesh)?.triangles;
    if (!range || !triangles) failure(where, 'mesh does not belong to the selected scene instance');
    const face = text(row.face, `${where}.face`);
    const key = JSON.stringify([instance, mesh, face]);
    if (seen.has(key)) failure(where, 'duplicate grab face selector');
    seen.add(key);
    const picked: Span[] = [];
    for (const [slot, triangle] of triangles.entries()) {
      if (triangle.faceId !== face) continue;
      if (triangle.material !== undefined && vertexMaterials.has(triangle.material))
        failure(`${where}.face`, 'vertex-deformed faces cannot grant pointer grabs without a raster world hit');
      const offset = range.triangleOffset + slot;
      const last = picked.at(-1);
      if (last && last.offset + last.count === offset) ++last.count;
      else picked.push({ offset, count: 1 });
    }
    if (!picked.length) failure(`${where}.face`, `unknown triangle-producing face ${JSON.stringify(face)}`);
    const selector = { instance, mesh, face, ranges: picked };
    if (row.mode === 'static') {
      record(row, where, ['instance', 'mesh', 'face', 'mode']);
      if (deformed.has(instance)) failure(where, 'static grab cannot move a deformed instance');
      const model = models.get(instance)!;
      return { ...selector, mode: 'static', moveRanges: [{ offset: model.triangleOffset, count: model.triangleCount }] };
    }
    if (row.mode !== 'rig') failure(`${where}.mode`, 'expected static or rig');
    const rig = byRig.get(instance);
    if (rig?.mesh !== mesh) failure(where, 'rig grab must reference a declared rig on the selected mesh');
    const body = visualId(row.body, `${where}.body`);
    if (!rig.bodies.has(body)) failure(`${where}.body`, `unknown rig body ${JSON.stringify(body)}`);
    const point = row.point;
    if (!Array.isArray(point) || point.length !== 3 || !point.every(v => typeof v === 'number' && Number.isFinite(v))) {
      failure(`${where}.point`, 'expected three finite body-local coordinates');
    }
    usedRigs.add(instance);
    return { ...selector, mode: 'rig', body, point: point as [number, number, number] };
  });
  if (usedRigs.size !== byRig.size) failure(`${at}.rigs`, 'every interaction rig must be referenced by a grab');
  return { grabs: packed, ...(rigs.length ? { rigs } : {}) };
}

type NativeCapabilities = Partial<Record<
  'format' | 'protocol' | 'poseAssets' | 'jointInterpolation' | 'skinnedNormals' | 'morphNormals' | 'panelAssets' | 'panelContent' | 'panelWindowChrome' | 'programPublisher' | 'panelUpdates' | 'panelPresence' |
  'panelTransformTracks' | 'panelTransformModes' | 'regularSurfacePanel' | 'embeddedOverlayPanel' |
  'panelLocalPointer' |
  'panelScrollTree' |
  'nativeFrame' | 'nativeFrameActions' | 'nativeFrameBindings' | 'nativeFrameCapabilities' | 'nativeFrameEvents' | 'multiSurface' | 'poseControls' | 'jointChains' | 'jointChainSprings' | 'cameras' | 'renderScene' | 'renderQuality' | 'qualityEffects' |
  'cameraTracks' | 'cameraPostProcess' | 'actionAudio' |
  'propertyClips' | 'hierarchy' | 'modelLifecycle' | 'instanceMaterial' | 'materialOutline' | 'materialMask' | 'materialInteriorInk' | 'textureResidency' |
  'shaderUniformBindings' | 'shaderHostUniformBindings' | 'materialShader' | 'canvasItemShader' | 'textureBlitShader' | 'particleSources' |
  'environmentLighting' |
  'standaloneRegistration' | 'windowedStandalone' | 'loginStartupSettings' | 'directExecution' | 'attachments' | 'behavior' | 'interaction' | 'scopedEvents' |
  'clipMarkerActions' | 'gripEvents' | 'readonlyBehavior' | 'mixedStep' | 'clipTransport' | 'scriptProperties' |
  'webSurfaces' | 'spatialWeb' |
  'applicationEventListeners' | 'surfaceInput' | 'inputComponents', unknown>>;

function getCapabilities(output: string): NativeCapabilities {
  try {
    const value: unknown = JSON.parse(output);
    if (value !== null && typeof value === 'object' && !Array.isArray(value)) return value as NativeCapabilities;
  } catch { /* An older runtime may not emit an attestation. */ }
  return {};
}

function checkRuntime(binary: string, args: string[], timeout: number, location = binary): string {
  // Validate without inheriting the caller's project cwd or environment.
  const systemRoot = process.platform === 'win32' ? process.env.SystemRoot : undefined;
  const checked = spawnSync(binary, args, {
    cwd: dirname(location), env: systemRoot ? { SystemRoot: systemRoot } : {},
    windowsHide: true, encoding: 'utf8', timeout, maxBuffer: 64 * 1024,
  });
  if (checked.error || checked.status !== 0) {
    const detail = checked.error?.message || checked.stderr?.trim() || `exit ${checked.status ?? checked.signal}`;
    failure(location, `native ${args[0]} failed (requires a compatible runtime): ${detail}`);
  }
  return checked.stdout;
}

export function validatePlayerCapabilities(output: string, manifest: Manifest, location: string, standalone = false,
  readonlyBehavior = false, frameworkEvents = false, behaviorSurfaceInput = false, transparentCanvas = false) {
  const check = getCapabilities(output);
  const bindings = manifest.presentation?.bindings ?? [];
  const versioned = check.format === 'domiro.player-check/1';
  const has = (key: keyof NativeCapabilities) => versioned && check[key] === 1;
  const require = (needed: unknown, key: keyof NativeCapabilities, reason: string) => {
    if (needed && !has(key)) failure(location, reason);
  };
  require(manifest.deformation?.length, 'poseAssets', 'native player does not validate packaged pose assets');
  require(manifest.deformation?.some(row => row.jointInterpolation), 'jointInterpolation',
    'native player does not support packaged joint interpolation');
  require(manifest.deformation?.some(row => row.skinnedNormals), 'skinnedNormals',
    'native player does not support packaged skinned normals');
  require(manifest.deformation?.some(row => row.morphNormals), 'morphNormals',
    'native player does not support packaged morph normals');
  require(manifest.attachments, 'attachments', 'native player does not validate rigid socket attachments');
  require(manifest.propertyClips?.some(c => c.tracks.some(t => !t.target.kind.startsWith('panel.'))),
    'propertyClips', 'native player does not validate packaged scene property clips');
  require(manifest.materialUniformOverrides || manifest.propertyClips?.some(c => c.tracks.some(t => t.target.kind === 'material.uniform')),
    'shaderUniformBindings', 'native player does not support packaged named shader uniform bindings');
  require(manifest.propertyClips?.some(c=>c.tracks.some(t=>t.target.kind==='shader.uniform')) ||
    manifest.scriptProperties?.some(grant=>grant.target.kind==='shader.uniform'),
    'shaderHostUniformBindings','native player does not support packaged shader host uniform targets');
  require(manifest.shaderPrograms, 'materialShader', 'native player does not support authenticated packaged shaders');
  require(manifest.particleSources, 'particleSources', 'native player does not support joint-bound particle emitter sources');
  require(manifest.canvasItems, 'canvasItemShader', 'native player does not support authenticated canvas_item shaders');
  require(manifest.webSurfaces?.length, 'webSurfaces', 'native player does not support packaged web surfaces');
  require(manifest.webSurfaces?.some(page => page.spatial), 'spatialWeb', 'native player does not support spatial web textures');
  require(manifest.textureBlits, 'textureBlitShader', 'native player does not support Vulkan texture_blit passes');
  const regular = new Set(manifest.panels?.filter(p => embeddedPanelLayer(manifest.display?.surfaces[0], p) === 'regular').map(p => p.id));
  const overlay = manifest.panels?.some(p => embeddedPanelLayer(manifest.display?.surfaces[0], p) === 'overlay');
  require(regular.size, 'regularSurfacePanel', 'native player does not support panels in a regular primary surface');
  require(overlay, 'embeddedOverlayPanel', 'native player does not support panels in a transparent overlay');
  require(manifest.panels?.some(p => p.localPointer), 'panelLocalPointer', 'native player does not support local panel pointer input');
  const panelTransforms = manifest.panels?.some(p => p.nodeTransforms || (p.transform && !regular.has(p.id))) ||
    manifest.propertyClips?.some(c => c.tracks.some(t => t.target.kind.startsWith('panel.') &&
      !(t.target.kind === 'panel.position' && regular.has(t.target.id) && !t.target.node && !t.target.space)));
  require(panelTransforms, 'panelTransformTracks', 'native player does not validate packaged panel transforms');
  // Omission is itself a live policy during animation, not permission to fall back to snapshot.
  require(panelTransforms || manifest.panels?.some(p => p.nodeTransformModes ||
      (p.transformMode && !regular.has(p.id))),
    'panelTransformModes', 'native player does not support live and snapshot panel transform policies');
  require(manifest.hierarchy, 'hierarchy', 'native player does not validate packaged scene hierarchy');
  require(manifest.lifecycleModels, 'modelLifecycle', 'native player does not validate model lifetime bindings');
  require(bindings.some(binding => isPoseControl(binding.op)), 'poseControls', 'native player does not validate packaged pose controls');
  require(bindings.some(binding => isClipTransport(binding.op)), 'clipTransport', 'native player does not support packaged clip transport');
  require(hasActionOp(manifest.tools, 'playUntilMarker'), 'clipMarkerActions', 'native player does not support packaged clip marker actions');
  require(manifest.jointChains?.length, 'jointChains', 'native player does not validate packaged joint chains');
  require(manifest.jointChains?.some(row => ['tip', 'stiffness', 'motion'].some(field => Object.hasOwn(row, field))),
    'jointChainSprings', 'native player does not support packaged joint chain springs');
  require(manifest.panels?.length, 'panelAssets', 'native player does not validate packaged panel assets');
  require(manifest.panels?.some(p => p.scrollTree), 'panelScrollTree', 'native player does not support generic scrolling and selectable text');
  require(manifest.panels?.some(p => p.size || p.styledContent), 'panelContent', 'native player does not support styled panel content');
  require(manifest.panels?.some(p => p.borderless), 'panelWindowChrome', 'native player does not support borderless popup panels');
  require(bindings.some(binding => binding.op === 'panel.update'), 'panelUpdates', 'native player does not validate packaged panel updates');
  require(bindings.some(binding => binding.op === 'panel.update' && binding.mutation === 'setPresence'), 'panelPresence', 'native player does not support panel presence updates');
  require(manifest.nativeFrame, 'nativeFrame', 'native player does not support packaged native frame modules');
  require(manifest.nativeFrame?.modules.some(module => Object.hasOwn(module, 'actions')), 'nativeFrameActions',
    'native player does not support packaged native frame actions');
  require(nativeFrameBindingsRequired(manifest), 'nativeFrameBindings',
    'native player does not support packaged native frame bindings');
  require(nativeFrameCapabilitiesRequired(manifest), 'nativeFrameCapabilities',
    'native player does not support packaged native frame capabilities');
  require(nativeFrameEventsRequired(manifest), 'nativeFrameEvents',
    'native player does not support packaged native frame events');
  require((manifest.display?.surfaces.length ?? 1) > 1, 'multiSurface', 'native player does not support multiple packaged surfaces');
  require(manifest.events?.some(event => 'program' in event.publisher), 'programPublisher', 'native player does not support programmatic event publication');
  require(manifest.events?.some(event => 'grab' in event.publisher), 'gripEvents', 'native player does not route packaged grip events');
  require(manifest.events?.some(event => event.scope !== 'current-user'), 'scopedEvents', 'native player does not enforce scoped event read permissions');
  require(manifest.cameras, 'cameras', 'native player does not validate authored cameras and viewports');
  require(manifest.cameras?.some(camera => camera.postProcess !== undefined), 'cameraPostProcess',
    'native player does not support camera post-processing');
  require(manifest.audio,'actionAudio','native player does not support action audio');
  require(manifest.propertyClips?.some(clip=>clip.tracks.some(t=>t.target.kind==='camera.view')),
    'cameraTracks','native player does not support animated cameras');
  require(manifest.renderScene, 'renderScene', 'native player does not validate the material and lighting scene');
  require(manifest.environmentLighting, 'environmentLighting', 'native player does not support packaged ambient environment lighting');
  require(manifest.materialOutline, 'materialOutline', 'native player does not support packaged toon outlines');
  require(manifest.materialMask, 'materialMask', 'native player does not support packaged MASK cutouts');
  require(manifest.materialInteriorInk, 'materialInteriorInk', 'native player does not support packaged toon interior ink');
  require(manifest.textureResidency, 'textureResidency', 'native player does not support camera-driven texture residency');
  require(manifest.renderQuality, 'renderQuality', 'native player does not validate packaged render quality');
  require(hasQualityEffects(manifest.renderQuality), 'qualityEffects', 'native player does not validate packaged render quality effects');
  require(bindings.some(binding => binding.op === 'material.tint'), 'instanceMaterial', 'native player does not validate packaged instance materials');
  require(manifest.behavior, 'behavior', 'native player does not validate packaged behavior');
  require(manifest.behavior && manifest.nativeFrame, 'mixedStep', 'native player does not support mixed native/JS behavior steps');
  require(readonlyBehavior, 'readonlyBehavior', 'native player does not enforce read-only behavior bindings');
  require(manifest.scriptProperties, 'scriptProperties', 'native player lacks scoped script property access');
  require(frameworkEvents || manifest.inboundMessages, 'applicationEventListeners', 'native player lacks scoped application event listeners');
  require(behaviorSurfaceInput || manifest.nativeFrame?.modules.some(row => hasSurfaceInputCapabilities(row.capabilities)),
    'surfaceInput', 'native player does not support packaged surface input');
  require(manifest.inputComponents || transparentCanvas, 'inputComponents', 'native player does not support packaged input components or transparent canvas');
  require(manifest.interaction, 'interaction', 'native player does not validate packaged interaction');
  require(standalone, 'standaloneRegistration', 'standalone packaging requires a player with registered launch support');
  require(manifest.nativeFrame || manifest.behavior || manifest.shaderPrograms,
    'directExecution', 'packaged code requires a player with direct execution support');
  require(standalone && process.platform === 'win32', 'windowedStandalone',
    'Windows packaging requires a windowed player with direct desktop launch support');
  return { includesPanelRuntime: has('panelAssets'), ...(has('loginStartupSettings') && { loginStartupSettings: true }) };
}

export function validatePlayerManifest(binary: string, path: string, manifest: Manifest, standalone = false, location = binary) {
  let readonlyBehavior = false;
  let frameworkEvents = false;
  let surfaceInput = false;
  if (manifest.behavior) {
    const bytes = readPackedBehaviorSource(dirname(path), manifest.behavior);
    const entries = capturedBehavior(decoder.decode(bytes), manifest.nativeFrame !== undefined);
    readonlyBehavior = entries.some(entry => entry.readonlyPositions);
    frameworkEvents = entries.some(entry => entry.frameworkEvents);
    surfaceInput = entries.some(entry => entry.surfaceInput);
  }
  const output = checkRuntime(binary, ['--check-manifest', path],
    runtimeTimeout(!!manifest.webSurfaces, standalone ? 5_000 : 15_000), location);
  // Older Players already refuse primary canvas on these layers. Only if a
  // Player accepts without the flag, distinguish actual quads from panel mounts.
  const report = getCapabilities(output);
  const transparentCanvas = !manifest.inputComponents && manifest.canvasItems && primaryCanvasNeedsInputComponents(manifest.display) &&
    (report.format !== 'domiro.player-check/1' || report.inputComponents !== 1) &&
    sceneHasPrimaryCanvas(decoder.decode(boundedRegularFile(join(dirname(path),'scene.render'),128 * 1024 * 1024)));
  return validatePlayerCapabilities(output, manifest, location, standalone, readonlyBehavior, frameworkEvents, surfaceInput, transparentCanvas);
}

function nativePayload(stage: string, path: string, manifest: Manifest, engine?: EngineFile): string[] {
  if (process.platform !== 'win32' && process.platform !== 'linux') {
    failure('native runtime', `standalone application packaging is not supported on ${process.platform}`);
  }
  const windows = process.platform === 'win32';
  const extension = windows ? '.exe' : '';
  const host = `domiro-host${extension}`;
  const player = `domiro-player${extension}`;
  const binDir = cliBinDir;
  const files: string[] = [];
  // Standalone and manifest frames use Player; direct headless runs use Host.
  for (const name of [host, player]) {
    const source = join(binDir, name);
    const sourceStat = fs.lstatSync(source, { throwIfNoEntry: false });
    if (!sourceStat?.isFile()) {
      failure(source, 'required native runtime file is missing or is not a regular file; install matching native binaries beside Domiro');
    }
    if (sourceStat.size === 0) failure(source, 'required native runtime file is empty');
    if (!windows && !(sourceStat.mode & 0o111)) failure(source, 'required native runtime file is not executable');
    fs.copyFileSync(source, join(stage, name), fs.constants.COPYFILE_EXCL);
    files.push(name);
  }
  if (engine) {
    const matches = createFileVerifier();
    for (const { name, source, size, digest, executable } of packageRuntimeFiles(manifest, engine)) {
      const destination = join(stage, name);
      if (name.includes('/')) fs.mkdirSync(dirname(destination), { recursive: true });
      fs.copyFileSync(source, destination, fs.constants.COPYFILE_EXCL);
      if (!matches(destination, size, digest)) failure(source, 'engine payload changed since authenticated compilation');
      if (!windows && manifest.webSurfaces) fs.chmodSync(destination, executable ? 0o755 : 0o644);
      files.push(name);
    }
    const { component } = engine;
    for (const name of engineNotices(dirname(component))) {
      const notice = join(dirname(component), 'licenses', 'domiro-behavior', name);
      if (name === 'nlohmann-json.LICENSE' && fs.readFileSync(notice,'utf8') === hostLicense) continue;
      const leaf = `engine-${name}`;
      fs.copyFileSync(notice, join(stage, leaf), fs.constants.COPYFILE_EXCL);
      if (!windows && manifest.webSurfaces) fs.chmodSync(join(stage, leaf), 0o644);
      files.push(leaf);
    }
  }
  checkRuntime(join(stage, host), ['--check-manifest', path], runtimeTimeout(!!manifest.webSurfaces, 5_000), join(binDir, host));
  const programEvents = manifest.events?.some(event => 'program' in event.publisher);
  const scopedEvents = manifest.events?.some(event => event.scope !== 'current-user');
  const gripEvents = manifest.events?.some(event => 'grab' in event.publisher);
  const clipMarkerActions = hasActionOp(manifest.tools, 'playUntilMarker');
  if (manifest.behavior || programEvents || manifest.nativeFrame || scopedEvents || gripEvents || clipMarkerActions) {
    const hostPath = join(binDir, host);
    const check = getCapabilities(checkRuntime(join(stage, host), ['--capabilities'], 5_000, hostPath));
    if ((manifest.behavior || manifest.nativeFrame) && (check.protocol !== 'domiro.run/1' || check.directExecution !== 1)) {
      failure(hostPath, 'packaged behavior requires a host with direct execution support');
    }
    if (clipMarkerActions && (check.protocol !== 'domiro.run/1' || check.clipMarkerActions !== 1)) {
      failure(hostPath, 'native host does not support packaged clip marker actions');
    }
    if (scopedEvents && (check.protocol !== 'domiro.run/1' || check.scopedEvents !== 1)) {
      failure(hostPath, 'native host does not enforce scoped event read permissions');
    }
    if (gripEvents && (check.protocol !== 'domiro.run/1' || check.gripEvents !== 1)) {
      failure(hostPath, 'native host does not support packaged grip events');
    }
    if (programEvents && (check.protocol !== 'domiro.run/1' || check.programPublisher !== 1)) {
      failure(hostPath, 'native host does not support programmatic event publication');
    }
    if (manifest.nativeFrame && (check.protocol !== 'domiro.run/1' || check.nativeFrame !== 1)) {
      failure(hostPath, 'native host does not support packaged native frame modules');
    }
    if (nativeFrameBindingsRequired(manifest)) validateNativeFrameHostBindings(check, hostPath);
    if (manifest.nativeFrame?.modules.some(module => Object.hasOwn(module, 'actions')) &&
        (check.protocol !== 'domiro.run/1' || check.nativeFrameActions !== 1)) {
      failure(hostPath, 'native host does not support packaged native frame actions');
    }
    if (nativeFrameEventsRequired(manifest) && (check.protocol !== 'domiro.run/1' || check.nativeFrameEvents !== 1)) {
      failure(hostPath, 'native host does not support packaged native frame events');
    }
    if (manifest.behavior && manifest.nativeFrame && (check.protocol !== 'domiro.run/1' || check.mixedStep !== 1)) {
      failure(hostPath, 'native host does not support mixed native/JS behavior steps');
    }
  }
  const { includesPanelRuntime, loginStartupSettings } = validatePlayerManifest(join(stage, player), path, manifest, true, join(binDir, player));

  const write = (name: string, contents: string) => {
    fs.writeFileSync(join(stage, name), contents, { flag: 'wx' });
    files.push(name);
  };
  write('LICENSE', license);
  write('nlohmann-json.LICENSE', hostLicense);
  if (windows) write('runtime-THIRD_PARTY_NOTICES', runtimeNotices);
  if (includesPanelRuntime) {
    write('ui-layout-THIRD_PARTY_NOTICES', layoutNotices);
    write('ui-panel-THIRD_PARTY_NOTICES', panelNotices);
  }
  for (const name of fs.readdirSync(binDir).sort()) {
    if (!/^THIRD[-_]PARTY[-_]NOTICES(?:\.(?:txt|md))?$/i.test(name) || files.some(file => file.toLowerCase() === name.toLowerCase())) continue;
    const notice = join(binDir, name);
    if (!fs.lstatSync(notice).isFile()) continue;
    fs.copyFileSync(notice, join(stage, name), fs.constants.COPYFILE_EXCL);
    files.push(name);
  }
  if (windows) {
    // Double-click domiro-player.exe itself. A launch.cmd would open a
    // console even when the executable is a GUI application.
    if (loginStartupSettings) write('startup-settings.cmd',
      '@echo off\r\nsetlocal DisableDelayedExpansion\r\nstart "" /b "%~dp0domiro-player.exe" --startup-settings\r\n');
  } else {
    const launcher = (name: string, args: string) => {
      write(`${name}.sh`, '#!/bin/sh\nset -eu\ncase "$0" in /*) launcher=$0 ;; *) launcher=$PWD/$0 ;; esac\napp_dir=${launcher%/*}\n' +
        `exec "$app_dir/domiro-player" ${args}\n`);
      fs.chmodSync(join(stage, `${name}.sh`), 0o755);
    };
    launcher('launch', '--standalone "$app_dir/app.manifest.json"');
    if (loginStartupSettings) launcher('startup-settings', '--startup-settings');
  }
  return files;
}

const manifestFile = 'app.manifest.json';

export type CompiledScenePackage = { manifest: Manifest; files: Map<string, string | Uint8Array>; engine?: EngineFile };

type WebEngineFile = { path: string; size: number; sha256: string };
type PackageRuntimeFile = { name: string; source: string; size: number; digest: string; executable: boolean };

function webEnginePins(engine: EngineFile): WebEngineFile[] {
  const pins = new Map(engine.files.map(pin => [pin.path, pin]));
  return requiredWebEngineFiles(`${process.platform}-${process.arch}`).map((path: string) => {
    const pin = pins.get(path);
    if (!pin) failure(path, 'missing authenticated web engine pin');
    return { path, size: pin.size, sha256: pin.sha256 };
  });
}

export function packageRuntimeFiles(manifest: Manifest, engine?: EngineFile): PackageRuntimeFile[] {
  if (manifest.webSurfaces && !engine) failure('web engine', 'missing authenticated web engine');
  if (!engine) return [];
  const { component, size, digest } = engine;
  if (basename(component) !== behaviorComponentFile) failure(component, 'unexpected behavior runtime component name');
  const runtime = [{ name: behaviorComponentFile, source: component, size, digest, executable: false }];
  if (manifest.webSurfaces) {
    const { webHost } = engineFiles(`${process.platform}-${process.arch}`);
    for (const { path, size, sha256 } of webEnginePins(engine)) {
      runtime.push({ name: path, source: join(dirname(component), path), size, digest: sha256,
        executable: process.platform === 'linux' && path === webHost });
    }
  }
  return runtime;
}

/** Keep locale paths exclusive to the trusted engine inventory, never authored assets. */
export function scenePackageFileTree(names: Iterable<string>, runtime: readonly PackageRuntimeFile[]) {
  const paths = [...names];
  const locales = new Set<string>();
  for (const { name } of runtime) {
    if (name === 'locales/en-US.pak' || name === 'locales/zh-CN.pak') locales.add(basename(name));
    else paths.push(name);
  }
  const tree = packageFileTree(paths);
  if (locales.size) {
    const root = tree.get('')!;
    if (root.has('locales')) failure('locales', 'engine locale directory collides with package content');
    root.add('locales');
    tree.set('locales', locales);
  }
  return tree;
}

/** Lower project data in publication order without installing runtime files. */
export function compileScenePackage(root: string, options: CompileOptions = {}): CompiledScenePackage {
  return lowerScenePackage(root, options);
}

function lowerScenePackage(root: string, options: CompileOptions, buildNative = false) {
  const canonical = fs.realpathSync.native(resolve(root));
  const project = loadProject(canonical);
  if (options.webSurfaces === 'deny' && Object.hasOwn(project, 'webSurfaces'))
    failure(marker, 'scene render does not support web surfaces; use scene preview');
  const profile = selectProjectProfile(project.profiles, options.profile, marker);
  if (profile) record(profile, `${marker}: profile:${options.profile}`, profileBuildFields);
  const renderQuality = resolveRenderQuality(marker,
    Object.hasOwn(project, 'rendering') ? parseRendering(project.rendering, `${marker}: rendering`) : undefined,
    profile && Object.hasOwn(profile, 'rendering')
      ? parseRendering(profile.rendering, `${marker}: profile:${options.profile} rendering`) : undefined,
    options.profile);
  const requireGpu = needsRichRenderQuality(renderQuality);
  const hasNativeFrame = Object.hasOwn(project, 'nativeFrame');
  const nativePreview = !buildNative && hasNativeFrame && options.nativeFrame === 'preview';
  if (hasNativeFrame && !buildNative && !nativePreview) {
    failure(`${marker}: nativeFrame`, 'native frame modules require a standalone build or scene preview');
  }
  if (Object.hasOwn(project, 'behaviors') && options.behavior !== 'release') {
    failure(`${marker}: behaviors`, 'behavior modules require a standalone build or scene preview');
  }
  const shaderGlobals: ShaderGlobals = Object.hasOwn(project,'shaderGlobals')
    ? parseShaderGlobals(project.shaderGlobals,`${marker}: shaderGlobals`) : new Map();
  const shaderTools={...options.shaderTools,globalSchema:Object.fromEntries(Array.from(shaderGlobals,([name,{type}])=>[name,type]))};
  const scene=inspectScene(canonical,options.meshSession,shaderTools,'compile');
  if (scene.materials?.some(m=>m.shader?.colorPolicy?.samples) &&
      ((renderQuality?.msaa ?? 1) <= 1 || renderQuality?.temporalAA))
    failure(`${marker}: rendering`, 'spatial alpha-to-coverage requires explicit MSAA and cannot use temporalAA');
  if (renderQuality?.temporalAA && scene.materials?.some(m=>m.shader?.fragmentDepth))
    failure(`${marker}: rendering`, 'authored fragment DEPTH does not support temporalAA');
  if (renderQuality?.temporalAA && scene.materials?.some(m=>m.shader?.depthPrepassAlpha))
    failure(`${marker}: rendering`, 'depth_prepass_alpha does not support temporalAA');
  if (scene.materials?.some(material => material.shader?.stencil) &&
      (renderQuality?.directionalShadows || renderQuality?.temporalAA || (renderQuality?.msaa ?? 1) > 1)) {
    failure(`${marker}: rendering`, 'spatial stencil cannot be combined with directionalShadows, temporalAA, or MSAA > 1');
  }
  if (renderQuality?.temporalAA && scene.materials?.some(m => m.shader?.samplers?.some(s => s.color === 'normal_roughness'))) {
    failure(`${marker}: rendering`, 'spatial normal/roughness texture does not support temporalAA');
  }
  if (renderQuality?.directionalShadows && scene.materials?.some(material => material.shader?.writesPosition)) {
    failure(`${marker}: rendering`, 'spatial vertex POSITION overrides cannot be combined with directionalShadows');
  }
  if (renderQuality?.directionalShadows && scene.materials?.some(material => material.shader?.shadowIncompatible)) {
    failure(`${marker}: rendering`, 'spatial pass-dependent inputs or vertex matrix overrides cannot be combined with directionalShadows');
  }
  if (renderQuality?.directionalShadows) {
    const overrides = new Set(scene.materials?.filter(m=>m.shader?.writesLightVertex).map(m=>m.path));
    if (overrides.size) {
      const models = new Map(scene.models.map(m=>[m.path,m.meshes]));
      const meshes = new Map(scene.meshes.map(m=>[m.path,m]));
      if (scene.instances.some(i=>i.receiveShadow && models.get(i.model)!.some(path=>
          meshDrawRows(meshes.get(path)!).some(row=>row.material!==undefined && overrides.has(row.material)))))
        failure(`${marker}: rendering`, 'LIGHT_VERTEX writes cannot receive directional shadows');
    }
  }
  const textureBlits=inspectTextureBlits(canonical,project.textureBlits,createShaderInspector(canonical,shaderTools));
  const drawableFormats=inspectDrawableFormats(canonical,project.textureBlitFormats,textureBlits);
  const pose = compilePoseAssets(canonical, scene, project.deformation);
  for (const emitter of scene.particles ?? []) if (emitter.source) {
    const src = emitter.source, at = `${scene.scene}: particle ${emitter.id}.source`;
    src.mesh = relative(canonical, insideProject(canonical, src.mesh, `${at}.mesh`)).split(sep).join('/');
    const binding = pose.bindings.find(p=>p.instance===src.instance && p.mesh===src.mesh);
    if (!binding) failure(at, 'expected a deformable scene mesh occurrence');
    const asset: PoseDocument = JSON.parse(pose.resources.find(r=>r.path===binding.resource)!.content);
    if (!asset.rig.joints?.some(j=>j.id===src.joint)) failure(`${at}.joint`,'unknown source joint');
  }
  const tools = compileTools(canonical, project, pose);
  const { panels, resources: panelResources, nodes, canvasPanels } = compilePanels(canonical, project);
  const deformationKey = ({ instance, mesh }: { instance: string; mesh: string }) => JSON.stringify([instance, mesh]);
  const needsInteraction = Object.hasOwn(project, 'interaction');
  const hasAttachments = Object.hasOwn(project, 'attachments');
  const parentById = new Map(scene.instances.flatMap(row => row.parent === undefined ? [] : [[row.id, row.parent] as const]));
  const parents = new Set(parentById.values());
  const hasHierarchy = parents.size > 0;
  if (hasHierarchy && (Object.hasOwn(project, 'behaviors') || hasNativeFrame) && scene.instances.length > 64) {
    failure(scene.scene, 'scripted hierarchy supports at most 64 instances');
  }
  const ranges = needsInteraction || hasAttachments || pose.bindings.length ? new Map<string, TriangleRange>() : undefined;
  const models = needsInteraction || Object.hasOwn(project, 'behaviors') || hasNativeFrame || hasHierarchy ||
    Object.hasOwn(project, 'propertyClips') || Object.hasOwn(project, 'presentation') ||
    Object.hasOwn(project, 'materialUniformOverrides') ? new Map<string, BehaviorModel>() : undefined;
  // Player previews and standalone exports consume the same indexed scene.
  // Raw scene rendering and the data-only cache still support text consumers.
  const geometry = triangleStream(scene, ranges, models, buildNative || options.indexedGeometry ? pose.bindings : undefined);
  const deformation: Deformation[] = pose.bindings.map(binding => {
    const range = ranges?.get(deformationKey(binding));
    if (!range?.triangleCount) failure(binding.mesh, `deformation binding for ${binding.instance} must own a nonempty triangle range`);
    return { ...binding, ...range };
  });
  const hierarchy = hasHierarchy ? scene.instances.map(({ id, parent }): HierarchyRow => {
    const { triangleOffset, triangleCount } = models!.get(id)!;
    return { id, parent: parent ?? null, triangleOffset, triangleCount };
  }) : undefined;
  // Resolve grab geometry before public routes; the authenticated behavior planner requires validated event names.
  const interaction = needsInteraction ? compileInteraction(canonical, scene, project, deformation, ranges!, models!) : undefined;
  const jointChains = compileJointChains(canonical, project, deformation, shaderGlobals);
  const events = compileEvents(project, tools, interaction);
  const actionIds = new Set(tools.map(tool => tool.name));
  const audio = compileAudio(canonical,project.audio,actionIds);
  const inboundMessages = compileInboundMessages(project);
  const clipsByResource = new Map(pose.resources.map(row => [row.path,row.content]));
  const motionClip = (instance: string, clip: string) => {
    const rows = pose.bindings.filter(row => row.instance === instance);
    return rows.length > 0 && rows.every(row => Object.hasOwn(JSON.parse(clipsByResource.get(row.resource)!).clips,clip));
  };
  const visual = compileVisual(canonical, project, tools, deformation, pose.resources, nodes);
  const web = compileWebSurfaces(canonical, project.webSurfaces, shaderGlobals);
  const inputComponents = compileInputComponents(project.inputComponents,visual.display,web.surfaces);
  const surfaceInput = surfaceInputInventory(visual.display,inputComponents);
  const scopedInventory: BehaviorCapabilityInventory = {
    webPages: new Set(web.surfaces?.map(page => page.id)),
    events: new Set(events.map(event => event.type)),
    actions: actionIds,
    localEvent: ({ panel, node, type }) => {
      const target = nodes.get(panel)?.get(node);
      return type === 'pointer' ? target?.pointer === true
        : target?.type === (type === 'button.press' ? 'button' : 'textInput');
    },
    uiText: ({panel,node}) => nodes.get(panel)?.has(node) === true,
    projection: scope => {
      if (!visual.viewports?.some(row => row.id === scope.viewport)) return false;
      if ('world' in scope) return true;
      const row = pose.bindings.find(p => p.instance === scope.instance && p.mesh === scope.mesh);
      if (!row) return false;
      const asset: PoseDocument = JSON.parse(clipsByResource.get(row.resource)!);
      return asset.rig.joints?.some(j => j.id === scope.joint) === true;
    },
    frameworkEvent: ({type,action,instance,clip,panel}) => {
      if (action !== undefined) return actionIds.has(action);
      if (instance !== undefined && clip !== undefined) return motionClip(instance,clip);
      if (clip !== undefined) return Array.isArray(project.propertyClips) && project.propertyClips.some(row => row?.id === clip);
      if (panel !== undefined) return nodes.has(panel);
      if (type.startsWith('message.')) return inboundMessages?.some(row => `message.${row.type}` === type) === true;
      return type === 'connection.changed';
    },
    surfaceInput: surfaceInput.check,
  };
  const needsWeb = Object.hasOwn(project, 'webSurfaces');
  let engine: EngineFile | undefined;
  const select = () => engine ??= resolveEngine(needsWeb);
  const behavior = Object.hasOwn(project, 'behaviors') ?
    compileReleasedBehavior(canonical, project.behaviors, scene, scopedInventory, select) : undefined;
  const nativePublishers = new Set(events.flatMap(event => {
    const program = nativePublisher(event);
    return program === undefined ? [] : [program];
  }));
  const nativeInput = hasNativeFrame ? record(project.nativeFrame, 'nativeFrame', ['modules']) : undefined;
  let nativeProperties = false;
  const nativeFrame = nativeInput ? compileNativeFrame(canonical, {
    ...nativeInput, modules: list(nativeInput.modules, 'nativeFrame.modules').map((value, index) => {
      const row = record(value, `nativeFrame.modules[${index}]`, ['model','program','sources','refs','actions','properties','capabilities']);
      const {properties, ...binding} = row;
      nativeProperties ||= Object.hasOwn(row, 'properties');
      return binding;
    })
  }, scene, actionIds, nativeProperties, scopedInventory, nativePublishers) : undefined;
  const writers = behaviorWriters(behavior, nativeFrame);
  const hasMovingAncestor = (id: string): boolean => {
    let parent = parentById.get(id);
    while (parent !== undefined) {
      if (writers.has(parent)) return true;
      parent = parentById.get(parent);
    }
    return false;
  };
  const attachments = hasAttachments ? compileAttachments(canonical, project.attachments, scene, ranges!, pose, writers, interaction) : undefined;
  const fixedGI = new Set(scene.instances.filter(i=>i.bakedGI==='static' || i.bakedGI==='occluder').map(i=>i.id));
  for (const id of [...writers,...deformation.map(row=>row.instance),...(interaction?.grabs.map(row=>row.instance)??[]),
    ...(attachments?.map(row=>row.instance)??[])]) {
    if(fixedGI.has(id)) failure(marker, `bakedGI fixed participant ${JSON.stringify(id)} cannot move or deform`);
  }
  for (const row of interaction?.grabs ?? []) {
    if (writers.has(row.instance)) {
      failure(`${marker}: interaction`, `conflicting behavior and grab owners for ${JSON.stringify(row.instance)}`);
    }
    if (row.mode === 'static' && parents.has(row.instance)) {
      failure(`${marker}: interaction`, `static grab cannot move parent instance ${JSON.stringify(row.instance)}`);
    }
    if (hasMovingAncestor(row.instance)) failure(`${marker}: interaction`, 'grab conflicts with an ancestor behavior writer');
  }
  for (const row of attachments ?? []) {
    if (hasMovingAncestor(row.instance) || hasMovingAncestor(row.source.instance)) {
      failure(`${marker}: attachments`, 'attachment conflicts with an ancestor behavior writer');
    }
  }
  if (hasHierarchy) validateHierarchyNormals(scene, deformation);
  const resources = [...pose.resources, ...panelResources];
  const embedded = panels.filter(p => p.inSurface);
  if (embedded.length > 1) failure(marker, 'only one inSurface panel is supported on the primary surface');
  const regularPanels = new Set<string>();
  const primary = visual.display?.surfaces[0];
  for (const panel of embedded) {
    const layer = embeddedPanelLayer(primary, panel);
    if (!layer) failure(marker, 'inSurface requires a regular opaque or transparent overlay primary surface');
    if (layer === 'regular') regularPanels.add(panel.id);
  }
  for (const panel of panels) {
    if (!panel.transform && !panel.transformMode) continue;
    const at = `${marker}: ui.panels ${JSON.stringify(panel.id)}`;
    const regular = regularPanels.has(panel.id);
    const t = panel.transform;
    if (regular && (panel.transformMode === 'snapshot' || t?.space !== undefined || t?.scale !== undefined || t?.rotation !== undefined)) {
      failure(at, 'regular inSurface panel root supports only live relative position');
    }
    requirePanelMotionPlatform(at, regular);
  }
  if (interaction?.grabs.length && visual.display?.surfaces[0].layer === 'wallpaper') {
    failure(`${marker}: interaction`, 'wallpaper surfaces do not accept pointer grabs');
  }
  const globalAmbient = readGlobalEnvironment();
  const projectAmbient = Object.hasOwn(project, 'environment')
    ? parseEnvironment(project.environment, `${marker}: environment`) : {};
  const authoredEnvironment = Object.keys(globalAmbient).length !== 0 || Object.keys(projectAmbient).length !== 0;
  const usesEnvironment = authoredEnvironment || visual.cameras?.some(camera => camera.environment);
  const ambient = usesEnvironment
    ? resolveEnvironment(!!scene.sky, `${marker}: environment`, globalAmbient, projectAmbient) : undefined;
  if (ambient) for (const camera of visual.cameras ?? []) {
    if (camera.environment) camera.environment.ambient = resolveEnvironment(!!scene.sky,
      `${marker}: camera ${camera.id}.environment`, ambient, camera.environment.ambient);
  }
  const primaryViewport = visual.display?.surfaces[0].viewport ?? 'desktop';
  const activeCamera = visual.cameras?.find(camera => camera.id === visual.viewports?.find(view => view.id === primaryViewport)?.camera);
  const extent = visual.display?.surfaces[0].extent as { mode: string; width?: number; height?: number } | undefined;
  const wantsCanvas = ['canvasItems','canvasLights','canvasOccluders','canvasProjection'].some(key=>Object.hasOwn(project,key)) ||
    canvasPanels.length>0;
  if (canvasPanels.length && process.platform !== 'win32') failure(marker, 'native canvas panel hosts currently require Windows');
  if (Object.hasOwn(project,'canvasItems') && (interaction?.grabs.length || (primary?.layer === 'overlay' && !primary.transparent)))
    failure(marker, 'canvasItems require a regular, wallpaper or transparent overlay primary surface without 3D grabs');
  const renderCamera = (camera: Camera) => ({
    projection: camera.projection, eye: camera.eye, target: camera.target, up: camera.up,
    verticalSize: camera.projection === 'orthographic'
      ? camera.orthoHeight ?? cameraDefaults.orthoHeight : camera.fovYDegrees ?? cameraDefaults.fovYDegrees,
    near: camera.near ?? cameraDefaults.near, far: camera.far ?? cameraDefaults.far,
    cullMask: camera.cullMask, ambient: camera.environment?.ambient, exposure: camera.exposure,
  });
  const namedCameras = Object.hasOwn(project, 'cameras') ? visual.cameras : undefined;
  const cameraTextures = compileCameraTextures(project.cameraTextures, namedCameras).map(texture => ({
    ...texture, view: renderCamera(namedCameras!.find(camera => camera.id === texture.camera)!),
  }));
  let render = compileRenderScene(canonical, scene, deformation, activeCamera && renderCamera(activeCamera),
    requireGpu || wantsCanvas || ambient || visual.cameras?.some(camera => camera.exposure !== undefined)
      ? { width: extent?.width ?? 512, height: extent?.height ?? 512 } : undefined,
    shaderTools, textureBlits, drawableFormats, ambient, cameraTextures,
    visual.cameras?.some(camera => camera.cullMask !== undefined), !authoredEnvironment, needsSceneLightIds(project), clipsByResource,
    typeof geometry==='string' ? undefined : geometry, web.surfaces);
  const canvas = compileCanvasMounts(canonical, project.canvasItems, project.canvasLights, project.canvasOccluders, project.canvasProjection, canvasPanels,
    (raw, at) => insideProject(canonical, raw, at), (panel, node) => nodes.get(panel)?.get(node)?.canvasSurface === true,
    (render?.content.match(/^(?:texture|sealed_texture|resident_texture|feedback_texture|camera_texture|web_texture|gi_texture) /gm) ?? []).length, shaderTools);
  for (const {id, postProcess} of namedCameras ?? []) {
    if (postProcess === undefined) continue;
    const at = `${marker}: cameras.${id}.postProcess`;
    const item = canvas.quadGeometry.get(postProcess);
    if (!item) failure(at, `unknown primary canvas item ${JSON.stringify(postProcess)}`);
    if (!item.postBindable) failure(at, 'expected an untextured primary canvas item with hint_screen_texture, blend_disabled and unshaded');
    if (inputComponents?.some(component => component.canvasItem === postProcess))
      failure(at, 'camera post-processing cannot bind an input component');
  }
  // Reserve these quads for cameras, keeping their shader hosts for global and per-item animation.
  for (const {postProcess} of namedCameras ?? []) {
    if (postProcess !== undefined) canvas.quadGeometry.delete(postProcess);
  }
  validateWebCanvasTargets(web.surfaces, canvas.quadGeometry);
  if (web.surfaces) select();
  for (const component of inputComponents ?? []) if (component.canvasItem !== undefined) {
    const geometry = canvas.quadGeometry.get(component.canvasItem);
    const at = `inputComponents.${component.id}.canvasItem`;
    if (!geometry) failure(at,'expected a declared primary canvas item');
    if (geometry.w !== component.rect[2] || geometry.h !== component.rect[3])
      failure(at,'initial component width and height must equal the canvas item dimensions');
    if (!geometry.componentBindable) failure(at,'component-bound canvas item requires an identity 2x2 affine and no extra clip');
  }
  if (canvas.lines.length) {
    if (!render) failure(marker, 'canvas_item requires a packed GPU scene');
    const additions = canvas.resources.filter(({path})=>!render!.resources.some(r=>r.path===path));
    render = {...render, content: render.content.replace(/^DOMIRO_SCENE [1-8]\n/, 'DOMIRO_SCENE 9\n') +
      canvas.lines.join('\n') + '\n', resources: [...render.resources, ...additions]};
  }
  const shaderInventory:ShaderPropertyInventory={
    globals:shaderGlobals,panels:canvas.bindings.nodes,hosts:new Map([
      ['sky',new Map(scene.sky?[['environment',scene.sky]]:[])],
      ['fogVolume',new Map(scene.fogVolumes?.map(row=>[row.id,row.shader]))],
      ['particleEmitter',new Map(scene.particles?.map(row=>[row.id,row.shader]))],
      ['canvasItem',canvas.bindings.quads],
      ['textureBlit',new Map(textureBlits.map(row=>[row.id,row.shader]))],
    ]),
  };
  validateShaderGlobals(shaderInventory,scene.materials);
  if(shaderGlobals.size){
    if(!render)failure(marker,'shaderGlobals requires a packed GPU scene');
    const rows=shaderGlobalRecords(shaderGlobals).join('\n');
    render={...render,content:render.content.replace(/^DOMIRO_SCENE [1-8]\n/, 'DOMIRO_SCENE 9\n')
      .replace(/^DOMIRO_SCENE \d+\n/, header => `${header}${rows}\n`)};
  }
  const blockedModels = new Set([...writers, ...deformation.map(row => row.instance),
    ...(interaction?.grabs.map(row => row.instance) ?? []), ...(attachments?.map(row => row.instance) ?? [])]);
  for(const id of fixedGI) blockedModels.add(id);
  for (const id of parentById.keys()) if (hasMovingAncestor(id)) blockedModels.add(id);
  const compileTarget=propertyTargetCompiler(canonical,scene,models,render?.materialSlots,nodes,blockedModels,parents,regularPanels,shaderInventory,canvas.motion);
  const propertyClips = compilePropertyClips(project, visual, compileTarget);
  const scriptProperties = compileScriptProperties(project,nodes,compileTarget,inputComponents);
  const mutable = new Set((visual.presentation?.bindings ?? []).flatMap(b => b.op === 'model.mount' || b.op === 'model.unmount' ? [b.instance] : []));
  const lifecycleModels = [...mutable].map(id => {
    if(fixedGI.has(id)) failure(marker, `bakedGI fixed participant ${JSON.stringify(id)} cannot use model lifecycle`);
    const row = models?.get(id);
    if (!row || !row.triangleCount || mutable.size > 64 || parents.has(id)) failure(`${marker}: presentation`, 'model lifecycle requires a declared leaf occurrence with geometry (maximum 64)');
    if (attachments?.some(a => a.instance === id || a.source.instance === id) ||
        propertyClips?.some(c => c.tracks.some(t => t.target.kind.startsWith('model.') && t.target.id === id)) ||
        scriptProperties?.some(({target}) => target.kind.startsWith('model.') && target.id === id)) {
      failure(`${marker}: presentation`, `model lifecycle conflicts with retained binding on ${JSON.stringify(id)}`);
    }
    return { id, triangleOffset: row.triangleOffset, triangleCount: row.triangleCount };
  });
  const packedVisual = lowerMaterialTints(visual, scene, models, render?.materialSlots, propertyClips, mutable);
  const hasTint = packedVisual.presentation?.bindings.some(binding => binding.op === 'material.tint');
  const materialUniformOverrides = compileUniformOverrides(canonical, project, scene, render?.materialSlots);
  const grantTargets = scriptProperties?.map(({target}) => target) ?? [];
  const uniformTracks = [...(propertyClips?.flatMap(clip => clip.tracks.map(({target}) => target)) ?? []), ...grantTargets]
    .filter(target => target.kind === 'material.uniform');
  const overrideSlots = new Set(materialUniformOverrides?.map(row => row.slot));
  const cloneKeys = new Set(materialUniformOverrides?.map(row => JSON.stringify([row.slot,row.instance])));
  for (const row of [...(materialUniformOverrides ?? []), ...uniformTracks]) {
    if (row.instance === undefined) continue;
    if (mutable.has(row.instance)) failure(marker, 'shader uniform override conflicts with model lifecycle');
    cloneKeys.add(JSON.stringify([row.slot,row.instance]));
    overrideSlots.add(row.slot);
  }
  const boundUniformSlots = new Set([...overrideSlots, ...uniformTracks.map(t => t.slot)]);
  const tints = packedVisual.presentation?.bindings.flatMap(row => row.op === 'material.tint' ? [row] : []) ?? [];
  const opacityGrantSlots = new Set(grantTargets.flatMap(target => target.kind === 'material.opacity' ? [target.slot] : []));
  for (const tint of tints) {
    if (boundUniformSlots.has(tint.slot)) failure(marker, 'material.tint conflicts with shader uniform binding on the same material');
    if (opacityGrantSlots.has(tint.slot)) failure(marker, 'material.tint conflicts with script opacity binding on the same material');
    cloneKeys.add(JSON.stringify([tint.slot,tint.instance]));
  }
  if (cloneKeys.size + (render?.materialSlots.size ?? 0) + 1 > 65536) failure(marker, 'too many materials after occurrence overrides');
  if ([...opacityGrantSlots].some(slot => overrideSlots.has(slot)) ||
      propertyClips?.some(clip => clip.tracks.some(({target}) => target.kind === 'material.opacity' && overrideSlots.has(target.slot)))) {
    failure(marker, 'material.opacity conflicts with occurrence uniform overrides on the same material');
  }
  const instanceMaterials = hasTint || overrideSlots.size > 0;
  if (instanceMaterials && scene.instances.length > 4096) failure(scene.scene, 'instance material inventory supports at most 4096 instances');
  const projectId = hostText(scene.projectId, `${marker}: application.id`, 256);
  const triangles = typeof geometry==='string' ? geometry : geometry.finish();
  if (typeof geometry!=='string') {
    const digest = contentDigest(triangles);
    if (render) render.content = render.content.replace('\n', `\ngeometry ${digest}\n`);
    const names = geometry.packPoses(pose.resources,digest);
    for (const row of deformation) row.resource=names.get(row.resource)!;
  }
  const programs = render?.resources.filter(({ path }) => /^shader-[0-9a-f]{64}\.dsh$/.test(path))
    .map(({ path }) => path).sort() ?? [];
  if (programs.length > 16) failure(marker, 'scene shader inventory supports at most 16 distinct programs');
  const textureNames = new Set<string>();
  if (render) {
    for (const match of render.content.matchAll(/^(?:sealed_texture|feedback_texture) (.+)$/gm)) textureNames.add(match[1]!);
  }
  const sealedTextures = [...textureNames].sort();
  if (sealedTextures.length > 64) failure(marker, 'scene supports at most 64 distinct sealed shader textures');
  const shaderPrograms = render && programs.length
    ? { sceneSha256: contentDigest(render.content), programs, ...(sealedTextures.length ? {textures:sealedTextures} : {}) } : undefined;
  const metadata = { format: 'domiro.app/1', projectId, scene: 'scene.tri', pose: scene.pose, tools,
    ...(events.length ? { events } : {}), ...packedVisual, ...(render ? { renderScene: 'scene.render' as const } : {}),
    ...(inboundMessages ? { inboundMessages } : {}),
    ...(shaderPrograms ? { shaderPrograms } : {}),
    ...(scene.particles?.some(e=>e.source) ? { particleSources: true as const } : {}),
    ...(ambient || visual.cameras?.some(camera => camera.exposure !== undefined) ? { environmentLighting: true as const } : {}),
    ...(canvas.lines.length ? { canvasItems: true as const } : {}),
    ...(web.surfaces ? { webSurfaces: web.surfaces } : {}),
    ...(inputComponents ? { inputComponents } : {}),
    ...(audio.cues ? {audio:audio.cues} : {}),
    ...(textureBlits.length ? { textureBlits: true as const } : {}),
    ...(render?.materialOutline ? { materialOutline: true as const } : {}),
    ...(render?.materialMask ? { materialMask: true as const } : {}),
    ...(render?.materialInteriorInk ? { materialInteriorInk: true as const } : {}),
    ...(render?.textureResidency ? { textureResidency: true as const } : {}),
    ...(renderQuality ? { renderQuality } : {}),
    ...(deformation.length ? { deformation } : {}), ...(panels.length ? { panels } : {}),
    ...(jointChains ? { jointChains } : {}),
    ...(attachments ? { attachments } : {}),
    ...(propertyClips ? { propertyClips } : {}),
    ...(scriptProperties ? { scriptProperties } : {}),
    ...(materialUniformOverrides ? { materialUniformOverrides } : {}),
    ...(hierarchy || instanceMaterials ? { hierarchy: hierarchy ?? scene.instances.map(({ id }): HierarchyRow => {
      const { triangleOffset, triangleCount } = models!.get(id)!;
      return { id, parent: null, triangleOffset, triangleCount };
    }) } : {}),
    ...(lifecycleModels.length ? { lifecycleModels } : {}),
    ...(behavior ? { behavior: behavior.descriptor } : {}),
    ...(web.surfaces ? { webComponentSha256: engine!.digest, webEngineFiles: webEnginePins(engine!) } : {}),
    ...(nativeFrame ? { nativeFrame: nativeFrame.descriptor } : {}),
    ...(behavior || nativeFrame ? { behaviorModels: [...models!.values()] } : {}),
    ...(interaction ? { interaction } : {}) } as const;
  const revision = createHash('sha256').update(JSON.stringify(metadata)).update('\n').update(triangles);
  if (render) {
    revision.update('\n').update(render.content);
    for (const { path, content } of render.resources) revision.update(path).update(content);
  }
  const manifest: Manifest = {
    ...metadata,
    revision: revision.digest('hex'),
  };
  const files = new Map<string, string | Uint8Array>([[manifest.scene, triangles]]);
  for (const { path, content } of resources) files.set(path, content);
  for (const [name, content] of audio.files) files.set(name, content);
  for (const [name, content] of web.files) files.set(name, content);
  if (behavior) files.set(behavior.descriptor.source, behavior.source);
  for (const [name, content] of nativeFrame?.files ?? []) files.set(name, content);
  if (render) {
    files.set(manifest.renderScene!, render.content);
    for (const { path, content } of render.resources) files.set(path, content);
  }
  const manifestText = `${JSON.stringify(manifest, null, 2)}\n`;
  if (Buffer.byteLength(manifestText, 'utf8') > 256 * 1024) {
    failure(manifestFile, 'native host accepts at most 256 KiB of manifest JSON');
  }
  files.set(manifestFile, manifestText);
  return { manifest, files, engine };
}

/** Publish a standalone app without loading project code or replacing an existing path. */
export function buildApp(root: string, output: string, profile?: string): Manifest {
  const requested = resolve(output);
  const parent = fs.realpathSync.native(dirname(requested));
  const target = join(parent, basename(requested));
  if (fs.lstatSync(target, { throwIfNoEntry: false })) failure(target, 'output already exists; expected a fresh directory');

  const { manifest, files, engine } = lowerScenePackage(root, { behavior: 'release', profile }, true);

  const stage = fs.mkdtempSync(join(parent, '.domiro-app-'));
  const published: string[] = [];
  const directories = new Map<string, fs.BigIntStats>();
  let createdTarget = false;
  try {
    for (const [name, content] of files) {
      const destination = join(stage, name);
      if (name.includes('/')) fs.mkdirSync(dirname(destination), { recursive: true });
      fs.writeFileSync(destination, content, { flag: 'wx' });
    }
    const runtime = nativePayload(stage, join(stage, manifestFile), manifest, engine);

    // Reserve the final path exclusively and publish the manifest last. Links
    // are same-volume and fail if a path appeared; a POSIX rename could clobber it.
    fs.mkdirSync(target);
    directories.set(target, fs.lstatSync(target, { bigint: true }));
    createdTarget = true;
    for (const name of [...runtime, ...files.keys()]) {
      let nested = target;
      for (const part of name.split('/').slice(0, -1)) {
        nested = join(nested, part);
        const known = directories.get(nested);
        if (!known) {
          fs.mkdirSync(nested);
          directories.set(nested, fs.lstatSync(nested, { bigint: true }));
        } else {
          const current = fs.lstatSync(nested, { bigint: true });
          if (!current.isDirectory() || current.dev !== known.dev || current.ino !== known.ino)
            failure(nested, 'publication directory changed');
        }
      }
      fs.linkSync(join(stage, name), join(target, name));
      published.push(name);
    }
    return manifest;
  } catch (error) {
    if (createdTarget) {
      for (const name of published.reverse()) {
        const path = join(target, name);
        const source = fs.statSync(join(stage, name), { bigint: true });
        const installed = fs.lstatSync(path, { bigint: true, throwIfNoEntry: false });
        if (installed?.dev === source.dev && installed.ino === source.ino) fs.unlinkSync(path);
      }
      for (const [path, source] of [...directories].reverse()) {
        const installed = fs.lstatSync(path, { bigint: true, throwIfNoEntry: false });
        if (!installed?.isDirectory() || installed.dev !== source.dev || installed.ino !== source.ino) continue;
        try {
          fs.rmdirSync(path);
        } catch (cleanupError) {
          // Another writer may own entries in the directory; never remove them.
          if (!['ENOENT', 'ENOTEMPTY', 'EEXIST'].includes((cleanupError as NodeJS.ErrnoException).code ?? '')) throw cleanupError;
        }
      }
    }
    throw Error(`${target}: ${message(error)}`, { cause: error });
  } finally {
    fs.rmSync(stage, { recursive: true, force: true });
  }
}
