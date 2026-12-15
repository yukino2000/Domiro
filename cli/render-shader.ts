// SPDX-License-Identifier: MIT
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { closeSync, constants, fstatSync, lstatSync, mkdtempSync, openSync, readFileSync, readSync, realpathSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, dirname, extname, isAbsolute, join, relative, resolve, sep } from 'node:path';
import { cliBinDir } from './runtime-paths';
import sceneFragment from '../runtime/shaders/scene.frag' with { type: 'text' };
import scenePickFragment from '../runtime/shaders/scene_pick.frag' with { type: 'text' };
import sceneVertex from '../runtime/shaders/scene.vert' with { type: 'text' };
import particleTrailVertex from '../runtime/shaders/particle_trail_material.vert' with { type: 'text' };
import scenePickVertex from '../runtime/shaders/scene_pick.vert' with { type: 'text' };
import shadowCaptureVertex from '../runtime/shaders/shadow_capture.vert' with { type: 'text' };
import shadowCutoutVertex from '../runtime/shaders/shadow_cutout.vert' with { type: 'text' };
import shadowCutoutFragment from '../runtime/shaders/shadow_cutout.frag' with { type: 'text' };
import sceneClip from '../runtime/shaders/scene_clip.glsl' with { type: 'text' };
import godotVertexHost from '../runtime/shaders/godot_vertex_host.glsl' with { type: 'text' };
import godotUniformBlock from '../runtime/shaders/godot_uniforms.glsl' with { type: 'text' };
import godotUniformAccess from '../runtime/shaders/godot_uniform_access.glsl' with { type: 'text' };
import effectConfig from '../runtime/shaders/effect_config.glsl' with { type: 'text' };
import sceneConfig from '../runtime/shaders/scene_config.glsl' with { type: 'text' };
import sceneCoverage from '../runtime/shaders/scene_coverage.glsl' with { type: 'text' };
import sceneMaterial from '../runtime/shaders/scene_material.glsl' with { type: 'text' };
import sceneLocalLighting from '../runtime/shaders/scene_local_lighting.glsl' with { type: 'text' };
import shadowReceiver from '../runtime/shaders/shadow_receiver.glsl' with { type: 'text' };
import temporalScene from '../runtime/shaders/temporal_scene.frag.glsl' with { type: 'text' };
import temporalVertex from '../runtime/shaders/temporal_scene.vert.glsl' with { type: 'text' };
import spatialLighting from '../runtime/shaders/godot_spatial_lighting.glsl' with { type: 'text' };
import vertexLightingKernel from '../runtime/shaders/godot_vertex_lighting.glsl' with { type: 'text' };
import sceneSurface from '../runtime/shaders/scene_surface.glsl' with { type: 'text' };
import sceneOpaqueSurface from '../runtime/shaders/scene_opaque_surface.glsl' with { type: 'text' };
import localShadow from '../runtime/shaders/local_shadow.glsl' with { type: 'text' };
import skyEnvironmentScene from '../runtime/shaders/sky_environment_scene.glsl' with { type: 'text' };
import skyEnvironmentOct from '../runtime/shaders/sky_environment_oct.glsl' with { type: 'text' };
import fogGrid from '../runtime/shaders/fog_grid.glsl' with { type: 'text' };
import fogIntegrate from '../runtime/shaders/fog_integrate.glsl' with { type: 'text' };
import { captureProjectDirectory } from './project-identity';
import { spatialCoverageCode } from './spatial-coverage';

export const shaderUniformWidths = {
  float: 1, vec2: 2, vec3: 3, vec4: 4,
  bool: 1, bvec2: 2, bvec3: 3, bvec4: 4,
  int: 1, ivec2: 2, ivec3: 3, ivec4: 4,
  uint: 1, uvec2: 2, uvec3: 3, uvec4: 4,
  mat2: 2, mat3: 3, mat4: 4,
} as const;
export type ShaderUniformType = keyof typeof shaderUniformWidths;
export type ShaderUniformComponent = number | boolean;
export type ShaderUniform = { name: string; type: ShaderUniformType; scope: 'material' | 'instance' | 'global'; value: ShaderUniformComponent[]; color?: 'srgb' };
export type ShaderDiscrete = 'bool' | 'int' | 'uint';
export function discreteUniform(type:ShaderUniformType):ShaderDiscrete|undefined {
  return type === 'bool' || type.startsWith('bvec') ? 'bool' :
    type === 'int' || type.startsWith('ivec') ? 'int' :
    type === 'uint' || type.startsWith('uvec') ? 'uint' : undefined;
}
export function shaderUniformType(scalar: ShaderDiscrete | undefined, width: 1 | 2 | 3 | 4, columns?: 2 | 3 | 4): ShaderUniformType {
  if (columns !== undefined) return `mat${columns}`;
  if (width === 1) return scalar ?? 'float';
  return `${scalar === 'int' ? 'i' : scalar === 'uint' ? 'u' : scalar === 'bool' ? 'b' : ''}vec${width}`;
}
export function shaderUniformColumns(type:ShaderUniformType):1|2|3|4 {
  return type.startsWith('mat') ? shaderUniformWidths[type] : 1;
}
export const shaderUniformAccess = godotUniformAccess;
const shaderUniformGL = `uniform vec4 godotValues[16];
uniform ivec4 domiroUniformInts[16];
uniform uvec4 domiroUniformUInts[16];
vec4 domiro_float_uniform(int slot) { return godotValues[slot]; }
int domiro_int_uniform(int slot) { return domiroUniformInts[slot].x; }
bool domiro_bool_uniform(int slot) { return domiroUniformInts[slot].x != 0; }
ivec4 domiro_ivec_uniform(int slot) { return domiroUniformInts[slot]; }
bvec4 domiro_bvec_uniform(int slot) { return notEqual(domiroUniformInts[slot],ivec4(0)); }
uvec4 domiro_uvec_uniform(int slot) { return domiroUniformUInts[slot]; }
`;

export type ShaderMode = 'spatial' | 'canvas_item' | 'particles' | 'sky' | 'fog' | 'texture_blit';
export type SpatialSampler = Readonly<{
  name: string; color: 'srgb' | 'data' | 'screen' | 'depth' | 'normal_roughness'; filter: 'nearest' | 'linear' | 'nearest_mipmap' | 'linear_mipmap'; wrap: 'repeat' | 'clamp';
}>;
type SpatialStencil = Readonly<{op: 'write' | 'write_depth_fail'; ref: number} | {op: 'read'; ref: number; compare: 'equal' | 'not_equal'}>;
export type SpatialBlend = 'blend_mix' | 'blend_add' | 'blend_sub' | 'blend_mul' | 'blend_premul_alpha';
type SpatialColorPolicy = Readonly<{blend: SpatialBlend; flags: number; samples: 0 | 1 | 2}>;
const spatialBlendModes: readonly SpatialBlend[] = ['blend_mix', 'blend_add', 'blend_sub', 'blend_mul', 'blend_premul_alpha'];
export type CompiledShader = {
  readonly mode: ShaderMode; readonly usesVertex: boolean; readonly writesPosition?: true;
  readonly fragmentModel?: true; readonly shadowIncompatible?: true;
  readonly environmentLighting?: true;
  readonly vertexLighting?: true;
  readonly shadowVertex?: true;
  readonly writesLightVertex?: true;
  readonly pointBuiltins?: true; readonly usesAlpha?: true;
  readonly shadowToOpacity?: true;
  readonly wireframe?: true;
  readonly particleTrails?: true;
  readonly depthTestDisabled?: true;
  readonly fragmentDepth?: true;
  readonly depthPrepassAlpha?: true;
  readonly depthTestInverted?: true;
  readonly colorPolicy?: SpatialColorPolicy;
  readonly streamingLod?: true;
  readonly fogOverride?: true;
  readonly skinDiffusion?: true;
  readonly instanceCustom?: true;
  readonly vertexChannels?: number;
  readonly colorPassthrough?: true;
  readonly stencil?: SpatialStencil;
  readonly samplers?: readonly SpatialSampler[]; uniforms: ShaderUniform[];
  readonly screenSamplers?: readonly SpatialSampler[];
  readonly canvasDestinationBlend?: true;
  readonly canvasPostProcess?: true;
};
type ShaderFile = { path: string; absolute: string };
export type ShaderTexture = Readonly<{ name: string; type: string; hint: string; alias: string; filter: string; repeat: string }>;
type ShaderVarying = Readonly<{
  name: string; symbol: string; type: string; interpolation: 'smooth' | 'flat';
  storage: 'vertex' | 'light'; location: number;
}>;
export type ShaderCodegen = Readonly<{
  mode: ShaderMode;
  uniforms: readonly ShaderUniform[];
  globals: Readonly<Record<string, string>>;
  stages: Readonly<Record<string, string>>;
  flags: Readonly<Record<string, boolean | number | string>>;
  textures: readonly ShaderTexture[];
  defines: readonly string[];
  varyings: readonly ShaderVarying[];
}>;
type StageSource = {
  name: string;
  variant: number;
  kind: 'vert' | 'frag' | 'comp';
  source: string;
} & ({backend: 'vk'; defines?: readonly string[]} | {backend: 'gl'; validationSource?: string});
export type ShaderModeWrapper = {
  stages: readonly string[];
  globals: readonly string[];
  textures?: true;
  resource(codegen: ShaderCodegen, where: string): {
    meta?: Readonly<Record<string, string>>;
    stages: readonly StageSource[];
    includes?: Readonly<Record<string, string>>;
  };
};
type SourceDependency = { path: string; digest: string };
type SourceSnapshot = { source: string; digest: string; bytes: number };
type SourceCompilation = {
  sourceDigest: string;
  includes: readonly SourceDependency[];
  includeDigest?: string;
  codegen: ShaderCodegen;
};
type Origin = { root: string; path: string; compilation: SourceCompilation; recheckRoot: () => void };
type ShaderResource = { path: string; content: Uint8Array };
/** Explicit private directories are for callers who provision the native author tools themselves.
 * These are never set by a project file, CLI flag, environment variable or PATH. */
export type ShaderToolOptions = {
  godotDirectory?: string;
  glslangDirectory?: string;
  globalSchema?: Readonly<Record<string, ShaderUniformType>>;
};
const origins = new WeakMap<CompiledShader, Origin>();
const maxSourceBytes = 256 * 1024;
const maxShaderIncludes = 32;
const maxShaderIncludeBytes = 1024 * 1024;
const maxVirtualShaderPathBytes = 1024;
const maxGlBytes = 64 * 1024;
const maxSpirvBytes = 256 * 1024;
const maxProgramBytes = 4 * 1024 * 1024;
const identifier = /^[a-zA-Z_][a-zA-Z_0-9]{0,63}$/;
const exeSuffix = process.platform === 'win32' ? '.exe' : '';
const binDirectory = cliBinDir;

export function shaderFloat(value: unknown, where: string): number {
  if (typeof value !== 'number') throw Error(`${where}: expected a finite binary32 number`);
  const rounded = Math.fround(value);
  if (!Number.isFinite(rounded) || (rounded === 0 && value !== 0)) {
    throw Error(`${where}: expected a finite binary32 number without underflow to zero`);
  }
  return rounded;
}

export function shaderUniformValue(type: ShaderUniformType, value: unknown, where: string): ShaderUniformComponent[] {
  function lane(value: unknown, at: string): ShaderUniformComponent {
    if (scalar === 'bool') {
      if (typeof value !== 'boolean') throw Error(`${at}: expected a boolean`);
      return value;
    }
    if (scalar === 'int') {
      if (typeof value !== 'number' || !Number.isInteger(value) || value < -2147483648 || value > 2147483647)
        throw Error(`${at}: expected a signed int32`);
      return value === 0 ? 0 : value;
    }
    if (scalar === 'uint') {
      if (typeof value !== 'number' || !Number.isInteger(value) || value < 0 || value > 4294967295)
        throw Error(`${at}: expected an unsigned uint32`);
      return value === 0 ? 0 : value;
    }
    return shaderFloat(value, at);
  }
  const scalar = discreteUniform(type), width = shaderUniformWidths[type] * shaderUniformColumns(type);
  if (width === 1) return [lane(value, where)];
  if (!Array.isArray(value) || value.length !== width) throw Error(`${where}: expected a ${type} tuple`);
  return Array.from(value, (component, i) => lane(component, `${where}[${i}]`));
}

export function applyShaderUniformOverrides(shader: CompiledShader, raw: unknown, where: string): void {
  if (raw === undefined) return;
  if (raw === null || typeof raw !== 'object' || Array.isArray(raw)) {
    throw Error(`${where}: expected an object of declared shader uniforms`);
  }
  for (const [name, value] of Object.entries(raw)) {
    const uniform = shader.uniforms.find(binding => binding.name === name);
    if (!uniform) throw Error(`${where}.${name}: no such declared shader uniform`);
    if (uniform.scope !== 'material') throw Error(`${where}.${name}: ${uniform.scope} uniforms cannot be overridden in a material`);
    uniform.value = shaderUniformValue(uniform.type, value, `${where}.${name}`);
  }
}

const shaderTextDecoder = new TextDecoder('utf-8', { fatal: true });

function readShaderText(file: ShaderFile, limit: number): SourceSnapshot {
  const metadata = lstatSync(file.absolute);
  if (!metadata.isFile() || metadata.size > limit) throw Error(`${file.path}: expected a shader text file of at most ${limit} bytes`);
  const fd = openSync(file.absolute, constants.O_RDONLY | (constants.O_NOFOLLOW ?? 0) | (constants.O_NONBLOCK ?? 0));
  try {
    const actual = fstatSync(fd);
    if (!actual.isFile() || actual.size > limit || actual.dev !== metadata.dev || actual.ino !== metadata.ino) {
      throw Error(`${file.path}: shader file changed while opening`);
    }
    const bytes = new Uint8Array(actual.size + 1);
    let offset = 0;
    while (offset < bytes.length) {
      const count = readSync(fd, bytes, offset, bytes.length - offset, null);
      if (!count) break;
      offset += count;
    }
    if (offset !== actual.size) throw Error(`${file.path}: shader file size changed while reading`);
    let source: string;
    try { source = shaderTextDecoder.decode(bytes.subarray(0, offset)); }
    catch { throw Error(`${file.path}: invalid UTF-8 shader source`); }
    if (source.includes('\0')) throw Error(`${file.path}: shader source contains a NUL byte`);
    return {source, digest: createHash('sha256').update(bytes.subarray(0, offset)).digest('hex'), bytes: offset};
  } finally { closeSync(fd); }
}

function inDirectory(path: string, directory: string): boolean {
  const rel = relative(directory, path);
  return rel !== '..' && !rel.startsWith(`..${sep}`) && !isAbsolute(rel);
}

