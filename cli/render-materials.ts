import type { Vec3 } from './asset-triangulation';
import { applyShaderUniformOverrides, shaderFloat, type CompiledShader } from './render-shader';
import { cameraTextureBinding, type CameraTextureBinding } from './camera-textures';
import { webSurfaceIdPattern } from './web-surfaces';

const samplerWraps = ['repeat', 'mirroredRepeat', 'clampToEdge'] as const;
const samplerMagFilters = ['nearest', 'linear'] as const;
const samplerMinFilters = [...samplerMagFilters, 'nearestMipmapNearest', 'linearMipmapNearest',
  'nearestMipmapLinear', 'linearMipmapLinear'] as const;
type BaseSampler = {
  wrapS: typeof samplerWraps[number];
  wrapT: typeof samplerWraps[number];
  minFilter: typeof samplerMinFilters[number];
  magFilter: typeof samplerMagFilters[number];
};

type ToonBand = { threshold: number; color: Vec3 };
type ToonOutline = { thickness: number; color: Vec3 };
type ToonInteriorInk = { widthPx: number; color: Vec3; creaseDegrees: number; materialBoundary: boolean };
type FragmentNode =
  | ['baseColor' | 'directLight' | 'bakedLight' | 'normal']
  | ['constant', number, number, number]
  | ['add' | 'mul', number, number]
  | ['mix', number, number, number]
  | ['clamp', number];

type SurfaceMaterial = {
  normalTexture?: string;
  normalScale: number;
  anisotropy: number;
  anisotropyFlow: [number, number];
  roughness: number;
  clearcoat: number;
  clearcoatRoughness: number;
  transmittance?: { color: Vec3; amount: number; depth: number; boost: number };
};

const surfaceFields = ['normalTexture', 'normalScale', 'anisotropy', 'anisotropyFlow', 'roughness', 'clearcoat', 'clearcoatRoughness', 'transmittance'] as const;

export type RenderMaterial = {
  path: string;
  baseColorFactor: [number, number, number, number];
  vertexColorAsAlbedo?: boolean;
  alphaMode: 'opaque' | 'blend' | 'mask';
  alphaCutoff?: number;
  baseTexture?: string;
  baseTextureResidency?: 'camera';
  baseSampler?: BaseSampler;
  lightmap?: string;
  toonRamp?: ToonBand[];
  toonOutline?: ToonOutline;
  toonInteriorInk?: ToonInteriorInk;
  fragment?: FragmentNode[];
  shader?: CompiledShader;
  shaderSamplerBindings?: readonly (string | CameraTextureBinding | {webSurface: string} | {residentTexture: string} | null)[];
  surface?: SurfaceMaterial;
  shadowOnly?: true;
  stencilBits?: true;
};
type LightCommon = {id: string; color: Vec3; intensity: number; shadows: boolean};
type LocalLight = {position: Vec3; range: number; decay: number};
export type RenderLight = LightCommon & (
  {type: 'directional'; direction: Vec3; angularDiameterDegrees?: number} |
  ({type: 'omni'} & LocalLight) |
  ({type: 'spot'; direction: Vec3; spotAngleDegrees: number; spotAttenuation: number} & LocalLight)
);

type AssetFile = { path: string; absolute: string };
const materialFields = ['format', 'baseColorFactor', 'vertexColorAsAlbedo', 'alphaMode', 'alphaCutoff', 'baseTexture', 'baseTextureResidency', 'baseSampler', 'lightmap', 'toonRamp', 'fragment', 'toonOutline', 'toonInteriorInk', 'shader', 'uniforms', 'shadowOnly', 'stencilBits', ...surfaceFields] as const;

function compileBaseSampler(value: unknown, where: string): BaseSampler {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) throw Error(`${where}: expected an object`);
  const {wrapS, wrapT, minFilter, magFilter, ...extra} = value as Record<string, unknown>;
  for (const field of Object.keys(extra)) throw Error(`${where}.${field}: unsupported sampler field`);
  const select = <T extends string>(raw: unknown, values: readonly T[], field: string): T => {
    const found = values.find(option => option === raw);
    if (found === undefined) throw Error(`${where}.${field}: expected ${values.join(', ')}`);
    return found;
  };
  return {
    wrapS: select(wrapS, samplerWraps, 'wrapS'),
    wrapT: select(wrapT, samplerWraps, 'wrapT'),
    minFilter: select(minFilter, samplerMinFilters, 'minFilter'),
    magFilter: select(magFilter, samplerMagFilters, 'magFilter'),
  };
}