function virtualShaderPath(path: string): string {
  if (Buffer.byteLength(path) + 6 > maxVirtualShaderPathBytes || path.split('/').some(part =>
    !/^[A-Za-z0-9_. -]+$/.test(part) || /[. ]$/.test(part) ||
    /^(?:con|prn|aux|nul|com[0-9]|lpt[0-9])(?:\.|$)/i.test(part))) {
    throw Error(`${path}: invalid project shader include path`);
  }
  return `res://${path}`;
}

function readProjectSource(root: string, path: string): SourceSnapshot {
  const candidate = resolve(root, path);
  // Match the normal asset boundary, then require canonical identity to keep
  // include-once/cycle keys from aliasing physical files through symlinks.
  if (!inDirectory(candidate, root) || candidate === root) throw Error(`${path}: shader path is outside the project root`);
  let actual: string;
  try {
    let part = root;
    for (const component of path.split('/')) {
      if (!component || component === '.' || component === '..' || /[\\:\x00]/.test(component))
        throw Error('expected a canonical project-relative path');
      part = join(part, component);
      if (lstatSync(part).isSymbolicLink()) throw Error('shader source cannot use a symlink or junction');
    }
    actual = realpathSync.native(candidate);
  } catch (error) { throw Error(`${path}: cannot resolve shader source: ${error instanceof Error ? error.message : String(error)}`); }
  if (!inDirectory(actual, root)) throw Error(`${path}: shader path resolves outside the project root`);
  if (actual !== candidate) throw Error(`${path}: shader source requires its canonical project path (no symlink or case aliases)`);
  return readShaderText({path, absolute: actual}, maxSourceBytes);
}

function dependenciesMatch(root: string, includes: readonly SourceDependency[]): boolean {
  try { return includes.every(({path, digest}) => readProjectSource(root, path).digest === digest); }
  catch { return false; }
}

function tool(executable: string, directory: string, root: string, where: string): string {
  if (!isAbsolute(directory)) throw Error(`${where}: Domiro private shader tool directory must be absolute`);
  const path = join(directory, executable + exeSuffix);
  if (!lstatSync(path, {throwIfNoEntry: false})?.isFile()) {
    throw Error(`${where}: missing Domiro private shader tool ${path}; use a Domiro authoring package that includes ${executable}`);
  }
  const canonical = realpathSync.native(path);
  if (inDirectory(canonical, root)) throw Error(`${where}: refusing a shader tool from inside the project`);
  return canonical;
}

function scratch<T>(run: (directory: string) => T): T {
  const directory = mkdtempSync(join(tmpdir(), 'domiro-godot-shader-'));
  try { return run(directory); }
  finally { rmSync(directory, {recursive: true, force: true}); }
}

function runTool(executable: string, args: string[], cwd: string, where: string, step: string): string;
function runTool(executable: string, args: string[], cwd: string, where: string, step: string,
    includeDeadline: number): {stdout: string; missing?: string};
function runTool(executable: string, args: string[], cwd: string, where: string, step: string,
    includeDeadline?: number): string | {stdout: string; missing?: string} {
  const timeout = includeDeadline === undefined ? 30_000 : Math.ceil(includeDeadline - performance.now());
  if (timeout < 1) throw Error(`${where}: shader preprocessing exceeded its time budget`);
  const systemRoot = process.platform === 'win32' ? process.env.SystemRoot : undefined;
  const result = spawnSync(executable, args, {
    cwd, env: systemRoot ? {SystemRoot: systemRoot} : {}, stdio: ['ignore', 'pipe', 'pipe'],
    encoding: 'utf8', shell: false, windowsHide: true, timeout, maxBuffer: 1024 * 1024,
  });
  if (includeDeadline !== undefined && result.status === 3 && !result.error && !result.stderr) {
    const match = /^res:\/\/([^\r\n]+)\r?\n$/.exec(result.stdout);
    if (!match || extname(match[1]!) !== '.gdshaderinc') throw Error(`${where}: invalid include request from Godot compiler`);
    return {stdout: '', missing: match[1]!};
  }
  if (result.status !== 0 || result.error) {
    const detail = [result.stderr?.trim(), result.stdout?.trim()].filter(Boolean).join('\n')
      .replaceAll(cwd + sep, '').replaceAll('authored.gdshader', where);
    throw Error(`${where}: ${step} failed${detail ? `\n${detail}` :
      ` (${result.error?.message ?? result.signal ?? result.status})`}`);
  }
  return includeDeadline === undefined ? result.stdout : {stdout: result.stdout};
}

function compileShaderSource(executable: string, root: string, file: ShaderFile, source: SourceSnapshot,
    schemaText: string): {stdout: string; includes: SourceDependency[]} {
  return scratch(directory => {
    const input = 'authored.gdshader';
    writeFileSync(join(directory, input), source.source, {flag: 'wx'});
    const argv = [input];
    if (schemaText) {
      writeFileSync(join(directory, 'globals.schema'), schemaText, {flag: 'wx'});
      argv.push('--globals', 'globals.schema');
    }
    if (!source.source.includes('#')) {
      return {stdout: runTool(executable, argv, directory, file.path, 'Godot 4.8 shader compilation'), includes: []};
    }
    const snapshotName = 'includes.bin';
    const snapshotPath = join(directory, snapshotName);
    argv.push('--source-path', virtualShaderPath(file.path), '--include-snapshot', snapshotName);
    writeFileSync(snapshotPath, '', {flag: 'wx'});
    const includes = new Map<string, string>();
    let aggregate = 0;
    const deadline = performance.now() + 30_000;
    for (;;) {
      const {stdout, missing} = runTool(executable, argv, directory, file.path, 'Godot 4.8 shader compilation', deadline);
      if (missing === undefined) return {stdout, includes: Array.from(includes, ([path, digest]) => ({path, digest}))};
      if (includes.has(missing)) throw Error(`${file.path}: Godot compiler re-requested an included shader file`);
      if (includes.size >= maxShaderIncludes) throw Error(`${file.path}: shader exceeds ${maxShaderIncludes} distinct active includes`);
      const name = Buffer.from(virtualShaderPath(missing), 'utf8');
      const included = readProjectSource(root, missing);
      aggregate += included.bytes;
      if (aggregate > maxShaderIncludeBytes) throw Error(`${file.path}: shader includes exceed the 1 MiB source budget`);
      const text = Buffer.from(included.source, 'utf8');
      const header = Buffer.alloc(8);
      header.writeUInt32LE(name.length);
      header.writeUInt32LE(text.length, 4);
      writeFileSync(snapshotPath, Buffer.concat([header, name, text]), {flag: 'a'});
      includes.set(missing, included.digest);
    }
  });
}

function object(value: unknown, where: string): Record<string, unknown> {
  if (!value || typeof value !== 'object' || Array.isArray(value)) throw Error(`${where}: expected compiler JSON object`);
  return value as Record<string, unknown>;
}

function codeText(value: unknown, where: string): string {
  if (typeof value !== 'string' || /[^\t\n\r\x20-\x7e]|^\s*#/m.test(value)) {
    throw Error(`${where}: expected generated ASCII GLSL without preprocessor directives`);
  }
  return value;
}

function readSpatialVaryings(raw: unknown, mode: ShaderMode, where: string): ShaderVarying[] {
  if (raw === undefined) return []; // Older private compilers reject varying declarations.
  const bad = (detail: string): never => { throw Error(`${where}: invalid reflected spatial varying: ${detail}`); };
  if (!Array.isArray(raw) || raw.length > 15 || (mode !== 'spatial' && raw.length)) return bad('invalid table');
  const symbols = new Set<string>(), names = new Set<string>();
  let location = 9, lightCount = 0, flatCount = 0, smoothCount = 0;
  return raw.map(item => {
    const row = object(item, `${where}: compiler varying`);
    const {name, symbol, type, interpolation, storage} = row;
    if (typeof name !== 'string' || !identifier.test(name) || names.has(name) ||
        typeof symbol !== 'string' || !/^m_[a-zA-Z0-9_]+$/.test(symbol) || symbols.has(symbol) ||
        typeof type !== 'string' || !/^(?:float|int|uint|[iu]?vec[234])$/.test(type) ||
        (interpolation !== 'smooth' && interpolation !== 'flat') ||
        (storage !== 'vertex' && storage !== 'light')) return bad('name, type, interpolation or storage');
    if (storage === 'vertex') {
      if (lightCount || row.location !== location++ || location > 16 ||
          (interpolation === 'flat' ? ++flatCount > 4 :
            ++smoothCount > 4 || !/^(?:float|vec[234])$/.test(type))) return bad(name + ' interface slot');
    } else if (row.location !== -1 || ++lightCount > 8) return bad(name + ' light storage');
    names.add(name);
    symbols.add(symbol);
    return {name, symbol, type, interpolation, storage, location: row.location as number};
  });
}