function fragmentObject(value: unknown, where: string): Record<string, unknown> {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) throw Error(`${where}: expected an object`);
  return value as Record<string, unknown>;
}

function compileFragment(value: unknown, where: string): FragmentNode[] {
  const {nodes, output, ...extra} = fragmentObject(value, where);
  for (const field of Object.keys(extra)) throw Error(`${where}.${field}: unsupported fragment field`);
  if (!Array.isArray(nodes) || nodes.length < 1 || nodes.length > 16) throw Error(`${where}.nodes: expected 1–16 nodes`);
  const ids = new Map<string, number>();
  const program = nodes.map((value: unknown, i): FragmentNode => {
    const at = `${where}.nodes[${i}]`;
    const node = fragmentObject(value, at);
    const {id, op} = node;
    if (typeof id !== 'string' || !/^[A-Za-z_][A-Za-z0-9_-]{0,63}$/.test(id)) {
      throw Error(`${at}.id: expected a 1–64 character ASCII identifier`);
    }
    if (ids.has(id)) throw Error(`${at}.id: duplicate node ID ${JSON.stringify(id)}`);
    const loc = `${at} (${id})`;
    function fields(...operands: string[]) {
      for (const field of Object.keys(node)) {
        if (field !== 'id' && field !== 'op' && !operands.includes(field)) {
          throw Error(`${loc}.${field}: unsupported field for ${String(op)}`);
        }
      }
    }
    function earlier(field: string): number {
      const operand = node[field];
      const index = typeof operand === 'string' ? ids.get(operand) : undefined;
      if (index === undefined) throw Error(`${loc}.${field}: expected an earlier node ID`);
      return index;
    }
    let result: FragmentNode;
    switch (op) {
      case 'baseColor': case 'directLight': case 'bakedLight': case 'normal':
        fields();
        result = [op];
        break;
      case 'constant': {
        fields('value');
        const rgb = node.value;
        if (!Array.isArray(rgb) || rgb.length !== 3 || !rgb.every(c => typeof c === 'number' && c >= 0 && c <= 1)) {
          throw Error(`${loc}.value: expected three finite RGB numbers in [0,1]`);
        }
        result = [op, rgb[0], rgb[1], rgb[2]];
        break;
      }
      case 'add': case 'mul':
        fields('a', 'b');
        result = [op, earlier('a'), earlier('b')];
        break;
      case 'mix':
        fields('a', 'b', 't');
        result = [op, earlier('a'), earlier('b'), earlier('t')];
        break;
      case 'clamp':
        fields('a');
        result = [op, earlier('a')];
        break;
      default:
        throw Error(`${loc}.op: unsupported fragment operation`);
    }
    ids.set(id, i);
    return result;
  });
  const selected = typeof output === 'string' ? ids.get(output) : undefined;
  if (selected === undefined) throw Error(`${where}.output: expected an existing node ID`);
  // The wire evaluates the last instruction. Keep only the selected output's
  // dependencies and remap slots after validating every authored instruction.
  const used = new Set<number>([selected]);
  for (let i = selected; i >= 0; i--) {
    if (!used.has(i)) continue;
    const node = program[i];
    if (node[0] !== 'constant') for (let j = 1; j < node.length; j++) used.add(node[j] as number);
  }
  const slots: number[] = [];
  const result: FragmentNode[] = [];
  for (let i = 0; i <= selected; i++) {
    if (!used.has(i)) continue;
    slots[i] = result.length;
    const node = program[i];
    switch (node[0]) {
      case 'add': case 'mul': result.push([node[0], slots[node[1]], slots[node[2]]]); break;
      case 'mix': result.push(['mix', slots[node[1]], slots[node[2]], slots[node[3]]]); break;
      case 'clamp': result.push(['clamp', slots[node[1]]]); break;
      default: result.push(node);
    }
  }
  return result;
}

function compileToonRamp(value: unknown, where: string): ToonBand[] {
  if (!Array.isArray(value) || value.length < 1 || value.length > 8) {
    throw Error(`${where}: expected one to eight toon bands`);
  }
  let previous = -Infinity;
  return value.map((raw: unknown, i): ToonBand => {
    const at = `${where}[${i}]`;
    if (raw === null || typeof raw !== 'object' || Array.isArray(raw)) throw Error(`${at}: expected a band object`);
    const { threshold, color, ...extra } = raw as Record<string, unknown>;
    const unexpected = Object.keys(extra)[0];
    if (unexpected !== undefined) throw Error(`${at}: unsupported field ${JSON.stringify(unexpected)}`);
    if (typeof threshold !== 'number' || !Number.isFinite(threshold) || threshold < -1 || threshold > 1) {
      throw Error(`${at}.threshold: expected a finite number in [-1,1]`);
    }
    if (i === 0 && threshold !== -1) throw Error(`${at}.threshold: the first threshold must equal -1`);
    const rounded = Math.fround(threshold);
    if (rounded <= previous) throw Error(`${at}.threshold: thresholds must strictly increase in binary32`);
    previous = rounded;
    if (!Array.isArray(color) || color.length !== 3 || !color.every(c => typeof c === 'number' && c >= 0 && c <= 1)) {
      throw Error(`${at}.color: expected three finite linear RGB components in [0,1]`);
    }
    return {threshold, color: color as Vec3};
  });
}

function compileToonOutline(value: unknown, where: string): ToonOutline {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) throw Error(`${where}: expected an outline object`);
  const { thickness, color, ...extra } = value as Record<string, unknown>;
  const unexpected = Object.keys(extra)[0];
  if (unexpected !== undefined) throw Error(`${where}: unsupported field ${JSON.stringify(unexpected)}`);
  if (typeof thickness !== 'number' || !(Math.fround(thickness) > 0 && thickness <= 1)) {
    throw Error(`${where}.thickness: expected a positive binary32 thickness of at most 1 world unit`);
  }
  if (!Array.isArray(color) || color.length !== 3 || !color.every(c => typeof c === 'number' && c >= 0 && c <= 1)) {
    throw Error(`${where}.color: expected three finite linear RGB components in [0,1]`);
  }
  return { thickness, color: color as Vec3 };
}

function compileToonInteriorInk(value: unknown, where: string): ToonInteriorInk {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) throw Error(`${where}: expected an object`);
  const {widthPx, color, creaseDegrees, materialBoundary = false, ...extra} = value as Record<string, unknown>;
  const unexpected = Object.keys(extra)[0];
  if (unexpected !== undefined) throw Error(`${where}: unsupported field ${JSON.stringify(unexpected)}`);
  if (typeof widthPx !== 'number' || !(widthPx >= 0.5 && widthPx <= 16)) {
    throw Error(`${where}.widthPx: expected a pixel width in [0.5,16]`);
  }
  if (!Array.isArray(color) || color.length !== 3 || !color.every(c => typeof c === 'number' && c >= 0 && c <= 1)) {
    throw Error(`${where}.color: expected three finite linear RGB components in [0,1]`);
  }
  if (creaseDegrees !== undefined && (typeof creaseDegrees !== 'number' || !(creaseDegrees >= 1 && creaseDegrees <= 179))) {
    throw Error(`${where}.creaseDegrees: expected a threshold in [1,179]`);
  }
  if (typeof materialBoundary !== 'boolean') throw Error(`${where}.materialBoundary: expected a boolean`);
  if (!materialBoundary && creaseDegrees === undefined) throw Error(`${where}: requires materialBoundary or creaseDegrees`);
  return {widthPx, color: color as Vec3, creaseDegrees: typeof creaseDegrees === 'number' ? creaseDegrees : 0, materialBoundary};
}