function readCodegen(stdout: string, where: string, expectedMode: ShaderMode, schema: ReadonlyMap<string, ShaderUniformType>): ShaderCodegen {
  let decoded: unknown;
  try { decoded = JSON.parse(stdout); }
  catch { throw Error(`${where}: invalid Godot 4.8 compiler JSON`); }
  const {mode, uniformSize, uniforms, globals, stages, flags, textures, defines} = object(decoded, where);
  if (mode !== expectedMode) {
    throw Error(`${where}: expected shader_type ${expectedMode}; compiler reported ${typeof mode === 'string' ? JSON.stringify(mode) : 'no shader mode (update the private Godot compiler)'}`);
  }
  if (!Array.isArray(textures) || textures.length > 16) throw Error(`${where}: invalid reflected shader textures`);
  if (!Array.isArray(uniforms) || uniforms.length > 16 || uniformSize !== (uniforms.length ? 256 : 0)) {
    throw Error(`${where}: expected at most 16 Godot shader uniform slots`);
  }
  const names = new Set<string>();
  let nextSlot = 0;
  const bindings = uniforms.map((raw: unknown, index): ShaderUniform => {
    const at = `${where}: uniform ${index + 1}`;
    const {name, type, scope, offset, value, color} = object(raw, at);
    if (typeof name !== 'string' || !identifier.test(name) || names.has(name)) {
      throw Error(`${at}: expected a unique shader uniform identifier`);
    }
    if (typeof type !== 'string' || !Object.hasOwn(shaderUniformWidths, type)) {
      throw Error(`${at} ${name}: unsupported shader uniform type ${String(type)}`);
    }
    const uniformType = type as ShaderUniformType;
    if (scope !== 'material' && scope !== 'instance' && scope !== 'global') {
      throw Error(`${at} ${name}: unsupported shader uniform scope ${String(scope)}`);
    }
    if (scope === 'global' && schema.get(name) !== uniformType) {
      throw Error(`${at} ${name}: global uniform must match the project declaration`);
    }
    if (color!==undefined && (color!=='srgb' || (type!=='vec3' && type!=='vec4'))) throw Error(`${at}: invalid color uniform`);
    const columns=shaderUniformColumns(uniformType);
    if (scope==='instance' && columns>1) throw Error(`${at} ${name}: Godot does not support instance matrix uniforms`);
    const width = scope === 'global' ? 0 : shaderUniformWidths[uniformType] * columns;
    const expectedOffset=nextSlot*16;
    nextSlot+=columns;
    if (nextSlot>16 || offset !== expectedOffset || !Array.isArray(value) || value.length !== width) {
      throw Error(`${at} ${name}: invalid compiler slot offset or default width`);
    }
    names.add(name);
    return {name, type: uniformType, scope, ...(color==='srgb' && {color:'srgb' as const}), value: scope === 'global' ? [] :
      shaderUniformValue(uniformType,width===1 ? value[0] : value,`${at} ${name}`)};
  });
  const readSources = (field: unknown, namespace: string) => Object.fromEntries(
    Object.entries(object(field, `${where}: compiler ${namespace}`))
      .map(([name, body]) => [name, codeText(body, `${where}: ${namespace}.${name}`)]));
  const feature = Object.fromEntries(Object.entries(object(flags, `${where}: compiler flags`)).map(([name, value]) => {
    if (!identifier.test(name) || !(typeof value === 'boolean' || typeof value === 'string' ||
        (typeof value === 'number' && Number.isSafeInteger(value)))) throw Error(`${where}: invalid compiler flag ${name}`);
    return [name, value];
  }));
  const samplers = textures.map((raw: unknown): ShaderTexture => {
    const {name, type, hint, alias, filter, repeat} = object(raw, `${where}: compiler texture`);
    if (typeof name !== 'string' || !identifier.test(name) || names.has(name) || typeof type !== 'string' ||
        typeof hint !== 'string' || typeof alias !== 'string' || typeof filter !== 'string' || typeof repeat !== 'string') {
      throw Error(`${where}: invalid reflected shader texture`);
    }
    names.add(name);
    return {name, type, hint, alias, filter, repeat};
  });
  if (!Array.isArray(defines) || defines.length > 32 || defines.some(value => typeof value !== 'string' ||
      !/^(?:[a-zA-Z_]\w{0,63}|#define [a-zA-Z_]\w{0,63}\n?)$/.test(value))) {
    throw Error(`${where}: invalid compiler shader defines`);
  }
  const result: ShaderCodegen = {mode: expectedMode, uniforms: bindings, globals: readSources(globals, 'globals'),
    stages: readSources(stages, 'stages'), flags: feature, textures: samplers, defines,
    varyings: readSpatialVaryings(object(decoded, where).varyings, expectedMode, where)};
  // Inspection and packaging agree on the subset even if the tool accepts more.
  if (mode === 'spatial') {
    checkWrapperInputs(result, spatialWrapper(false), where);
    validateSpatial(result, where);
  }
  return result;
}

function checkWrapperInputs(codegen: ShaderCodegen, wrapper: ShaderModeWrapper, where: string) {
  for (const [name, body] of Object.entries(codegen.stages)) {
    if (body.trim() && !wrapper.stages.includes(name)) throw Error(`${where}: unsupported shader stage ${name}`);
  }
  for (const [name, body] of Object.entries(codegen.globals)) {
    if (body.trim() && !wrapper.globals.includes(name)) throw Error(`${where}: unsupported shader stage globals ${name}`);
  }
  if (codegen.textures.length && !wrapper.textures) throw Error(`${where}: unsupported reflected texture uniforms`);
}

function reflectedSamplers(codegen: ShaderCodegen, where: string, canvas: boolean): SpatialSampler[] {
  if (codegen.textures.length > 4) throw Error(`${where}: expected at most four ${codegen.mode} samplers`);
  return codegen.textures.map(({name, type, hint, alias, filter, repeat}, slot) => {
    const mode = filter.slice('filter_'.length);
    const screen = hint === 'hint_screen_texture';
    const depth = !canvas && hint === 'hint_depth_texture';
    const normals = !canvas && hint === 'hint_normal_roughness_texture';
    if (type !== 'sampler2D' || alias !== `${canvas ? 'domiroScreen' : 'godotSampler'}${slot}` ||
        (!screen && !depth && !normals && (canvas || (hint !== '' && hint !== 'source_color' && hint !== 'hint_normal'))) ||
        !filter.startsWith('filter_') ||
        (mode !== 'nearest' && mode !== 'linear' && mode !== 'nearest_mipmap' && mode !== 'linear_mipmap') ||
        (repeat !== 'repeat_enable' && repeat !== 'repeat_disable')) {
      throw Error(`${where}: invalid reflected ${codegen.mode} sampler ${name} in slot ${slot}`);
    }
    if ((depth || normals) && (mode !== 'nearest' || repeat !== 'repeat_disable'))
      throw Error(`${where}: ${hint} requires nearest filtering and clamp`);
    return {name, color: screen ? 'screen' : depth ? 'depth' : normals ? 'normal_roughness' : hint === 'source_color' ? 'srgb' : 'data', filter: mode,
      wrap: repeat === 'repeat_enable' ? 'repeat' : 'clamp'};
  });
}
function spatialSamplers(codegen: ShaderCodegen, where: string) {
  const samplers = reflectedSamplers(codegen, where, false);
  if (samplers.some(s => s.color === 'screen' || s.color === 'depth' || s.color === 'normal_roughness') &&
      (codegen.flags.usesDiscard === true ||
       codegen.flags.blendMode !== 'blend_mix' || codegen.flags.depthDraw !== 'depth_draw_opaque' ||
       codegen.flags.depthTest !== 'depth_test_default'))
    throw Error(`${where}: spatial viewport samplers require default blend and depth and do not support discard`);
  if (samplers.some(s => s.color === 'depth' || s.color === 'normal_roughness') &&
      ['writesPosition','writesProjectionMatrix','writesModelviewMatrix','writesModelviewNormalMatrix'].some(k => codegen.flags[k] === true))
    throw Error(`${where}: opaque viewport textures require the active camera projection without vertex matrix or POSITION overrides`);
  return samplers;
}
export function canvasScreenSamplers(codegen: ShaderCodegen, where: string) {
  return reflectedSamplers(codegen, where, true);
}

const spatialMeshInputs = ['color', 'custom0', 'custom1', 'custom2', 'custom3', 'bone_indices', 'bone_weights'] as const;
const readsSpatialInstanceCustom = (codegen: ShaderCodegen) =>
  /\bdomiro_instance_custom\b/.test(`${codegen.globals.vertex ?? ''}\n${codegen.stages.vertex ?? ''}`);
function spatialMeshChannels(codegen: ShaderCodegen) {
  const vertex = `${codegen.globals.vertex ?? ''}\n${codegen.stages.vertex ?? ''}`;
  const fragment = [codegen.globals.fragment,codegen.stages.fragment,codegen.stages.light].join('\n');
  const color = /\bdomiro_color\b/.test(fragment);
  let mask = Number(color);
  spatialMeshInputs.forEach((name,lane)=> {
    if (new RegExp(`\\bdomiro_${name}\\b`).test(vertex)) mask |= 1 << lane;
  });
  return { mask, color };
}

function meshInputs(mask: number) {
  return spatialMeshInputs.flatMap((name,lane)=>(mask & (1<<lane)) ?
    [{name:`domiro_${name}`, attribute:`godotMesh${lane}`, location:9+lane, type:name==='bone_indices'?'uvec4':'vec4'}] : []);
}
function meshInputDeclarations(mask: number) {
  return meshInputs(mask).map(({attribute,location,type})=>`layout(location=${location}) in ${type} ${attribute};\n`).join('');
}

type SpatialLighting = {
  cull: 'back' | 'front' | 'disabled'; usesAlpha: boolean; view: boolean; lit: boolean; usesLight: boolean; vertex: boolean;
  vertexLighting: boolean;
  usesDiscard: boolean; environment: boolean;
  fragmentModel: boolean; shadowIncompatible: boolean; writesMatrices: boolean; passInputs: boolean;
  shadowVertex: boolean;
  writesLightVertex: boolean;
  depth: boolean;
  fragmentDepth: boolean;
  depthPrepassAlpha: boolean;
  depthTestInverted: boolean;
  streamingLod: boolean;
  fogOverride: boolean;
  customFog: boolean;
  skinDiffusion: boolean;
  pointSize: boolean; pointCoord: boolean;
  shadowToOpacity: boolean;
  wireframe: boolean;
  depthTestDisabled: boolean;
  colorPolicy?: SpatialColorPolicy;
  premulFactor: boolean;
  stencil?: SpatialStencil;
};

function spatialStencil(codegen: ShaderCodegen, where: string): SpatialStencil | undefined {
  const {stencilOp: op, stencilRef: ref, stencilCompare: compare,
    writesAlpha, blendMode, depthDraw, depthTest, shadowToOpacity} = codegen.flags;
  if (op === undefined && ref === undefined && compare === undefined) return;
  if (typeof ref !== 'number' || !Number.isInteger(ref) || ref < 1 || ref > 255)
    throw Error(`${where}: invalid spatial stencil reference (expected an integer from 1 to 255)`);
  if (writesAlpha !== true) throw Error(`${where}: spatial stencil requires authored ALPHA`);
  const occluded = op==='read' && compare==='equal' && depthTest==='depth_test_disabled';
  if (blendMode !== 'blend_mix' || depthDraw !== 'depth_draw_opaque' || (depthTest !== 'depth_test_default' && !occluded))
    throw Error(`${where}: spatial stencil requires standard blend and depth modes`);
  if (shadowToOpacity === true) throw Error(`${where}: spatial stencil cannot use shadow_to_opacity`);
  if ((op === 'write' || op === 'write_depth_fail') && compare === undefined) return {op, ref};
  if (op === 'read' && (compare === 'equal' || compare === 'not_equal')) return {op, ref, compare};
  throw Error(`${where}: invalid spatial stencil operation or comparison`);
}

const spatialShadowPass = /\bdomiro_in_shadow_pass\b/;

function validateSpatial(codegen: ShaderCodegen, where: string): SpatialLighting {
  const feature = codegen.flags;
  const depthTestDisabled = feature.depthTest === 'depth_test_disabled';
  const depthTestInverted = feature.depthTest === 'depth_test_inverted';
  if (!depthTestDisabled && !depthTestInverted && feature.depthTest !== 'depth_test_default')
    throw Error(`${where}: unsupported spatial depth test mode`);
  if (typeof feature.unshaded !== 'boolean') throw Error(`${where}: invalid spatial unshaded flag`);
  const writesMatrices = ['writesProjectionMatrix', 'writesModelviewMatrix', 'writesModelviewNormalMatrix']
    .some(name => feature[name] === true);
  if (writesMatrices && feature.writesAlpha)
    throw Error(`${where}: spatial vertex matrix overrides cannot be combined with ALPHA`);
  const cull = feature.cullMode;
  if (cull !== 'back' && cull !== 'front' && cull !== 'disabled') {
    throw Error(`${where}: unsupported shader cull mode ${String(cull)}`);
  }
  if (typeof feature.writesAlpha !== 'boolean') throw Error(`${where}: expected compiler flags.writesAlpha`);
  const blend = spatialBlendModes.find(mode => mode === feature.blendMode);
  if (!blend) throw Error(`${where}: unsupported spatial blend mode`);
  const samples = feature.alphaAntialiasing === 'alpha_to_coverage' ? 1 :
    feature.alphaAntialiasing === 'alpha_to_coverage_and_one' ? 2 : 0;
  const flags = Number(feature.alphaScissor === true) | (Number(feature.alphaHash === true) << 1) |
    (Number(feature.alphaEdge === true || feature.alphaTextureCoordinate === true) << 2);
  const premulFactor = feature.premulAlphaFactor === true;
  const colorPolicy = blend !== 'blend_mix' || flags || samples ? {blend, flags, samples} as const : undefined;
  if (premulFactor && blend !== 'blend_premul_alpha')
    throw Error(`${where}: PREMUL_ALPHA_FACTOR requires blend_premul_alpha`);
  if ((flags || samples) && (blend !== 'blend_mix' || !feature.writesAlpha) ||
      (flags & 4) && (!samples || !(flags & 3)))
    throw Error(`${where}: spatial coverage requires ALPHA, default blend, and scissor/hash with alpha edge controls`);
  if ((flags & 2) && codegen.varyings.some(v => v.storage === 'vertex' && v.location === 15))
    throw Error(`${where}: ALPHA_HASH_SCALE reserves one vertex varying location`);
  const stencil = spatialStencil(codegen, where);
  if (!codegen.stages.fragment?.trim()) throw Error(`${where}: expected compiled fragment shader stage`);
  const vertex = feature.usesVertex === true;
  const vertexBody = codegen.stages.vertex?.replace(/^\s*\{\s*\}\s*$/, '').trim();
  if (vertex !== !!vertexBody) throw Error(`${where}: inconsistent compiler vertex stage flag`);
  if (vertex && feature.writesAlpha) {
    if (feature.writesPosition === true) {
      throw Error(`${where}: spatial vertex POSITION overrides cannot be combined with ALPHA`);
    }
    if (feature.depthDraw !== 'depth_draw_opaque') {
      throw Error(`${where}: deformed ALPHA requires standard spatial depth write mode`);
    }
  }
  const vertexCode = `${codegen.globals.vertex ?? ''}\n${codegen.stages.vertex ?? ''}`;
  if (codegen.textures.length) {
    spatialSamplers(codegen, where);
    if (/\bgodotSampler[0-3]\b/.test(vertexCode)) {
      throw Error(`${where}: spatial material samplers are supported only in fragment() and light(), not vertex()`);
    }
  }
  const vertexLighting = feature.vertexLighting === true;
  if (vertex && !vertexLighting && /\bdomiro_roughness\b/.test(vertexCode))
    throw Error(`${where}: vertex ROUGHNESS requires vertex_lighting`);
  const unsupported = /\bdomiro_(modelview_matrix|modelview_normal_matrix|position)\b/;
  const depth = codegen.textures.some(t => t.hint === 'hint_depth_texture');
  // The inverse of the active projection is valid in both the main and the
  // ownership pass. Unlike normal/POSITION view inputs it needs no new varying.
  const viewInputs = depth ? /\bdomiro_(vertex|normal|view|view_matrix|inv_view_matrix)\b/
    : /\bdomiro_(vertex|normal|view|view_matrix|inv_view_matrix|projection_matrix|inv_projection_matrix)\b/;
  const code = [codegen.globals.fragment, codegen.stages.fragment, codegen.stages.light].filter(Boolean).join('\n');
  const usesFog = /\bdomiro_fog\b/.test(code);
  const fogDisabled = feature.fogDisabled === true;
  const fogOverride = fogDisabled || usesFog;
  const customFog = usesFog && !fogDisabled;
  const fragmentDepth = /\bdomiro_depth\b/.test(code);
  if (fragmentDepth && feature.writesDepth !== true)
    throw Error(`${where}: spatial DEPTH requires an authored write in fragment()`);
  const lightVertex = /\bdomiro_light_vertex\b/.test(code);
  const writesLightVertex = lightVertex && !feature.unshaded && feature.writesLightVertex === true;
  const transmission = /\bdomiro_sss_transmittance_color\b/.test(code);
  const strength = /\bdomiro_sss_strength\b/.test(code);
  const skinDiffusion = feature.skinDiffusion === true;
  const transmissionOutputs = /\bdomiro_sss_transmittance_(?:color|depth|boost)\b/.test(code);
  if ((transmissionOutputs || (strength && !skinDiffusion)) && (!transmission || !strength ||
      !/\bdomiro_sss_transmittance_depth\b/.test(code) || feature.unshaded || feature.writesAlpha || feature.usesLight))
    throw Error(`${where}: SSS_STRENGTH requires sss_mode_skin or opaque default-light transmittance COLOR and DEPTH`);
  const fragmentModel = /\bdomiro_(model_matrix|model_normal_matrix|node_position_world|node_position_view)\b/.test(code);
  const fragPassInputs = /\bdomiro_(fragcoord|screen_uv|viewport_size|camera_position_world|camera_direction_world|camera_visible_layers|node_position_view)\b/.test(code);
  // Cutout shadow vertex invocations use the main camera for deformed world positions.
  const shadowIncompatible = writesMatrices ||
    /\bdomiro_(view_matrix|inv_view_matrix|projection_matrix|inv_projection_matrix|modelview_matrix|modelview_normal_matrix|viewport_size|camera_position_world|camera_direction_world|camera_visible_layers|node_position_view)\b/.test(vertexCode) ||
    (feature.usesDiscard === true && fragPassInputs);
  const pointSize = /\bdomiro_point_size\b/.test(vertexCode);
  const pointCoord = /\bdomiro_point_coord\b/.test(code);
  const shadowVertex = spatialShadowPass.test(vertexCode);
  if (shadowVertex && (!vertex || feature.writesAlpha || pointSize || pointCoord ||
      feature.writesPosition === true || shadowIncompatible)) {
    throw Error(`${where}: vertex IN_SHADOW_PASS requires an authored opaque triangle vertex() without POSITION overrides or pass-dependent active camera/viewport inputs`);
  }
  const unsupportedInput = unsupported.exec(code);
  if (unsupportedInput) throw Error(`${where}: unsupported spatial shader input ${unsupportedInput[1].toUpperCase()}`);
  const lit = !feature.unshaded;
  const view = lit || lightVertex || viewInputs.test(code);
  const usesLight = feature.usesLight === true;
  if (usesLight !== !!codegen.stages.light?.trim()) throw Error(`${where}: inconsistent compiler light stage flag`);
  if (codegen.varyings.some(v => v.storage === 'vertex') && !vertex)
    throw Error(`${where}: spatial vertex varyings require an authored vertex()`);
  if (codegen.varyings.some(v => v.storage === 'light') && (!lit || !usesLight))
    throw Error(`${where}: spatial fragment-to-light varyings require an active light()`);
  const usesDiscard = feature.usesDiscard === true;
  if (usesDiscard && (view || usesLight || feature.usesFrontFacing === true || /\bdomiro_front_facing\b/.test(code)))
    throw Error(`${where}: spatial discard requires view-independent unshaded fragment() without FRONT_FACING or light() for picking and shadows`);
  if (usesDiscard && feature.writesAlpha)
    throw Error(`${where}: spatial discard does not support ALPHA blending`);
  if (usesDiscard && feature.writesPosition === true)
    throw Error(`${where}: spatial discard cannot be combined with a vertex POSITION override`);
  if (!lit && usesLight) throw Error(`${where}: light() is not supported with render_mode unshaded`);
  if (lit && typeof feature.ambientLightDisabled !== 'boolean') {
    throw Error(`${where}: expected compiler flags.ambientLightDisabled`);
  }
  const shadowToOpacity = feature.shadowToOpacity === true;
  if (shadowToOpacity && (!feature.writesAlpha || !lit || usesLight || vertex || usesDiscard ||
      codegen.textures.some(t => ['hint_depth_texture', 'hint_screen_texture', 'hint_normal_roughness_texture'].includes(t.hint))))
    throw Error(`${where}: shadow_to_opacity requires fragment ALPHA and built-in lighting without vertex(), light(), discard or viewport textures`);
  if (shadowToOpacity && spatialMeshChannels(codegen).color)
    throw Error(`${where}: shadow_to_opacity does not support mesh COLOR`);
  if (writesLightVertex && shadowToOpacity)
    throw Error(`${where}: LIGHT_VERTEX cannot be combined with shadow_to_opacity`);
  const wireframe = feature.wireframe === true;
  if (feature.particleTrails === true && (lit || usesLight || pointSize || pointCoord || wireframe || shadowVertex || shadowToOpacity ||
      depthTestDisabled || depthTestInverted || feature.depthPrepassAlpha || feature.streamingLod || fogOverride || colorPolicy ||
      fragmentDepth || stencil || writesMatrices || feature.writesPosition === true || fragmentModel ||
      fragPassInputs || readsSpatialInstanceCustom(codegen) || (spatialMeshChannels(codegen).mask & ~1) !== 0 ||
      codegen.textures.some(t => ['hint_depth_texture', 'hint_screen_texture', 'hint_normal_roughness_texture'].includes(t.hint))))
    throw Error(`${where}: particle_trails requires unshaded depth-tested ribbon geometry without viewport textures, mesh channels other than COLOR, custom instance data, matrix/clip overrides, or pass-dependent inputs`);
  const depthPrepassAlpha=feature.depthPrepassAlpha===true;
  if ((depthPrepassAlpha || depthTestInverted) && (!feature.writesAlpha || view || usesLight || usesDiscard || fragmentDepth ||
      feature.blendMode!=='blend_mix' || feature.depthDraw!=='depth_draw_opaque' || depthTestDisabled ||
      stencil || wireframe || pointSize || pointCoord || shadowToOpacity || shadowVertex || writesMatrices || colorPolicy ||
      feature.writesPosition===true ||
      codegen.textures.some(t=>['hint_depth_texture','hint_screen_texture','hint_normal_roughness_texture'].includes(t.hint)))) {
    throw Error(`${where}: depth_prepass_alpha/depth_test_inverted require standard unshaded ALPHA triangles without stencil, cutout/coverage modes or viewport textures`);
  }
  if (depthPrepassAlpha && depthTestInverted) throw Error(`${where}: depth_prepass_alpha requires default depth test`);
  if (skinDiffusion && (!strength || !lit || transmissionOutputs || fogOverride || colorPolicy ||
      feature.writesAlpha || feature.vertexLighting || feature.blendMode !== 'blend_mix' || feature.depthDraw !== 'depth_draw_opaque' ||
      depthTestDisabled || stencil || wireframe || pointSize || pointCoord || writesMatrices ||
      fragmentDepth || feature.writesPosition === true ||
      codegen.textures.some(t=>['hint_depth_texture','hint_screen_texture','hint_normal_roughness_texture'].includes(t.hint))))
    throw Error(`${where}: sss_mode_skin needs SSS_STRENGTH on lit opaque triangles without viewport reads, custom projection, fog or local transmittance`);
  if (colorPolicy && (stencil || wireframe || pointSize || pointCoord || shadowToOpacity || fragmentDepth ||
      depthTestDisabled || shadowVertex || writesMatrices || feature.writesPosition === true ||
      feature.depthDraw !== 'depth_draw_opaque' || feature.depthTest !== 'depth_test_default' ||
      codegen.textures.some(t => ['hint_depth_texture', 'hint_screen_texture', 'hint_normal_roughness_texture'].includes(t.hint))))
    throw Error(`${where}: spatial blend/coverage requires default depth and triangles without stencil, viewport textures or custom depth/projection`);
  const streamingLod = feature.streamingLod === true;
  if (streamingLod && (usesDiscard || feature.writesAlpha || fragmentDepth || depthTestDisabled || depthTestInverted ||
      wireframe || pointSize || pointCoord || stencil || colorPolicy || writesMatrices || feature.writesPosition === true ||
      feature.blendMode !== 'blend_mix' ||
      feature.depthDraw !== 'depth_draw_opaque' || codegen.textures.some(t =>
        ['hint_depth_texture','hint_screen_texture','hint_normal_roughness_texture'].includes(t.hint)))) {
    throw Error(`${where}: STREAMING_LOD requires opaque triangles with standard depth and no discard, stencil, wireframe or viewport sampler`);
  }
  if (fragmentDepth && (view || usesLight || feature.writesAlpha ||
      feature.blendMode !== 'blend_mix' || feature.depthDraw !== 'depth_draw_opaque' || depthTestDisabled ||
      stencil || wireframe || pointSize || pointCoord || shadowToOpacity || shadowVertex ||
      writesMatrices || feature.writesPosition === true ||
      codegen.textures.some(t => ['hint_depth_texture', 'hint_screen_texture', 'hint_normal_roughness_texture'].includes(t.hint)))) {
    throw Error(`${where}: spatial DEPTH requires view-independent unshaded opaque triangles with default blend/depth and without viewport textures, stencil, wireframe, point builtins, POSITION or matrix writes, shadow-only output or vertex IN_SHADOW_PASS`);
  }
  if (wireframe && (pointSize || pointCoord || shadowVertex || stencil || feature.writesAlpha ||
      codegen.textures.some(t => ['hint_depth_texture', 'hint_screen_texture', 'hint_normal_roughness_texture'].includes(t.hint))))
    throw Error(`${where}: wireframe requires opaque/cutout triangle coverage without point builtins, IN_SHADOW_PASS vertex branching, stencil, ALPHA or viewport textures`);
  if (depthTestDisabled && (wireframe || pointSize || pointCoord || shadowToOpacity || shadowVertex ||
      writesMatrices || feature.writesPosition === true))
    throw Error(`${where}: depth_test_disabled requires triangle rendering without stencil, wireframe, shadow-only output or vertex projection overrides`);
  if (view && feature.writesAlpha && !shadowToOpacity) throw Error(`${where}: view-dependent or lit ALPHA requires a matching ownership pass`);
  if (lit && (![0, 1, 2, 3].includes(Number(feature.diffuseMode)) || typeof feature.diffuseMode !== 'number' ||
      ![0, 1, 2].includes(Number(feature.specularMode)) || typeof feature.specularMode !== 'number')) {
    throw Error(`${where}: unsupported spatial lighting modes`);
  }
  if (vertexLighting && (!lit || usesLight || feature.writesAlpha || usesDiscard || depthTestDisabled ||
      pointSize || pointCoord || shadowToOpacity || writesLightVertex || transmissionOutputs || skinDiffusion || feature.particleTrails))
    throw Error(`${where}: vertex_lighting requires opaque built-in triangle lighting without light(), LIGHT_VERTEX, or subsurface scattering`);
  if (vertexLighting && codegen.varyings.some(v => v.storage === 'vertex' && v.location >= 14))
    throw Error(`${where}: vertex_lighting reserves the last two varying locations`);
  return {cull, usesAlpha: feature.writesAlpha, view, lit, usesLight, vertex, vertexLighting, usesDiscard, depth, shadowToOpacity, stencil,
    environment: lit && !feature.ambientLightDisabled, fragmentModel, shadowIncompatible, shadowVertex, writesMatrices, writesLightVertex,
    passInputs: fragPassInputs, pointSize, pointCoord, wireframe, depthTestDisabled, fragmentDepth, depthPrepassAlpha, depthTestInverted, fogOverride, customFog, streamingLod, skinDiffusion, colorPolicy, premulFactor};
}

export function createShaderInspector(root: string, options?: ShaderToolOptions): (file: ShaderFile, expectedMode: ShaderMode) => CompiledShader {
  // Equal source in a different directory can resolve a different relative
  // include. `.shader` and `.gdshader` aliases in the same dir still share it.
  const bySource = new Map<string, SourceCompilation>();
  const schema = new Map(Object.entries(options?.globalSchema ?? {}).sort(([a], [b]) => a < b ? -1 : a > b ? 1 : 0));
  if (schema.size > 128) throw Error('project shader global schema exceeds 128 declarations');
  for (const [name, type] of schema) {
    if (!identifier.test(name) || !Object.hasOwn(shaderUniformWidths, type)) throw Error(`invalid project shader global declaration ${JSON.stringify(name)}`);
  }
  const schemaText = Array.from(schema, ([name, type]) => `${name} ${type}\n`).join('');
  const schemaDigest = createHash('sha256').update(schemaText, 'ascii').digest('hex');
  let executable: string | undefined;
  let project: ReturnType<typeof captureProjectDirectory> | undefined;
  return (file, expectedMode) => {
    project ??= captureProjectDirectory(root, 'shader inspection and compilation');
    if (project.root !== root) throw Error('shader inspection requires the canonical project root');
    project.recheck();
    if (!['.shader', '.gdshader'].includes(extname(file.path))) {
      throw Error(`${file.path}: expected a Godot .shader or .gdshader resource`);
    }
    executable ??= tool('domiro-godot-shader', options?.godotDirectory ?? binDirectory, root, file.path);
    const source = readProjectSource(root, file.path);
    const scope = source.source.includes('#') ? dirname(file.path) : '';
    const key = JSON.stringify([expectedMode, schemaDigest, source.digest, scope]);
    let compilation = bySource.get(key);
    if (!compilation || !dependenciesMatch(root, compilation.includes)) {
      const {stdout, includes} = compileShaderSource(executable, root, file, source, schemaText);
      const codegen = readCodegen(stdout, file.path, expectedMode, schema);
      const includeDigest = includes.length ? createHash('sha256').update(JSON.stringify(includes)).digest('hex') : undefined;
      compilation = {sourceDigest: source.digest, includes, includeDigest, codegen};
      bySource.set(key, compilation);
    }
    const {codegen} = compilation;
    const spatial = codegen.mode === 'spatial' ? validateSpatial(codegen, file.path) : undefined;
    const mesh = spatial ? spatialMeshChannels(codegen) : undefined;
    const result = {mode: codegen.mode, usesVertex: codegen.mode === 'spatial'
      ? codegen.flags.usesVertex === true || !!mesh?.color || !!spatial?.vertexLighting ||
        !!((spatial?.colorPolicy?.flags ?? 0) & 2) : !!codegen.stages.vertex?.trim(),
      ...(codegen.mode === 'spatial' && codegen.flags.writesPosition === true ? {writesPosition: true as const} : {}),
      ...(spatial?.fragmentModel ? {fragmentModel: true as const} : {}),
      ...(spatial?.environment ? {environmentLighting: true as const} : {}),
      ...(spatial?.vertexLighting ? {vertexLighting: true as const} : {}),
      ...(spatial?.shadowIncompatible ? {shadowIncompatible: true as const} : {}),
      ...(spatial?.shadowVertex ? {shadowVertex: true as const} : {}),
      ...(spatial?.writesLightVertex ? {writesLightVertex: true as const} : {}),
      ...(spatial && (spatial.pointSize || spatial.pointCoord) ? {pointBuiltins: true as const} : {}),
      ...(spatial?.usesAlpha ? {usesAlpha: true as const} : {}),
      ...(mesh?.mask ? {vertexChannels:mesh.mask} : {}),
      ...(spatial && readsSpatialInstanceCustom(codegen) ? {instanceCustom: true as const} : {}),
      ...(mesh?.color && !spatial?.vertex ? {colorPassthrough:true as const} : {}),
      ...(spatial?.shadowToOpacity ? {shadowToOpacity: true as const} : {}),
      ...(spatial?.wireframe ? {wireframe: true as const} : {}),
      ...(codegen.flags.particleTrails === true ? {particleTrails: true as const} : {}),
      ...(spatial?.skinDiffusion ? {skinDiffusion: true as const} : {}),
      ...(spatial?.depthTestDisabled ? {depthTestDisabled: true as const} : {}),
      ...(spatial?.fragmentDepth ? {fragmentDepth: true as const} : {}),
      ...(spatial?.depthPrepassAlpha ? {depthPrepassAlpha: true as const} : {}),
      ...(spatial?.depthTestInverted ? {depthTestInverted: true as const} : {}),
      ...(spatial?.colorPolicy ? {colorPolicy: spatial.colorPolicy} : {}),
      ...(spatial?.streamingLod ? {streamingLod: true as const} : {}),
      ...(spatial?.fogOverride ? {fogOverride: true as const} : {}),
      ...(spatial?.stencil ? {stencil: spatial.stencil} : {}),
      ...(codegen.mode === 'spatial' && codegen.textures.length ? {samplers: spatialSamplers(codegen, file.path)} : {}),
      ...(codegen.mode === 'canvas_item' && codegen.textures.length ? {screenSamplers: canvasScreenSamplers(codegen, file.path)} : {}),
      ...(codegen.mode === 'canvas_item' && codegen.flags.canvasBlend && codegen.flags.canvasBlend!=='mix'
        ? {canvasDestinationBlend: true as const} : {}),
      ...(codegen.mode === 'canvas_item' && codegen.textures.length && codegen.flags.canvasBlend === 'disabled' &&
          codegen.flags.canvasLighting === 'unshaded' && codegen.flags.canvasCustomLight === false
        ? {canvasPostProcess: true as const} : {}),
      uniforms: codegen.uniforms.map(uniform => ({...uniform, value: [...uniform.value]}))};
    project.recheck();
    origins.set(result, {root, path: file.path, compilation, recheckRoot: project.recheck});
    return result;
  };
}

const vkIncludes: Readonly<Record<string, string>> = {
  'effect_config.glsl': effectConfig,
  'scene_config.glsl': sceneConfig,
  'scene_coverage.glsl': sceneCoverage,
  'scene_material.glsl': sceneMaterial,
  'scene_local_lighting.glsl': sceneLocalLighting,
  'scene_surface.glsl': sceneSurface,
  'scene_opaque_surface.glsl': sceneOpaqueSurface,
  'local_shadow.glsl': localShadow,
  'shadow_receiver.glsl': shadowReceiver,
  'scene_clip.glsl': sceneClip,
  'godot_vertex_host.glsl': godotVertexHost,
  'temporal_scene.frag.glsl': temporalScene,
  'temporal_scene.vert.glsl': temporalVertex,
  'sky_environment_scene.glsl': skyEnvironmentScene,
  'sky_environment_oct.glsl': skyEnvironmentOct,
  'fog_grid.glsl': fogGrid,
  'fog_integrate.glsl': fogIntegrate,
};
const shadow = 'DOMIRO_DIRECTIONAL_SHADOW', temporal = 'DOMIRO_TEMPORAL_AA';
const localShadows = 'DOMIRO_LOCAL_SHADOWS';
const variants = [[], [shadow], [temporal], [shadow, temporal]];

type SpatialStageVaryings = { globals: string; banks: string; transfer: string };

// The pinned Mobile non-uniform scale flag keeps the basis for uniform scale.
const spatialModelNormal = `mat3 domiro_model_normal(mat3 basis) {
  vec3 s=vec3(length(basis[0]),length(basis[1]),length(basis[2]));
  float largest=max(s.x,max(s.y,s.z));
  return largest>0.0 && min(s.x,min(s.y,s.z))/largest<0.999
    ? transpose(inverse(basis)) : basis;
}\n`;

function spatialBuiltinState(source: string, gl: boolean, vertex: boolean, standaloneProjection = false) {
  const frame = gl ? 'godotFrame' : 'scene.viewportTime';
  const model = gl ? 'mat4(godotModel[0],godotModel[1],godotModel[2],godotModel[3])' : 'DOMIRO_SPATIAL_MODEL';
  const invView = vertex ? 'domiro_inv_view_matrix' : gl
    ? 'inverse(domiro_spatial_view())' : 'inverse(godotViewMatrix())';
  const view = vertex ? 'domiro_view_matrix' : gl ? 'domiro_spatial_view()' : 'godotViewMatrix()';
  const coord = gl ? `vec4(gl_FragCoord.x,${frame}.y-gl_FragCoord.y,gl_FragCoord.zw)` : 'gl_FragCoord';
  const uses = (name: string) => new RegExp(`\\bdomiro_${name}\\b`).test(source);
  const pairs = [
    ['time', 'float', `${frame}.z`], ['viewport_size', 'vec2', `${frame}.xy`],
    ['in_shadow_pass', 'bool', gl ? 'godotShadowPass' : 'DOMIRO_SPATIAL_SHADOW_PASS'],
    ['camera_position_world', 'vec3', `${invView}[3].xyz`], ['camera_direction_world', 'vec3', `${invView}[2].xyz`],
    ['camera_visible_layers', 'uint', gl ? 'godotCameraLayers.x' : 'scene.cameraLayers.x'],
    ['node_position_world', 'vec3', vertex ? 'domiro_model_matrix[3].xyz' : `${model}[3].xyz`],
    ['node_position_view', 'vec3', `(${view} * ${vertex ? 'domiro_model_matrix' : model})[3].xyz`],
    ...(vertex ? [['main_cam_inv_view_matrix', 'mat4', invView]] : [
      ['fragcoord', 'vec4', coord], ['screen_uv', 'vec2', `(${coord}).xy/${frame}.xy`],
      ['point_coord', 'vec2', 'gl_PointCoord'],
      ['model_matrix', 'mat4', model], ['model_normal_matrix', 'mat3', `domiro_model_normal(mat3(${model}))`],
      ...(standaloneProjection ? [['projection_matrix','mat4','godotProjectionMatrix()'],
        ['inv_projection_matrix','mat4','inverse(godotProjectionMatrix())']] : []),
    ]),
  ].filter(([name]) => uses(name));
  const camera = !vertex && gl && ['camera_position_world', 'camera_direction_world', 'node_position_view'].some(uses)
    ? `mat4 domiro_spatial_view() {
  vec3 r=authoredCamera[1].xyz,u=authoredCamera[2].xyz,b=-authoredCamera[3].xyz,eye=authoredCamera[0].xyz;
  return mat4(vec4(r.x,u.x,b.x,0),vec4(r.y,u.y,b.y,0),vec4(r.z,u.z,b.z,0),
              vec4(-dot(r,eye),-dot(u,eye),-dot(b,eye),1));
}\n` : '';
  return {
    declarations: camera + (!vertex && uses('model_normal_matrix') ? spatialModelNormal : '') +
      pairs.map(([name,type]) => `${type} domiro_${name};\n`).join(''),
    initialize: pairs.map(([name,, expr]) => `  domiro_${name} = ${expr};\n`).join(''),
  };
}

// Godot 4.8 Forward+: renderer_rd/shaders/forward_clustered/scene_forward_clustered_inc.glsl.
const normalRoughnessCompatibility = `vec4 domiro_normal_roughness_compatibility(vec4 raw) {
  float r = raw.a > 0.5 ? 1.0 - raw.a : raw.a;
  return vec4(normalize(raw.rgb * 2.0 - 1.0) * 0.5 + 0.5, r / (127.0 / 255.0));
}
`;
function spatialLibrary(codegen: ShaderCodegen, lighting: SpatialLighting, stage: SpatialStageVaryings, gl: boolean,
    opaqueSurface: boolean): string {
  const {view, lit, usesLight, cull} = lighting;
  const meshColor = spatialMeshChannels(codegen).color;
  const inputs = spatialBuiltinState([stage.globals, codegen.stages.fragment, codegen.stages.light].join('\n'),
    gl, false, lighting.depth && !view);
  const ownLightStorage = (source: string) => gl && codegen.varyings.some(v => v.storage === 'light')
    ? source.replace(/\bfrag_to_light\b/g, 'domiro_frag_to_light') : source;
  // The OpenGL renderer links multiple namespaced libraries in one translation unit.
  const lightHelpers = lit ? spatialLighting.replace(/^#(?:ifndef DOMIRO_GODOT_SPATIAL_LIGHTING_GLSL|define DOMIRO_GODOT_SPATIAL_LIGHTING_GLSL|endif)\s*$/gm, '') : '';
  const fragmentSource = `${stage.globals}\n${codegen.stages.fragment}`;
  const directInputs = `${fragmentSource}\n${codegen.stages.light}`;
  const usesRim = /\bdomiro_rim(?:_tint)?\b/.test(directInputs);
  const usesBacklight = /\bdomiro_backlight\b/.test(directInputs);
  const usesLightVertex = /\bdomiro_light_vertex\b/.test(directInputs);
  const lightingPosition = lighting.writesLightVertex ? ', domiro_light_vertex' : '';
  const visibility = `domiroSceneShadow(i${lightingPosition})`;
  const usesMap = /\bdomiro_normal_map\b/.test(fragmentSource);
  const usesAnisotropy = /\bdomiro_anisotropy\b/.test(fragmentSource);
  const bentMap = /\bdomiro_bent_normal_map\b/.test(fragmentSource);
  const radiance = /\bdomiro_radiance\b/.test(fragmentSource);
  const irradiance = /\bdomiro_irradiance\b/.test(fragmentSource);
  const ao = /\bdomiro_ao(?:_light_affect)?\b/.test(fragmentSource);
  const usesTransmission = !usesLight && /\bdomiro_sss_transmittance_color\b/.test(fragmentSource);
  const surfaceFrame = (usesMap || usesAnisotropy || (bentMap && lighting.environment))
    ? 'sceneSurfaceFrame(positionView, uv0, geometricNormal)'
    : 'mat3(vec3(0.0),vec3(0.0),geometricNormal)';
  const viewState = view ? `vec3 domiro_vertex, domiro_normal, domiro_view;
mat4 domiro_view_matrix, domiro_inv_view_matrix, domiro_projection_matrix, domiro_inv_projection_matrix;
` : '';
  const authoredLightState = usesLight ? `vec3 domiro_light, domiro_light_color, domiro_diffuse_light, domiro_specular_light;
float domiro_attenuation, domiro_specular_amount;
bool domiro_light_is_directional;
` : '';
  const lightFunction = usesLight ? `void domiro_godot_light_body() {
${ownLightStorage(codegen.stages.light)}
}
` : '';
  const entry = view ? 'domiro_godot_view_fragment(vec2 uv0, vec2 uv1, bool front, vec3 positionView, vec3 normalView, mat4 viewMatrix, mat4 projectionMatrix)'
    : 'domiro_godot_fragment(vec2 uv0, vec2 uv1, bool front)';
  const viewInit = view ? `
  domiro_vertex = positionView;
  domiro_normal = ${cull !== 'back' ? 'front ? normalize(normalView) : -normalize(normalView)' : 'normalize(normalView)'};
  domiro_view = -normalize(positionView);
  domiro_view_matrix = viewMatrix;
  domiro_inv_view_matrix = inverse(viewMatrix);
  domiro_projection_matrix = projectionMatrix;
  domiro_inv_projection_matrix = inverse(projectionMatrix);` : '';
  const lightIteration = usesLight ? `domiro_light = lightSample.xyz;
    domiro_light_color = domiro_godot_light_color(domiroSceneLightEnergy(i));
    domiro_attenuation = lightSample.w * ${visibility};
    domiro_light_is_directional = domiroSceneLightIsDirectional(i);
    domiro_specular_amount = domiro_godot_directional_specular_amount;
    domiro_godot_light_body();` :
    `domiro_godot_direct(surface, domiro_normal, domiro_view, lightSample.xyz,
      domiro_godot_light_color(domiroSceneLightEnergy(i)), lightSample.w * ${visibility}, lightSample.w,
      ${usesRim ? 'vec2(domiro_rim,domiro_rim_tint)' : 'vec2(0.0)'}, ${usesBacklight ? 'domiro_backlight' : 'vec3(0.0)'},
      ${codegen.flags.diffuseMode}, ${codegen.flags.specularMode}, domiro_diffuse_light, domiro_specular_light);`;
  const environment = lighting.environment && (!gl || radiance || irradiance || lighting.shadowToOpacity) ? `
  vec3 ambient = ${gl ? 'vec3(0.0)' : 'scene.ambient.rgb'};
  vec3 reflection = vec3(0.0), coatReflection = vec3(0.0);
  vec3 ambientNormal = ${bentMap ? 'sceneMappedNormal(mat3(tangentFrame[0],tangentFrame[1],domiro_normal),domiro_bent_normal_map.xy,1.0)' : 'domiro_normal'};
  float r = clamp(surface.roughness, 0.0, 1.0);
  float coatF = sceneCoatFresnel(dot(surface.geometricNormal,domiro_view),surface.coatAmount);
  bool roomReflection = false;
#ifdef DOMIRO_SKY_ENVIRONMENT
  roomReflection = domiroHasRoomReflection();
  if (scene.ambient.w != 0.0 || roomReflection) {
    if (scene.ambient.w != 0.0) {
      vec3 worldN = mat3(domiro_inv_view_matrix) * ambientNormal;
      ambient += abs(scene.ambient.w) * domiroSceneEnvironment(worldN,float(skyEnvironmentLayers-1));
    }
    vec3 indirectNormal = ambientNormal;
    if (surface.anisotropy != 0.0 && dot(surface.tangentFrame[0],surface.tangentFrame[0])>0.0) {
      vec3 axis = surface.anisotropy >= 0.0 ? surface.tangentFrame[1] : surface.tangentFrame[0];
      vec3 bent = cross(cross(axis,domiro_view),axis);
      if (dot(bent,bent)>0.0) indirectNormal = normalize(mix(indirectNormal,normalize(bent),
        abs(surface.anisotropy)*clamp(5.0*r,0.0,1.0)));
    }
    vec3 ref = mix(reflect(-domiro_view, indirectNormal), indirectNormal, r*r);
    float horizon = min(1.0 + dot(ref, ambientNormal), 1.0);
    reflection = horizon*horizon * domiroSceneReflection(mat3(domiro_inv_view_matrix)*ref,
      sqrt(r)*float(skyEnvironmentLayers-1),abs(scene.ambient.w));
    if (coatF > 0.0) {
      float width = sceneCoatAlpha(surface.coatRoughness);
      vec3 coatRef = mix(reflect(-domiro_view,surface.geometricNormal),surface.geometricNormal,width);
      coatReflection = coatF*domiroSceneReflection(mat3(domiro_inv_view_matrix)*coatRef,
        sqrt(width)*float(skyEnvironmentLayers-1),abs(scene.ambient.w));
    }
  }
#endif
  ${irradiance ? 'ambient = mix(ambient,domiro_irradiance.rgb,domiro_irradiance.a);' : ''}
  ${radiance ? 'reflection = mix(reflection,domiro_radiance.rgb,domiro_radiance.a);' : ''}
  ${ao ? 'ambient *= domiro_ao;' : ''}
  ${lighting.shadowToOpacity ? 'vec3 shadowAmbient = ambient;' : ''}
  ${codegen.flags.specularOcclusionDisabled === true ? '' : bentMap ? `float cosBent = max(dot(reflect(-domiro_view,domiro_normal),ambientNormal),0.0);
  float occlusion = clamp((domiro_ao - (1.0 - cosBent)) / max(r,1e-6),0.0,1.0);
  reflection *= mix(occlusion,cosBent*(1.0-domiro_ao),r);` :
    `float occlusion = clamp(dot(ambient,vec3(0.3,0.59,0.11))*8.0,0.0,1.0);
  if (!roomReflection) reflection *= max(occlusion,min((1.0-r)*surface.metallic*occlusion*10.0,1.0));`}
  rgb += (1.0-coatF)*(ambient*surface.albedo*(1.0-surface.metallic) +
    reflection*domiro_godot_environment_brdf(surface,clamp(dot(domiro_normal,domiro_view),0.0,1.0),${codegen.flags.diffuseMode})) + coatReflection;` : '';
  const packNormal = (normal: string) => opaqueSurface ? `
#ifdef DOMIRO_OPAQUE_SURFACE
  ${gl ? 'if (godotCaptureOpaqueSurface) ' : ''}godotOpaqueSurface = godotPackOpaqueSurface(${normal}, domiro_roughness);
#endif` : '';
  const geometricView = `mat3(godotViewMatrix()) * normal${cull !== 'back' ? ' * (front ? 1.0 : -1.0)' : ''}`;
  const unshadedNormal = usesMap
    ? `sceneMappedNormal(sceneSurfaceFrame(${view ? 'positionView, uv0, normalize(domiro_normal)' : `authoredViewPosition, uv0, normalize(${geometricView})`}), domiro_normal_map.xy, domiro_normal_map_depth)`
    : view ? 'domiro_normal' : geometricView;
  const fogged = (rgb: string) => lighting.customFog ? `mix(${rgb},domiro_fog.rgb,domiro_fog.a)` : rgb;
  const usesFog = /\bdomiro_fog\b/.test(fragmentSource);
  const output = lit ? `
  vec3 geometricNormal = normalize(domiro_normal);
  mat3 tangentFrame = ${surfaceFrame};
  ${usesMap ? 'domiro_normal = sceneMappedNormal(tangentFrame,domiro_normal_map.xy,domiro_normal_map_depth);' : ''}
  ${packNormal('domiro_normal')}
  ${lighting.writesLightVertex ? 'domiro_view = length(domiro_light_vertex) > 0.0 ? -normalize(domiro_light_vertex) : vec3(0.0);' : ''}
  DomiroGodotSurface surface = DomiroGodotSurface(domiro_albedo, domiro_emission, domiro_alpha,
    domiro_roughness, domiro_metallic, domiro_specular, geometricNormal,
    ${usesAnisotropy ? 'sceneAnisotropyFrame(tangentFrame,domiro_anisotropy_flow,domiro_normal)' : 'tangentFrame'},
    clamp(domiro_anisotropy,-1.0,1.0), clamp(domiro_clearcoat,0.0,1.0), domiro_clearcoat_roughness);
  ${lighting.vertexLighting ? `float visibility = 1.0;
#ifdef DOMIRO_DIRECTIONAL_SHADOW
  if (godotVertexDiffuse.a > 0.0 || godotVertexSpecular.a > 0.0) visibility = directional_shadow_visibility();
#endif
  vec3 domiro_diffuse_light = godotVertexDiffuse.rgb * mix(1.0,visibility,godotVertexDiffuse.a);
  vec3 domiro_specular_light = godotVertexSpecular.rgb * mix(1.0,visibility,godotVertexSpecular.a) * domiro_godot_surface_f0(surface);` :
    usesLight ? 'domiro_diffuse_light = domiro_specular_light = vec3(0.0);' : 'vec3 domiro_diffuse_light = vec3(0.0), domiro_specular_light = vec3(0.0);'}
  ${usesTransmission ? 'vec4 transmission = vec4(domiro_sss_transmittance_color.rgb, domiro_sss_transmittance_color.a * domiro_sss_strength);' : ''}
  ${lighting.shadowToOpacity ? 'float shadowAlpha = surface.alpha;' : ''}
  ${lighting.vertexLighting ? '' : `for (int i = 0; i < domiroSceneLightCount(); ++i) {
    vec4 lightSample = domiroSceneLightSample(i${lightingPosition});
    ${lighting.shadowToOpacity ? `float attenuation = lightSample.w * domiroSceneShadow(i);
    if (domiroSceneLightIsDirectional(i) || attenuation > 0.00006103515625)
      shadowAlpha = min(shadowAlpha, clamp(1.0 - attenuation, 0.0, 1.0));` : ''}
    ${lightIteration}
    ${usesTransmission ? `if (transmission.a > 0.0 && domiro_sss_transmittance_depth > 0.0) {
      domiro_diffuse_light += sceneSurfaceTransmission(transmission,domiro_sss_transmittance_depth,
        domiro_sss_transmittance_boost,domiroSceneShadowSeparation(i${lightingPosition}),lightSample.w,
        dot(domiro_normal,lightSample.xyz),domiroSceneLightEnergy(i));
    }` : ''}
  }`}
  ${ao ? `float directAO = mix(1.0,domiro_ao,domiro_ao_light_affect);
  domiro_diffuse_light *= directAO;
  domiro_specular_light *= directAO;` : ''}
  vec3 rgb = domiro_godot_finish(surface, domiro_diffuse_light, domiro_specular_light);${environment}
  ${lighting.skinDiffusion&&!gl ? `#ifdef DOMIRO_SKIN_DIFFUSION
  godotOpaqueSurface = vec4(domiro_diffuse_light * surface.albedo * (1.0-surface.metallic),
    domiro_sss_strength > 0.0 ? -min(domiro_sss_strength,1.0) : 0.0);
#endif` : ''}
  return vec4(${fogged(lighting.premulFactor ? 'rgb * domiro_premul_alpha_factor' : 'rgb')}, ${!lighting.shadowToOpacity ? 'surface.alpha' : lighting.environment
    ? 'min(shadowAlpha, clamp(length(shadowAmbient * surface.albedo * (1.0-coatF)), 0.0, 1.0))' : '0.0'});` :
    `${packNormal(unshadedNormal)}\n  return vec4(${fogged(lighting.premulFactor ? 'domiro_albedo * domiro_premul_alpha_factor' : 'domiro_albedo')}, domiro_alpha);`; // Godot unshaded outputs ALBEDO, not EMISSION.
  const samplerCompatibility = codegen.textures.some(t => t.hint === 'hint_normal_roughness_texture')
    ? normalRoughnessCompatibility : '';
  const coverage = spatialCoverageCode(lighting.colorPolicy?.flags ?? 0, gl);
  return `${samplerCompatibility}${coverage.declarations}vec3 domiro_albedo, domiro_emission;
vec2 domiro_uv, domiro_uv2;
${lighting.vertexLighting && !gl ? 'layout(location=14) in vec4 godotVertexDiffuse;\nlayout(location=15) in vec4 godotVertexSpecular;' : ''}
${meshColor ? `${gl ? '' : 'layout(location=7) in vec4 godotColor;'} vec4 domiro_color;` : ''}
float domiro_alpha, domiro_roughness, domiro_metallic, domiro_specular;
${lighting.streamingLod ? `float domiro_streaming_lod;
${gl ? '' : 'layout(early_fragment_tests) in;\nlayout(set=0,binding=10,std430) buffer DomiroStreamingFeedback { uint domiro_feedback; };'}` : ''}
${lighting.fragmentDepth ? 'float domiro_depth;\n' : ''}${usesRim ? 'float domiro_rim, domiro_rim_tint;' : ''}
${lighting.premulFactor ? 'float domiro_premul_alpha_factor;' : ''}
${usesBacklight ? 'vec3 domiro_backlight;' : ''}
${usesLightVertex ? 'vec3 domiro_light_vertex;' : ''}
vec3 domiro_normal_map;
${bentMap ? 'vec3 domiro_bent_normal_map;' : ''}
${ao || bentMap ? 'float domiro_ao, domiro_ao_light_affect;' : ''}
${radiance ? 'vec4 domiro_radiance;' : ''}
${irradiance ? 'vec4 domiro_irradiance;' : ''}
${usesFog ? 'vec4 domiro_fog;' : ''}
vec2 domiro_anisotropy_flow;
float domiro_normal_map_depth, domiro_anisotropy, domiro_clearcoat, domiro_clearcoat_roughness;
vec4 domiro_sss_transmittance_color;
float domiro_sss_strength, domiro_sss_transmittance_depth, domiro_sss_transmittance_boost;
bool domiro_front_facing;
${viewState}${authoredLightState}${lightHelpers}
${inputs.declarations}${ownLightStorage(stage.globals)}
void domiro_godot_fragment_body() {
${ownLightStorage(codegen.stages.fragment)}
}
${lightFunction}vec4 ${entry} {
  domiro_albedo = vec3(1.0);
  domiro_emission = vec3(0.0);
  domiro_uv = uv0;
  domiro_uv2 = uv1;
  ${meshColor ? 'domiro_color = godotColor;' : ''}
  domiro_alpha = 1.0;
  ${coverage.initialize}
  ${lighting.premulFactor ? 'domiro_premul_alpha_factor = 1.0;' : ''}
  domiro_roughness = 1.0;
  domiro_metallic = 0.0;
  domiro_specular = 0.5;
  domiro_normal_map = vec3(0.5);
  ${bentMap ? 'domiro_bent_normal_map = vec3(0.5);' : ''}
  ${ao || bentMap ? 'domiro_ao = 1.0; domiro_ao_light_affect = 0.0;' : ''}
  ${radiance ? 'domiro_radiance = vec4(0.0);' : ''}
  ${irradiance ? 'domiro_irradiance = vec4(0.0);' : ''}
  ${usesFog ? 'domiro_fog = vec4(0.0);' : ''}
  domiro_normal_map_depth = 1.0;
  domiro_anisotropy = domiro_clearcoat = domiro_clearcoat_roughness = 0.0;
  domiro_sss_transmittance_color = vec4(0.0,0.0,0.0,1.0);
  domiro_sss_strength = domiro_sss_transmittance_depth = domiro_sss_transmittance_boost = 0.0;
  domiro_anisotropy_flow = vec2(1.0,0.0);
  domiro_front_facing = front;${viewInit}${stage.transfer ? `\n  ${stage.transfer}` : ''}
${inputs.initialize.trimEnd()}
  ${usesRim ? 'domiro_rim = domiro_rim_tint = 0.0;' : ''}
  ${usesBacklight ? 'domiro_backlight = vec3(0.0);' : ''}
  ${usesLightVertex ? 'domiro_light_vertex = positionView;' : ''}
  ${lighting.streamingLod ? 'domiro_streaming_lod = 32.0;' : ''}
${lighting.fragmentDepth ? '  domiro_depth = uintBitsToFloat(0x7fc00000u);\n' : ''}  domiro_godot_fragment_body();
  ${coverage.derivatives}${coverage.evaluate}
${lighting.streamingLod ? (gl ? '  godotSubmitStreamingLod(domiro_streaming_lod);' : `  float domiro_lod = isnan(domiro_streaming_lod) ? 12.0 : clamp(domiro_streaming_lod,-32.0,32.0);
  if (!gl_HelperInvocation) atomicMax(domiro_feedback,~floatBitsToUint(exp2(2.0*(domiro_lod-12.0))));`) : ''}
${lighting.fragmentDepth ? `  // An ordered range check also rejects NaN (including unassigned DEPTH) and infinities.
  if (!(domiro_depth >= 0.0 && domiro_depth <= 1.0)) discard;
  gl_FragDepth = domiro_depth;
` : ''}  ${output}
}
`;
}

// Vulkan preserves Godot's typed, explicitly located interface. A WGL program
// links many authored materials, so its raster interface is a bounded shared
// bank; the per-library variables below are prefixed by the runtime linker.
function spatialVaryingStage(codegen: ShaderCodegen, vertex: boolean, gl: boolean, where: string): SpatialStageVaryings {
  let globals = codegen.globals[vertex ? 'vertex' : 'fragment'] ?? '';
  const io = vertex ? 'out' : 'in';
  const banks: string[] = [], transfer: string[] = [];
  let smoothSlot = 0, flatSlot = 0;
  for (const {name, symbol, type, storage, location, interpolation} of codegen.varyings) {
    if (storage !== 'vertex') continue;
    const flat = interpolation === 'flat';
    const declaration = new RegExp(`^([ \\t]*layout\\(location=${location}\\)[ \\t]+${flat ? 'flat[ \\t]+' : ''}${io}[ \\t]+)((?:lowp |mediump |highp )?${type}[ \\t]+${symbol}[ \\t]*;)[ \\t]*$`, 'm');
    if (!declaration.test(globals)) throw Error(`${where}: inconsistent Godot ${io} interface for spatial varying ${name}`);
    if (!gl) {
      if (vertex) globals = globals.replace(declaration, '#ifdef DOMIRO_SHADOW_CAPTURE\n$2\n#else\n$1$2\n#endif');
      continue;
    }
    globals = globals.replace(declaration, '$2');
    const swizzle = /[234]$/.test(type) ? '.xyzw'.slice(0, Number(type.at(-1)) + 1) : '.x';
    const bank = flat ? `godotFlat${flatSlot++}` : `godotSmooth${smoothSlot++}`;
    const floating = type === 'float' || type.startsWith('vec');
    const from = !flat ? `${bank}${swizzle}` :
      floating ? `uintBitsToFloat(${bank}${swizzle})` : `${type}(${bank}${swizzle})`;
    const asUInt = !flat || type.startsWith('u') ? symbol :
      floating ? `floatBitsToUint(${symbol})` :
        `${swizzle.length === 2 ? 'uint' : `uvec${swizzle.length - 1}`}(${symbol})`;
    const padding = `, ${flat ? '0u' : '0'}`.repeat(5 - swizzle.length);
    const bankType = flat ? 'uvec4' : 'vec4';
    banks.push(`${flat ? 'flat ' : ''}${io} ${bankType} ${bank};`);
    transfer.push(vertex ? `${bank} = ${bankType}(${asUInt}${padding});` : `${symbol} = ${from};`);
  }
  return {globals, banks: banks.join('\n'), transfer: transfer.join('\n  ')};
}

function spatialVertexLibrary(codegen: ShaderCodegen, stage: SpatialStageVaryings, gl: boolean, trail = false): string {
  const inputs = spatialBuiltinState(`${stage.globals}\n${codegen.stages.vertex}`, gl, true);
  const pointSize = /\bdomiro_point_size\b/.test(`${stage.globals}\n${codegen.stages.vertex}`);
  const mesh = spatialMeshChannels(codegen);
  const channels = meshInputs(mesh.mask);
  const custom = readsSpatialInstanceCustom(codegen);
  const vertexLighting = codegen.flags.vertexLighting === true;
  const lightBody = !vertexLighting ? '' : `
#ifdef DOMIRO_VERTEX_LIGHT_COLOR
#define DOMIRO_VERTEX_LIGHT_COUNT ${gl ? 'lightCount' : 'scene.controls.x'}
#define DOMIRO_VERTEX_LIGHT_ENERGY ${gl ? 'lightEnergy' : 'scene.lightEnergy'}
#define DOMIRO_VERTEX_LIGHT_DIRECTION ${gl ? 'lightDirection' : 'scene.lightDirection'}
#define DOMIRO_VERTEX_LIGHT_RANGE ${gl ? 'lightPositionRange' : 'scene.lightPositionRange'}
#define DOMIRO_VERTEX_LIGHT_SHAPE ${gl ? 'lightShape' : 'scene.lightShape'}
${vertexLightingKernel}
#undef DOMIRO_VERTEX_LIGHT_COUNT
#undef DOMIRO_VERTEX_LIGHT_ENERGY
#undef DOMIRO_VERTEX_LIGHT_DIRECTION
#undef DOMIRO_VERTEX_LIGHT_RANGE
#undef DOMIRO_VERTEX_LIGHT_SHAPE
void domiro_godot_vertex_light(vec3 p, vec3 worldNormal, out vec4 diffuse, out vec4 specular) {
  mat3 basis = mat3(domiro_view_matrix);
  vec3 n = basis*worldNormal;
  float normalLength=length(n);
  domiro_vertex_lights(p,normalLength>0.0?n/normalLength:vec3(0.0),basis,domiro_roughness,
    ${codegen.flags.diffuseMode === 2},${codegen.flags.specularMode !== 1},diffuse,specular);
}
#endif`;
  return `vec3 domiro_vertex, domiro_normal;
vec2 domiro_uv, domiro_uv2;
vec4 domiro_position;
${vertexLighting ? 'float domiro_roughness;' : ''}
${gl || trail ? '' : meshInputDeclarations(mesh.mask)}
${mesh.color && !gl ? 'layout(location=7) out vec4 godotColor;' : ''}
${channels.map(({name,type})=>`${type} ${name};`).join('\n')}
${custom ? 'vec4 domiro_instance_custom;' : ''}
${pointSize ? 'float domiro_point_size;' : ''}
mat4 domiro_model_matrix, domiro_view_matrix, domiro_projection_matrix, domiro_modelview_matrix;
mat4 domiro_inv_view_matrix, domiro_inv_projection_matrix;
mat3 domiro_model_normal_matrix, domiro_modelview_normal_matrix;
${spatialModelNormal}${inputs.declarations}${stage.globals}
void domiro_godot_vertex(inout vec3 vertex, inout vec3 normal, inout vec2 uv, inout vec2 uv2,
    mat4 modelMatrix, mat4 viewMatrix, mat4 projectionMatrix, out vec4 position, out bool writesPosition) {
  domiro_vertex = vertex;
  domiro_normal = normal;
  domiro_uv = uv;
  domiro_uv2 = uv2;
  domiro_position = vec4(1.0);
  ${vertexLighting ? 'domiro_roughness = 1.0;' : ''}
  ${custom ? `domiro_instance_custom = ${gl ? 'godotInstanceCustom' : 'draw.instanceCustom'};` : ''}
  ${channels.map(({name,attribute})=>`${name} = ${trail ? 'trailColor' : attribute};`).join('\n  ')}
  ${pointSize ? 'domiro_point_size = 1.0;' : ''}
  domiro_model_matrix = modelMatrix;
  domiro_view_matrix = viewMatrix;
  domiro_projection_matrix = projectionMatrix;
  domiro_modelview_matrix = viewMatrix * modelMatrix;
  domiro_inv_view_matrix = inverse(viewMatrix);
  domiro_inv_projection_matrix = inverse(projectionMatrix);
  domiro_model_normal_matrix = domiro_model_normal(mat3(modelMatrix));
  domiro_modelview_normal_matrix = mat3(viewMatrix) * domiro_model_normal_matrix;
${inputs.initialize.trimEnd()}
  ${codegen.stages.vertex ?? ''}${stage.transfer ? `\n  ${stage.transfer}` : ''}
  ${mesh.color ? 'godotColor = domiro_color;' : ''}
  vertex = domiro_vertex;
  normal = domiro_normal;
  uv = domiro_uv;
  uv2 = domiro_uv2;
  position = domiro_position;
  writesPosition = ${codegen.flags.writesPosition === true ? 'true' : 'false'};
}
${lightBody}
`;
}

const spatialWrapper = (captureOpaqueSurface: boolean, roomReflections = false, captureSampleOwners = false): ShaderModeWrapper => ({
  stages: ['vertex', 'fragment', 'light'],
  // Upstream may emit shared helper declarations in both globals blocks.
  globals: ['vertex', 'fragment'],
  textures: true,
  resource(codegen, where) {
    const lighting = validateSpatial(codegen, where);
    const {cull, usesAlpha, view, lit, environment} = lighting;
    const flags = lighting.colorPolicy?.flags ?? 0;
    const hash = (flags & 2) !== 0;
    const cutout = (flags & 3) !== 0;
    const coverageSamples = lighting.colorPolicy?.samples ?? 0;
    const usesDiscard = lighting.usesDiscard || (cutout && !coverageSamples);
    const blend = lighting.colorPolicy?.blend ?? 'blend_mix';
    const blendDefines = blend === 'blend_mix' && !coverageSamples ? [] : ['DOMIRO_GODOT_BLEND_STRAIGHT'];
    if (blend === 'blend_mul' || blend === 'blend_premul_alpha') blendDefines.push('DOMIRO_GODOT_BLEND_ZERO_VISIBLE');
    const environmentDefines = ['DOMIRO_SKY_ENVIRONMENT', ...(roomReflections ? ['DOMIRO_ROOM_REFLECTION'] : [])];
    const mesh = spatialMeshChannels(codegen);
    const custom = readsSpatialInstanceCustom(codegen);
    const vertex = lighting.vertex || mesh.color || lighting.vertexLighting || hash;
    const modelDefine = lighting.fragmentModel ? ['DOMIRO_GODOT_FRAGMENT_MODEL'] : [];
    const fragmentGL = spatialVaryingStage(codegen, false, true, where);
    const producer = (captureOpaqueSurface || lighting.skinDiffusion) && (!usesAlpha || cutout && !coverageSamples) &&
      !lighting.depthTestDisabled && blend === 'blend_mix' && !coverageSamples &&
      !spatialSamplers(codegen, where).some(s => ['screen', 'depth', 'normal_roughness'].includes(s.color));
    const gl = spatialLibrary(codegen, lighting, fragmentGL, true, producer);
    const fragmentVK = spatialLibrary(codegen, lighting, spatialVaryingStage(codegen, false, false, where), false, producer);
    const samplerDeclarations = codegen.textures.map(({alias}) => `uniform sampler2D ${alias};\n`).join('');
    const vkSamplers = codegen.textures.map(({alias}, slot) =>
      `layout(set=0, binding=${5 + slot}) uniform sampler2D ${alias};\n`).join('');
    if (codegen.flags.particleTrails === true) {
      const stage = spatialVaryingStage(codegen,true,false,where);
      const defines = ['DOMIRO_GODOT_SHADER', ...(view ? ['DOMIRO_GODOT_SPATIAL_VIEW1'] : [])];
      return {meta:{cull,alpha:String(Number(usesAlpha)),particle_trails:'1',
        ...(lighting.usesDiscard ? {discard:'1'} : {}),
        ...(codegen.flags.usesTime === true ? {uses_time:'1'} : {})},
      stages:[
        {backend:'vk',name:'trail_vertex',variant:0,kind:'vert',source:particleTrailVertex},
        {backend:'vk',name:'trail_fragment',variant:0,kind:'frag',source:sceneFragment,defines},
        {backend:'vk',name:'trail_fragment',variant:1,kind:'frag',source:sceneFragment,defines:[...defines,'DOMIRO_TRANSLUCENT_FOG']},
      ],includes:{...vkIncludes,
        'godot_fragment.glsl':vkSamplers+spatialLibrary(codegen,lighting,spatialVaryingStage(codegen,false,false,where),false,false),
        'godot_vertex.glsl':stage.banks+'\n'+spatialVertexLibrary(codegen,stage,false,true)}};
    }
    const hostDeclarations = lit ? `int domiroSceneLightCount();
vec4 domiroSceneLightSample(int i);
bool domiroSceneLightIsDirectional(int i);
vec3 domiroSceneLightEnergy(int i);
float domiroSceneShadow(int i);
float domiroSceneShadowSeparation(int i);
vec4 domiroSceneLightSample(int i,vec3 positionView);
float domiroSceneShadow(int i,vec3 positionView);
float domiroSceneShadowSeparation(int i,vec3 positionView);
` : '';
    const mainCall = view
      ? 'domiro_godot_view_fragment(vec2(0), vec2(0), gl_FrontFacing, vec3(0,0,-1), vec3(0,0,1), mat4(1), mat4(1))'
      : 'domiro_godot_fragment(vec2(0), vec2(0), gl_FrontFacing)';
    const stages: StageSource[] = [...(lighting.shadowToOpacity ? [] : [{
      backend: 'gl', name: 'fragment', variant: 0, kind: 'frag', source: gl,
      validationSource: `#version 330 core
${lighting.streamingLod ? `#extension GL_ARB_shader_image_load_store : require
layout(early_fragment_tests) in;
layout(r32ui) uniform uimageBuffer godotStreamingWords;
uniform int godotStreamingRow;
void godotSubmitStreamingLod(float lod) {
  lod = isnan(lod) ? 12.0 : clamp(lod,-32.0,32.0);
  if (godotStreamingRow >= 0)
    imageAtomicMax(godotStreamingWords,godotStreamingRow,~floatBitsToUint(exp2(2.0*(lod-12.0))));
}` : ''}
${producer ? `#define DOMIRO_OPAQUE_SURFACE
layout(location=2) out vec4 godotOpaqueSurface;
uniform bool godotCaptureOpaqueSurface;
in vec3 normal, authoredViewPosition;
mat4 godotViewMatrix() { return mat4(1); }
${sceneOpaqueSurface}` : ''}
${shaderUniformGL}
uniform vec4 godotFrame, godotModel[4], authoredCamera[5];
uniform uvec4 godotCameraLayers;
${spatialShadowPass.test(gl) ? 'uniform bool godotShadowPass;\n' : ''}${lighting.depth && !view ? 'mat4 godotProjectionMatrix();' : ''}
${fragmentGL.banks}
${lighting.vertexLighting ? 'in vec4 godotVertexDiffuse, godotVertexSpecular;' : ''}
${mesh.color ? 'in vec4 godotColor;' : ''}
out vec4 color;
${hash ? 'in vec3 godotAlphaHashPosition;' : ''}
${samplerDeclarations}${hostDeclarations}${lit || producer ? sceneSurface : ''}${gl}
void main() { color = ${mainCall}; }
`,
    } as StageSource]), ...variants.map((defines, variant): StageSource => ({
      backend: 'vk', name: 'fragment', variant, kind: 'frag', source: sceneFragment,
      defines: ['DOMIRO_GODOT_SHADER', ...modelDefine, ...blendDefines, ...(view ? ['DOMIRO_GODOT_SPATIAL_VIEW1'] : []), ...defines],
    }))];
    if (lit) stages.push(...variants.map((defines, variant): StageSource => ({
      backend:'vk', name:'fragment', variant:variant+8, kind:'frag', source:sceneFragment,
      defines:['DOMIRO_GODOT_SHADER',...modelDefine,...blendDefines,'DOMIRO_GODOT_SPATIAL_VIEW1',localShadows,...defines],
    })));
    if (environment) stages.push(...variants.map((defines, variant): StageSource => ({
      backend: 'vk', name: 'fragment', variant: variant + 4, kind: 'frag', source: sceneFragment,
      defines: ['DOMIRO_GODOT_SHADER', ...modelDefine, ...blendDefines, 'DOMIRO_GODOT_SPATIAL_VIEW1', ...environmentDefines, ...defines],
    })));
    if (environment) stages.push(...variants.map((defines, variant): StageSource => ({
      backend:'vk', name:'fragment', variant:variant+12, kind:'frag', source:sceneFragment,
      defines:['DOMIRO_GODOT_SHADER',...modelDefine,...blendDefines,'DOMIRO_GODOT_SPATIAL_VIEW1',...environmentDefines,localShadows,...defines],
    })));
    if (producer) for (const row of [...stages]) {
      if (row.backend === 'vk' && row.name === 'fragment' && (row.variant & 2) === 0) {
        stages.push({...row, name: 'opaque_surface', defines: [...(row.defines ?? []), 'DOMIRO_OPAQUE_SURFACE']});
        if (lighting.skinDiffusion) stages.push({...row, name:'skin_diffusion',
          defines:[...(row.defines ?? []),'DOMIRO_OPAQUE_SURFACE','DOMIRO_SKIN_DIFFUSION']});
      }
    }
    if ((usesAlpha && !lighting.shadowToOpacity) || usesDiscard || lighting.fragmentDepth) stages.push({backend: 'vk', name: 'pick_fragment', variant: 0, kind: 'frag', source: scenePickFragment,
      defines: ['DOMIRO_GODOT_SHADER', ...modelDefine]});
    if (lighting.depthPrepassAlpha) stages.push({backend:'vk', name:'alpha_depth_fragment', variant:0, kind:'frag',
      source:scenePickFragment, defines:['DOMIRO_GODOT_SHADER','DOMIRO_ALPHA_DEPTH_PREPASS',...modelDefine]});
    if ((usesAlpha || lighting.depthTestDisabled) && !lighting.shadowToOpacity && !lighting.fogOverride) stages.push(...[[], [shadow]].map((defines, variant): StageSource => ({
      backend: 'vk', name: 'fog_fragment', variant, kind: 'frag', source: sceneFragment,
      defines: ['DOMIRO_GODOT_SHADER', ...modelDefine, 'DOMIRO_TRANSLUCENT_FOG', ...defines],
    })));
    if ((usesAlpha || lighting.depthTestDisabled) && lit && !lighting.shadowToOpacity && !lighting.fogOverride) stages.push(...[[],[shadow]].map((defines, variant): StageSource => ({
      backend:'vk', name:'fog_fragment', variant:variant+8, kind:'frag', source:sceneFragment,
      defines:['DOMIRO_GODOT_SHADER',...modelDefine,'DOMIRO_GODOT_SPATIAL_VIEW1','DOMIRO_TRANSLUCENT_FOG',localShadows,...defines],
    })));
    // Particle model matrices are supplied per GPU instance, not per draw.
    if (lighting.fragmentModel && !vertex && !lighting.shadowToOpacity && !lighting.depthTestDisabled && !lighting.fragmentDepth && !lighting.colorPolicy) {
      const defines = ['DOMIRO_GODOT_SHADER', 'DOMIRO_PARTICLE_FRAGMENT_MODEL', ...(view ? ['DOMIRO_GODOT_SPATIAL_VIEW1'] : [])];
      stages.push({backend: 'vk', name: 'particle_fragment', variant: 0, kind: 'frag', source: sceneFragment, defines});
      if (environment) stages.push({backend: 'vk', name: 'particle_fragment', variant: 4, kind: 'frag',
        source: sceneFragment, defines: [...defines, 'DOMIRO_SKY_ENVIRONMENT']});
      if (usesAlpha && !lighting.fogOverride) stages.push({backend: 'vk', name: 'particle_fog_fragment', variant: 0, kind: 'frag',
        source: sceneFragment, defines: [...defines, 'DOMIRO_TRANSLUCENT_FOG']});
    }
    if (usesDiscard) stages.push(
      {backend: 'vk', name: 'shadow_vertex', variant: 0, kind: 'vert', source: shadowCutoutVertex,
        defines: [...(vertex ? ['DOMIRO_GODOT_VERTEX'] : []), ...(hash ? ['DOMIRO_ALPHA_HASH'] : [])]},
      {backend: 'vk', name: 'shadow_fragment', variant: 0, kind: 'frag', source: shadowCutoutFragment, defines: modelDefine});
    if (usesDiscard || (vertex && !lighting.writesMatrices && codegen.flags.writesPosition !== true)) stages.push(
      {backend:'vk', name:'shadow_vertex', variant:1, kind:'vert', source:shadowCutoutVertex,
        defines:['DOMIRO_LOCAL_SHADOW_DEPTH', ...(vertex?['DOMIRO_GODOT_VERTEX']:[]), ...(hash ? ['DOMIRO_ALPHA_HASH'] : [])]});
    const includes: Record<string, string> = {...vkIncludes, 'godot_fragment.glsl': vkSamplers + fragmentVK};
    if (vertex) {
      const vertexDefines = ['DOMIRO_GODOT_VERTEX', ...(lighting.writesMatrices ? ['DOMIRO_GODOT_MATRIX_WRITES'] : []),
        ...(lighting.pointSize ? ['DOMIRO_GODOT_POINT_SIZE'] : []), ...(hash ? ['DOMIRO_ALPHA_HASH'] : [])];
      const vertexGL = spatialVaryingStage(codegen, true, true, where);
      const source = spatialVertexLibrary(codegen, vertexGL, true);
      includes['godot_vertex.glsl'] = spatialVertexLibrary(codegen, spatialVaryingStage(codegen, true, false, where), false);
      stages.push({backend: 'gl', name: 'vertex', variant: 0, kind: 'vert', source,
        validationSource: `#version 330 core
${shaderUniformGL}
uniform vec4 godotFrame;
uniform uvec4 godotCameraLayers;
${custom ? 'uniform vec4 godotInstanceCustom;' : ''}
${lighting.shadowVertex ? 'uniform bool godotShadowPass;\n' : ''}${vertexGL.banks}
${meshInputDeclarations(mesh.mask)}
${mesh.color ? 'out vec4 godotColor;' : ''}
${lighting.vertexLighting ? '#define DOMIRO_VERTEX_LIGHT_COLOR\nuniform int lightCount;\nuniform vec4 lightDirection[8], lightEnergy[8], lightPositionRange[8], lightShape[8];\nout vec4 godotVertexDiffuse, godotVertexSpecular;' : ''}
${source}
void main() {
  vec3 p = vec3(0), n = vec3(0,0,1);
  vec2 uv = vec2(0), uv2 = vec2(0);
  vec4 position;
  bool writesPosition;
  domiro_godot_vertex(p,n,uv,uv2,mat4(1),mat4(1),mat4(1),position,writesPosition);
  ${lighting.vertexLighting ? 'domiro_godot_vertex_light(p,n,godotVertexDiffuse,godotVertexSpecular);' : ''}
  gl_Position = writesPosition ? position : vec4(p,1);
}
`},
      ...variants.map((defines, variant): StageSource => ({
        backend: 'vk', name: 'vertex', variant, kind: 'vert', source: sceneVertex,
        defines: [...vertexDefines, ...(lighting.vertexLighting ? ['DOMIRO_VERTEX_LIGHT_COLOR'] : []), ...defines],
      })),
      {backend: 'vk', name: 'pick_vertex', variant: 0, kind: 'vert', source: scenePickVertex, defines: vertexDefines});
      if (codegen.flags.writesPosition !== true) stages.push(
        {backend: 'vk', name: 'vertex', variant: 4, kind: 'vert', source: shadowCaptureVertex});
    }
    if (captureSampleOwners) for (const row of [...stages]) {
      if (row.backend !== 'vk' || (row.name === 'vertex' ? row.variant > 1 :
        row.name !== 'fragment' || (row.variant & 2) !== 0)) continue;
      stages.push({...row, name: row.name === 'vertex' ? 'owner_vertex' : 'owner_fragment',
        defines: [...(row.defines ?? []), 'DOMIRO_MSAA_OWNERS']});
    }
    return {meta: {cull, alpha: String(Number(usesAlpha)), ...(view ? {spatial_abi: 'view1'} : {}),
      ...(captureSampleOwners ? {sample_owners: '1'} : {}),
      ...(lighting.vertexLighting ? {vertex_lighting: '1'} : {}),
      ...(producer ? {opaque_surface: '1'} : {}),
      ...(lighting.skinDiffusion ? {skin_diffusion: '1'} : {}),
      ...(lighting.shadowToOpacity ? {shadow_to_opacity: '1'} : {}),
      ...(lighting.stencil ? {stencil_op: lighting.stencil.op, stencil_ref: String(lighting.stencil.ref),
        ...(lighting.stencil.op === 'read' ? {stencil_compare: lighting.stencil.compare} : {})} : {}),
      ...(environment ? {sky_environment: '1'} : {}),
      ...(environment && roomReflections ? {room_reflection: '1'} : {}),
      ...(lighting.wireframe ? {wireframe: '1'} : {}),
      ...(lighting.depthTestDisabled ? {depth_test_disabled: '1'} : {}),
      ...(lighting.fragmentDepth ? {fragment_depth: '1'} : {}),
      ...(lighting.colorPolicy ? {spatial_blend: blend, spatial_coverage: String(lighting.colorPolicy.flags),
        spatial_sample_coverage: String(lighting.colorPolicy.samples)} : {}),
      ...(lighting.depthPrepassAlpha ? {alpha_depth_prepass: '1'} : {}),
      ...(lighting.depthTestInverted ? {depth_test_inverted: '1'} : {}),
      ...(lighting.streamingLod ? {streaming_lod: '1'} : {}),
      ...(lighting.fogOverride ? {fog_override: '1'} : {}),
      ...(custom ? {instance_custom: '1'} : {}),
      ...(lighting.pointSize ? {point_size: '1'} : {}),
      ...(lighting.pointCoord ? {point_coord: '1'} : {}),
      ...(lighting.usesDiscard ? {discard: '1'} : {}),
      ...(mesh.mask ? {vertex_channels:String(mesh.mask)} : {}),
      ...(mesh.color && !lighting.vertex ? {color_passthrough:'1'} : {}),
      ...(codegen.varyings.some(v => v.storage === 'vertex') ? {varyings: '1'} : {}),
      ...(lighting.fragmentModel ? {fragment_model: '1'} : {}),
      ...(lighting.passInputs ? {pass_inputs: '1'} : {}),
      ...(lighting.writesMatrices ? {writes_matrices: '1'} : {}),
      ...(lighting.shadowIncompatible ? {shadow_incompatible: '1'} : {}),
      ...(lighting.shadowVertex ? {shadow_vertex: '1'} : {}),
      ...(lighting.writesLightVertex ? {writes_light_vertex: '1'} : {}),
      ...(codegen.flags.usesTime === true ? {uses_time: '1'} : {}),
      ...(vertex ? {vertex: '1'} : {}), ...(codegen.flags.writesPosition === true ? {writes_position: '1'} : {})},
      stages: custom ? stages.map(stage => stage.backend === 'vk' && stage.kind === 'vert' ?
        {...stage, defines: [...(stage.defines ?? []), 'DOMIRO_GODOT_INSTANCE_CUSTOM']} : stage) : stages, includes};
  },
});

function readSpirv(path: string, where: string): Buffer {
  const file = lstatSync(path, {throwIfNoEntry: false});
  if (!file?.isFile() || file.size < 20 || file.size > maxSpirvBytes || file.size % 4 !== 0) {
    throw Error(`${where}: expected valid bounded SPIR-V output`);
  }
  const bytes = readFileSync(path);
  if (bytes.length !== file.size || bytes.readUInt32LE(0) !== 0x07230203 ||
      bytes.readUInt32LE(4) !== 0x00010000 || bytes.readUInt32LE(16) !== 0) {
    throw Error(`${where}: invalid Vulkan 1.0 SPIR-V header`);
  }
  return bytes;
}

export function wireShaderNumber(value: ShaderUniformComponent): string {
  return Object.is(value, -0) ? '-0' : String(value);
}

export function wireShaderType(type: ShaderUniformType) {
  return discreteUniform(type) || shaderUniformColumns(type)>1 ? type : shaderUniformWidths[type];
}

// The sealed OpenGL stages target 330 core without optional extensions.
// glslang's desktop validation is not authoritative here (e.g. textureQueryLod).
// Check actual generated stages after preprocessing and helper reachability, not
// the authored file: inactive directives and mangled user identifiers are not calls.
const gl330Unavailable = /\b(fma|frexp|ldexp|(?:un)?pack(?:Half2x16|[US]norm(?:2x16|4x8))|bitfield(?:Extract|Insert|Reverse)|bitCount|find[LM]SB|[ui]mulExtended|uaddCarry|usubBorrow|texture(?:Gather|QueryLod|QueryLevels)|(?:dFdx|dFdy|fwidth)(?:Fine|Coarse))\s*\(/;

function requirePortableIntrinsics(stages: readonly StageSource[], path: string, mode: ShaderMode) {
  for (const row of stages) {
    if (row.backend !== 'gl') continue;
    const code = row.source.replace(/\/\*[\s\S]*?\*\/|\/\/[^\r\n]*/g, ' ');
    const name = gl330Unavailable.exec(code)?.[1];
    if (name) throw Error(`${path}: ${mode} ${row.name} (variant ${row.variant}): ${name}() is unavailable in the required OpenGL GLSL 330 core stage`);
  }
}

export function createShaderPacker(root: string, options?: ShaderToolOptions,
    wrappers: Readonly<Partial<Record<ShaderMode, ShaderModeWrapper>>> = {},
    captureOpaqueSurface = false, roomReflections = false, captureSampleOwners = false
    ): (shader: CompiledShader, expectedMode: ShaderMode) => ShaderResource {
  const hosts = {spatial: spatialWrapper(captureOpaqueSurface, roomReflections, captureSampleOwners), ...wrappers};
  const byCodegen = new Map<ShaderCodegen, ShaderResource>();
  let validator: string | undefined;
  return (shader, expectedMode) => {
    const origin = origins.get(shader);
    if (!origin || origin.root !== root) throw Error('shader metadata must come from inspecting the same project');
    const {path, compilation} = origin;
    const {codegen} = compilation;
    if (codegen.mode !== expectedMode) throw Error(`${path}: expected ${expectedMode} shader metadata, found ${codegen.mode}`);
    origin.recheckRoot();
    if (readProjectSource(root, path).digest !== compilation.sourceDigest || !dependenciesMatch(root, compilation.includes))
      throw Error(`${path}: shader source or active includes changed after inspection; inspect the scene again`);
    const cached = byCodegen.get(codegen);
    if (cached) return cached;
    const wrapper = hosts[expectedMode];
    if (!wrapper) throw Error(`${path}: no GPU wrapper registered for ${expectedMode} shaders`);
    checkWrapperInputs(codegen, wrapper, path);
    const resource = wrapper.resource(codegen, path);
    requirePortableIntrinsics(resource.stages, path, expectedMode);
    validator ??= tool('glslangValidator', options?.glslangDirectory ?? binDirectory, root, path);
    const metadataFields = {...resource.meta, ...(codegen.flags.usesTime === true ? {uses_time: '1'} : {}),
      ...(compilation.includeDigest ? {source_include_sha256: compilation.includeDigest} : {})};
    const metadata = Object.entries(metadataFields).map(([key, value]) => {
      if (!identifier.test(key) || !/^[!-~]{1,64}$/.test(value)) throw Error(`${path}: invalid ${expectedMode} shader metadata ${key}`);
      return `meta ${key} ${value}`;
    });
    if (metadata.length > 32 || !resource.stages.length || resource.stages.length > 48) {
      throw Error(`${path}: shader metadata or stage count exceeds archive limits`);
    }
    const stageKeys = new Set<string>();
    const stages = scratch(directory => {
      for (const [name, text] of Object.entries({
        ...resource.includes, 'godot_uniforms.glsl': godotUniformBlock, 'godot_uniform_access.glsl': godotUniformAccess,
      })) {
        if (!/^[A-Za-z0-9_.-]+\.glsl$/.test(name)) throw Error(`${path}: invalid shader wrapper include ${name}`);
        writeFileSync(join(directory, name), text, {flag: 'wx'});
      }
      return resource.stages.map((row, index) => {
        const {backend, name, variant, kind, source} = row;
        const key = `${backend} ${name} ${variant}`;
        if (!identifier.test(name) || !Number.isInteger(variant) || variant < 0 || variant > 15 || stageKeys.has(key)) {
          throw Error(`${path}: invalid or duplicate shader stage ${key}`);
        }
        stageKeys.add(key);
        const input = `stage-${index}.${kind}`;
        if (backend === 'gl') {
          if (!source || /[^\t\n\r\x20-\x7e]/.test(source) || Buffer.byteLength(source) > maxGlBytes) {
            throw Error(`${path}: invalid GLSL stage payload for ${key}`);
          }
          const gl = Buffer.from(source, 'ascii');
          writeFileSync(join(directory, input), row.validationSource ?? source, {flag: 'wx'});
          runTool(validator!, ['-S', kind, input], directory, path, `OpenGL GLSL validation (${name} ${variant})`);
          return `stage ${key} ${gl.toString('hex')}`;
        }
        const output = `stage-${index}.spv`;
        writeFileSync(join(directory, input), source, {flag: 'wx'});
        runTool(validator!, ['-V', '--target-env', 'vulkan1.0', '-g0', '-o', output,
          ...(row.defines ?? []).map(name => `-D${name}`), input], directory, path, `Vulkan GLSL compilation (${name} ${variant})`);
        return `stage ${key} ${readSpirv(join(directory, output), path).toString('hex')}`;
      });
    });
    origin.recheckRoot();
    const uniforms = codegen.uniforms.map(({name, scope, type, value, color}) =>
      ['uniform', name, scope === 'material' ? 'M' : scope === 'instance' ? 'I' : 'G',
        wireShaderType(type), ...value.map(wireShaderNumber), ...(color ? ['source_color'] : [])].join(' '));
    const samplers = codegen.mode === 'spatial' ? spatialSamplers(codegen, path).map(({name, color, filter, wrap}) =>
      `sampler ${name} ${color} ${filter} ${wrap}`) : codegen.mode === 'canvas_item'
      ? canvasScreenSamplers(codegen, path).map(({name, filter, wrap}) => `screen_sampler ${name} ${filter} ${wrap}`) : [];
    const content = Buffer.from(['DOMIRO_SHADER 2', `mode ${codegen.mode}`, ...metadata, ...uniforms, ...samplers, ...stages, ''].join('\n'), 'ascii');
    if (content.length > maxProgramBytes) throw Error(`${path}: compiled shader archive exceeds ${maxProgramBytes} bytes`);
    const program = {path: `shader-${createHash('sha256').update(content).digest('hex')}.dsh`, content};
    byCodegen.set(codegen, program);
    return program;
  };
}