function compileSurface(doc: Record<string, unknown>, path: string,
    texturePath: (value: unknown, where: string) => string): SurfaceMaterial {
  const normalTexture = doc.normalTexture === undefined ? undefined : texturePath(doc.normalTexture, `${path}: normalTexture`);
  if (doc.normalScale !== undefined && normalTexture === undefined) throw Error(`${path}: normalScale requires normalTexture`);
  const scalar = (field: keyof SurfaceMaterial, fallback: number, min = 0) => {
    const value = doc[field];
    if (value === undefined) return fallback;
    if (typeof value !== 'number' || !(value >= min && value <= 1)) throw Error(`${path}: ${field} must be in [${min},1]`);
    return value;
  };
  let anisotropyFlow: [number, number] = [1, 0];
  if (doc.anisotropyFlow !== undefined) {
    const xy = doc.anisotropyFlow;
    if (!Array.isArray(xy) || xy.length !== 2 || !xy.every(value => typeof value === 'number' && Number.isFinite(Math.fround(value)))) {
      throw Error(`${path}: anisotropyFlow requires two finite binary32 components`);
    }
    anisotropyFlow = [Math.fround(xy[0]), Math.fround(xy[1])];
    if (!anisotropyFlow.some(value => value !== 0)) throw Error(`${path}: anisotropyFlow must be nonzero in binary32`);
  }
  let transmittance: SurfaceMaterial['transmittance'];
  if (doc.transmittance !== undefined) {
    const v = doc.transmittance;
    if (v === null || typeof v !== 'object' || Array.isArray(v)) throw Error(`${path}: transmittance requires an object`);
    const {color, depth, amount=1, boost=0, ...other} = v as Record<string,unknown>;
    if (Object.keys(other).length) throw Error(`${path}: unsupported transmittance field`);
    if ((doc.alphaMode ?? 'opaque') !== 'opaque') throw Error(`${path}: transmittance requires an opaque material`);
    if (!Array.isArray(color) || color.length!==3 || !color.every(v=>typeof v==='number' && v>=0 && v<=1) ||
        typeof amount!=='number' || !(amount>=0 && amount<=1) ||
        typeof depth!=='number' || !(Math.fround(depth)>0 && Number.isFinite(Math.fround(depth))) ||
        typeof boost!=='number' || !(boost>=0 && boost<=1)) throw Error(`${path}: invalid transmittance color, amount, depth or boost`);
    transmittance={color:color as Vec3,amount,depth,boost};
  }
  return { ...(normalTexture !== undefined ? {normalTexture} : {}), normalScale: scalar('normalScale', 1),
    anisotropy: scalar('anisotropy', 0, -1), anisotropyFlow, roughness: scalar('roughness', .4),
    clearcoat: scalar('clearcoat', 0), clearcoatRoughness: scalar('clearcoatRoughness', .5), transmittance };
}

export function compileMaterial(file: AssetFile, read: (file: AssetFile, format: string, fields: readonly string[]) => Record<string, unknown>,
    texturePath: (value: unknown, where: string) => string,
    shaderFor: (value: unknown, where: string) => CompiledShader): RenderMaterial {
  const doc = read(file, 'domiro.material/1', materialFields);
  const material: RenderMaterial = { path: file.path, alphaMode: 'opaque', baseColorFactor: [1, 1, 1, 1] };
  if (Object.hasOwn(doc, 'shadowOnly')) {
    if (typeof doc.shadowOnly !== 'boolean') throw Error(`${file.path}: shadowOnly requires a boolean`);
    if (doc.shadowOnly) {
      if (Object.keys(doc).some(key => key !== 'format' && key !== 'shadowOnly'))
        throw Error(`${file.path}: shadowOnly cannot be combined with other material settings`);
      return {...material, alphaMode: 'blend', shadowOnly: true};
    }
  }
  if (Object.hasOwn(doc, 'stencilBits') && typeof doc.stencilBits!=='boolean')
    throw Error(`${file.path}: stencilBits requires a boolean`);
  if (Object.hasOwn(doc, 'vertexColorAsAlbedo')) {
    if (typeof doc.vertexColorAsAlbedo !== 'boolean') throw Error(`${file.path}: vertexColorAsAlbedo requires a boolean`);
    if (doc.vertexColorAsAlbedo) material.vertexColorAsAlbedo = true;
  }
  if (doc.shader !== undefined) {
    for (const field of ['fragment', 'lightmap', 'toonRamp', 'baseColorFactor', 'vertexColorAsAlbedo', 'baseTexture',
      'baseTextureResidency', 'baseSampler', 'alphaMode', 'alphaCutoff', 'toonOutline', 'toonInteriorInk', ...surfaceFields]) {
      if (doc[field] !== undefined) throw Error(`${file.path}: ${field} cannot be combined with a Godot shader`);
    }
    material.shader = shaderFor(doc.shader, `${file.path}: shader`);
    const where = `${file.path}: uniforms`;
    const samplers = material.shader.samplers;
    if (samplers?.length) {
      const raw = fragmentObject(doc.uniforms === undefined ? {} : doc.uniforms, where);
      const samplerNames = new Set(samplers.map(({name}) => name));
      material.shaderSamplerBindings = samplers.map(({name, color, filter, wrap}) => {
        const at = `${where}.${name}`;
        if (color === 'screen' || color === 'depth' || color === 'normal_roughness') {
          if (Object.hasOwn(raw, name)) throw Error(`${at}: ${color} sampler does not accept an authored binding`);
          return null;
        }
        if (!Object.hasOwn(raw, name)) throw Error(`${at}: missing required spatial sampler binding`);
        const value = raw[name];
        if (value && typeof value === 'object' && !Array.isArray(value)) {
          if ('webSurface' in value) {
            const id = value.webSurface;
            if (Object.keys(value).length !== 1 || !Object.hasOwn(value, 'webSurface') ||
                typeof id !== 'string' || !webSurfaceIdPattern.test(id))
              throw Error(`${at}: expected only {webSurface: <portable id>}`);
            if (color !== 'srgb' || wrap !== 'clamp' || (filter !== 'linear' && filter !== 'nearest'))
              throw Error(`${at}: web surface requires a source_color sampler with repeat_disable and filter_linear or filter_nearest`);
            return {webSurface:id};
          }
          if ('residency' in value || 'texture' in value) {
            const binding=fragmentObject(value,at);
            if (!material.shader!.streamingLod || color !== 'srgb' || binding.residency !== 'camera' ||
                Object.keys(binding).length!==2 || !Object.hasOwn(binding,'texture')) {
              throw Error(`${at}: expected {texture, residency:"camera"} on a source_color sampler of a STREAMING_LOD material`);
            }
            return {residentTexture:texturePath(binding.texture,`${at}.texture`)};
          }
          if (color !== 'srgb') throw Error(`${at}: camera texture requires a source_color sampler`);
          return cameraTextureBinding(value, at);
        }
        return texturePath(value, at);
      });
      const numeric = Object.fromEntries(Object.entries(raw).filter(([name]) => !samplerNames.has(name)));
      applyShaderUniformOverrides(material.shader, numeric, where);
    } else applyShaderUniformOverrides(material.shader, doc.uniforms, where);
    if (material.shader.streamingLod && !material.shaderSamplerBindings?.some(
        binding => binding !== null && typeof binding === 'object' && 'residentTexture' in binding)) {
      throw Error(`${where}: STREAMING_LOD requires at least one explicit resident source_color sampler`);
    }
  } else if (doc.uniforms !== undefined) {
    throw Error(`${file.path}: uniforms require a shader`);
  }
  if (doc.stencilBits) {
    const stencil=material.shader?.stencil;
    if (!stencil || stencil.op==='write_depth_fail' || material.shader?.depthTestDisabled ||
        (stencil.op==='write' && ((stencil.ref & (stencil.ref-1))!==0)))
      throw Error(`${file.path}: stencilBits requires a standard stencil reader or a single-bit writer without depth bypass`);
    material.stencilBits=true;
  }
  if (surfaceFields.some(field => doc[field] !== undefined)) material.surface = compileSurface(doc, file.path, texturePath);
  if (doc.baseColorFactor !== undefined) {
    const value = doc.baseColorFactor;
    if (!Array.isArray(value) || value.length !== 4 || !value.every(c => typeof c === 'number' && c >= 0 && c <= 1)) {
      throw Error(`${file.path}: baseColorFactor: expected four linear components in [0,1]`);
    }
    material.baseColorFactor = value as RenderMaterial['baseColorFactor'];
  }
  if (doc.alphaMode !== undefined) {
    if (doc.alphaMode !== 'opaque' && doc.alphaMode !== 'blend' && doc.alphaMode !== 'mask') {
      throw Error(`${file.path}: alphaMode: expected opaque, blend, or mask`);
    }
    material.alphaMode = doc.alphaMode;
  }
  if (material.alphaMode === 'mask') {
    const cutoff = doc.alphaCutoff === undefined ? 0.5 : doc.alphaCutoff;
    if (typeof cutoff !== 'number' || cutoff < 0 || !Number.isFinite(Math.fround(cutoff))) {
      throw Error(`${file.path}: alphaCutoff: expected a nonnegative finite float`);
    }
    material.alphaCutoff = Math.fround(cutoff);
  } else if (doc.alphaCutoff !== undefined) {
    throw Error(`${file.path}: alphaCutoff: requires alphaMode mask`);
  }
  if (doc.baseTexture !== undefined) material.baseTexture = texturePath(doc.baseTexture, `${file.path}: baseTexture`);
  if (doc.baseTextureResidency !== undefined) {
    const where = `${file.path}: baseTextureResidency`;
    if (doc.baseTextureResidency !== 'camera') throw Error(`${where}: expected "camera" or omit for eager residency`);
    if (!material.baseTexture || material.alphaMode !== 'opaque')
      throw Error(`${where}: requires an opaque builtin material with a static baseTexture`);
    material.baseTextureResidency = 'camera';
  }
  if (doc.baseSampler !== undefined) {
    const where = `${file.path}: baseSampler`;
    if (material.baseTexture === undefined) throw Error(`${where}: requires a baseTexture`);
    material.baseSampler = compileBaseSampler(doc.baseSampler, where);
  }
  if (doc.lightmap !== undefined) material.lightmap = texturePath(doc.lightmap, `${file.path}: lightmap`);
  if (doc.toonRamp !== undefined) material.toonRamp = compileToonRamp(doc.toonRamp, `${file.path}: toonRamp`);
  if (doc.fragment !== undefined) material.fragment = compileFragment(doc.fragment, `${file.path}: fragment`);
  if (doc.toonOutline !== undefined) {
    const where = `${file.path}: toonOutline`;
    if (material.alphaMode !== 'opaque') throw Error(`${where}: requires an opaque material`);
    material.toonOutline = compileToonOutline(doc.toonOutline, where);
  }
  if (doc.toonInteriorInk !== undefined) {
    const where = `${file.path}: toonInteriorInk`;
    if (material.alphaMode !== 'opaque') throw Error(`${where}: requires an opaque material`);
    material.toonInteriorInk = compileToonInteriorInk(doc.toonInteriorInk, where);
  }
  return material;
}

/** Normalize a finite direction without overflow or losing the zero-vector check. */
export function unitVector([x, y, z]: Vec3, where: string): Vec3 {
  const max = Math.max(Math.abs(x), Math.abs(y), Math.abs(z));
  if (!(max > 0 && Number.isFinite(max))) throw Error(`${where}: expected a nonzero finite direction`);
  const length = Math.hypot(x / max, y / max, z / max);
  return [(x / max) / length, (y / max) / length, (z / max) / length];
}

export function compileLights(value: unknown, where: string): RenderLight[] {
  if (!Array.isArray(value) || value.length > 8) throw Error(`${where}: expected at most eight scene lights`);
  const ids = new Set<string>();
  return value.map((raw: unknown, index): RenderLight => {
    const at = `${where}[${index}]`;
    if (raw === null || typeof raw !== 'object' || Array.isArray(raw)) throw Error(`${at}: expected an object`);
    const light = raw as Record<string, unknown>;
    const {id, type, direction, position, color = [1, 1, 1], intensity = 1, shadows = false,
      angularDiameterDegrees, range = 5, decay = 1, spotAngleDegrees = 45, spotAttenuation = 1} = light;
    if (type !== 'directional' && type !== 'omni' && type !== 'spot') throw Error(`${at}.type: expected directional, omni, or spot`);
    const permitted = new Set(['id','type','color','intensity','shadows', ...(type==='directional'
      ? ['direction','angularDiameterDegrees'] : type==='spot'
        ? ['position','range','decay','direction','spotAngleDegrees','spotAttenuation'] : ['position','range','decay'])]);
    for (const key of Object.keys(light)) if (!permitted.has(key))
      throw Error(`${at}: unsupported ${type} field ${JSON.stringify(key)}`);
    if (typeof id !== 'string' || !id || id.trim() !== id || Buffer.byteLength(id,'utf8') > 256 ||
        /[\u0000-\u001f\u007f\uD800-\uDFFF]/u.test(id)) throw Error(`${at}.id: expected a stable UTF-8 ID`);
    if (ids.has(id)) throw Error(`${at}.id: duplicate light ID ${JSON.stringify(id)}`);
    ids.add(id);
    const vec = (field: string, raw: unknown): Vec3 => {
      if (!Array.isArray(raw) || raw.length !== 3 || !raw.every(x => typeof x==='number' && Number.isFinite(Math.fround(x))))
        throw Error(`${at}.${field}: expected three finite float components`);
      return raw as Vec3;
    };
    if (!Array.isArray(color) || color.length !== 3 || !color.every(v => typeof v === 'number' && v >= 0 && v <= 1)) {
      throw Error(`${at}.color: expected three linear components in [0,1]`);
    }
    if (typeof intensity !== 'number' || intensity < 0 || !Number.isFinite(Math.fround(intensity))) {
      throw Error(`${at}.intensity: expected a nonnegative finite float`);
    }
    if (angularDiameterDegrees !== undefined &&
        (typeof angularDiameterDegrees !== 'number' || !(angularDiameterDegrees >= 0 && angularDiameterDegrees <= 90))) {
      throw Error(`${at}.angularDiameterDegrees: expected a finite angular diameter in [0,90] degrees`);
    }
    if (typeof shadows !== 'boolean') throw Error(`${at}.shadows: expected a boolean`);
    const common = {id, color:color.map((v,i)=>shaderFloat(v,`${at}.color[${i}]`)) as Vec3,
      intensity:shaderFloat(intensity,`${at}.intensity`), shadows};
    const axis = (): Vec3 => unitVector(vec('direction',direction),`${at}.direction`).map(Math.fround) as Vec3;
    if (type === 'directional') return {...common,type,direction:axis(),
      ...(angularDiameterDegrees === undefined ? {} : {angularDiameterDegrees: Math.fround(angularDiameterDegrees)})};
    if (typeof range !== 'number' || !(Math.fround(range) >= Math.fround(.001)) || !Number.isFinite(Math.fround(range)))
      throw Error(`${at}.range: expected a finite float ≥ 0.001`);
    if (typeof decay !== 'number' || !(decay >= -4 && decay <= 4)) throw Error(`${at}.decay: expected a finite value in [-4,4]`);
    const local = {...common,position:vec('position',position).map((v,i)=>shaderFloat(v,`${at}.position[${i}]`)) as Vec3,
      range:Math.fround(range),decay:shaderFloat(decay,`${at}.decay`)};
    if (type === 'omni') return {...local,type};
    if (typeof spotAngleDegrees !== 'number' || !(Math.fround(spotAngleDegrees)>0 && spotAngleDegrees<=89))
      throw Error(`${at}.spotAngleDegrees: expected a representable half-angle in (0,89] degrees`);
    if (typeof spotAttenuation !== 'number' || !(Math.fround(spotAttenuation)>0) ||
        !Number.isFinite(Math.fround(spotAttenuation)) || !Number.isFinite(Math.fround(1/Math.fround(spotAttenuation))))
      throw Error(`${at}.spotAttenuation: expected a positive finite float with finite reciprocal`);
    return {...local,type,direction:axis(),spotAngleDegrees:Math.fround(spotAngleDegrees),spotAttenuation:Math.fround(spotAttenuation)};
  });
}
