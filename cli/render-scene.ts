import { createHash } from 'node:crypto';
import { readFileSync, realpathSync, statSync } from 'node:fs';
import { resolve } from 'node:path';
import { meshDrawRows, meshVertexChannels, projectFile, transformPosition, type AffineTransform, type SceneInspection } from './assets';
import type { Vec3 } from './asset-triangulation';
import { unitVector } from './render-materials';
import { createShaderPacker, wireShaderNumber, type ShaderToolOptions } from './render-shader';
import { skyShaderWrapper } from './sky-shader';
import { maxParticleCollisionModels, maxParticleCollisionTriangles, packParticles, particleWrapper } from './render-particles';
import { fogShaderWrapper } from './fog-shader';
import { packFogVolumes } from './fog-scene';
import { blitShaderWrapper, textureBlitRecord, type TextureBlit, type DrawableFormat, type DrawableSeed } from './render-blit';
import type { CameraTexture } from './camera-textures';
import type { PackedWebSurface } from './web-surfaces';
import { bakeDiffuse, type DiffuseImage } from './baked-gi';
import { compactTga, validateTgaPackets } from './tga-rle';
import type { PackedGeometry } from './packed-geometry';

export type RenderCamera = {
  projection: 'orthographic' | 'perspective';
  eye: Vec3;
  target: Vec3;
  up?: Vec3;
  verticalSize: number;
  near: number;
  far: number;
  cullMask?: number;
  exposure?: number;
  ambient?: {enabled?: boolean; source?: 'color' | 'sky'; color?: Vec3; intensity?: number};
};
type RenderResource = { path: string; content: Uint8Array };
export type CompiledRenderScene = {
  path: 'scene.draw'; content: string; resources: RenderResource[]; readonly materialSlots: ReadonlyMap<string, number>;
  readonly materialOutline?: true;
  readonly materialMask?: true;
  readonly materialInteriorInk?: true;
  readonly materialShader?: true;
  readonly textureResidency?: true;
};
const maxTextureExtent = 8192;
const maximumPixels = maxTextureExtent * maxTextureExtent;
const zeroNormal: Vec3 = [0, 0, 0];

function readTexture(root: string, path: string): { content: Buffer; pixels: number; width: number; height: number } {
  const file = projectFile(root, path, 'texture');
  const stat = statSync(file.absolute);
  if (!stat.isFile() || stat.size < 18 || stat.size > maximumPixels * 4 + 65_536) {
    throw Error(`${path}: expected a bounded regular TGA file`);
  }
  const bytes = readFileSync(file.absolute);
  if (bytes.length < 18) throw Error(`${path}: incomplete TGA header`);
  const width = bytes.readUInt16LE(12), height = bytes.readUInt16LE(14);
  const bits = bytes[16], descriptor = bytes[17];
  if (bytes[1] !== 0 || (bytes[2] !== 2 && bytes[2] !== 10) || (bits !== 24 && bits !== 32) ||
      (descriptor !== 0x20 && !(bits === 32 && descriptor === 0x28)) ||
      !width || !height || width > maxTextureExtent || height > maxTextureExtent) {
    throw Error(`${path}: expected raw or RLE top-left 24/32-bit TGA without a color map, maximum ${maxTextureExtent}×${maxTextureExtent}`);
  }
  const pixels = width * height;
  if (bytes[2] === 10) validateTgaPackets(bytes, path);
  else if (bytes.length < 18 + bytes[0] + pixels * (bits / 8)) throw Error(`${path}: truncated TGA pixels`);
  return { content: bytes, pixels, width, height };
}

function finiteFloat(value: number, where: string): number {
  const rounded = Math.fround(value);
  if (!Number.isFinite(rounded) || (rounded === 0 && value !== 0)) throw Error(`${where}: outside native float range`);
  return rounded;
}

function cameraRecord(camera: RenderCamera): string {
  const {projection, eye, target, up = [0, 1, 0], verticalSize, near, far} = camera;
  if (projection !== 'orthographic' && projection !== 'perspective') throw Error('camera: unsupported projection');
  const values = [...eye, ...target, ...up, verticalSize, near, far].map(value => finiteFloat(value, 'camera'));
  const forward = unitVector([values[3] - values[0], values[4] - values[1], values[5] - values[2]], 'camera view direction');
  const upUnit = unitVector([values[6], values[7], values[8]], 'camera up');
  const cosine = forward[0]*upUnit[0] + forward[1]*upUnit[1] + forward[2]*upUnit[2];
  if (Math.abs(cosine) >= 1 - 1e-7) throw Error('camera: up cannot be parallel to the view direction');
  if (values[9] <= 0 || (projection === 'perspective' && values[9] >= 180) || values[10] <= 0 || values[11] <= values[10]) {
    throw Error('camera: expected positive vertical size, perspective FOV below 180°, and 0 < near < far');
  }
  return `camera ${projection === 'orthographic' ? 'ortho' : 'perspective'} ${values.join(' ')}`;
}

// The linear part is R*S, with orthogonal columns and strictly positive scales.
// Parallel motion of surfaces uses inverse transpose R*inverse(S), not R*S.
function normalTransform(transform: AffineTransform): (normal: Vec3, where: string) => Vec3 {
  const [a,b,c,,d,e,f,,g,h,i] = transform;
  const sx = Math.hypot(a,d,g), sy = Math.hypot(b,e,h), sz = Math.hypot(c,f,i);
  const xx = a/sx, xy = b/sy, xz = c/sz;
  const yx = d/sx, yy = e/sy, yz = f/sz;
  const zx = g/sx, zy = h/sy, zz = i/sz;
  return ([nx,ny,nz], where) => {
    const scale = Math.min(nx === 0 ? Infinity : sx, ny === 0 ? Infinity : sy, nz === 0 ? Infinity : sz);
    const x = nx === 0 ? 0 : nx*(scale/sx), y = ny === 0 ? 0 : ny*(scale/sy), z = nz === 0 ? 0 : nz*(scale/sz);
    return unitVector([xx*x + xy*y + xz*z, yx*x + yy*y + yz*z, zx*x + zy*y + zz*z], where);
  };
}

const boneMask=0x60;
const noSkinTuple=' 0 0 0 0';

// Match SkinBinding's scale-first, double-precision normalization. Godot RD
// consumes four unsigned bind slots and the original normalized UNORM16 lane.
function skinTuple(weights: Readonly<Record<string,number>>, palette: ReadonlyMap<string,number> | undefined, at: string) {
  if (!palette) throw Error(`${at}: bone shader inputs require an exact deformation skin binding for named weights`);
  const full=Object.keys(weights).sort().map(id=>{
    const index=palette.get(id);
    if (index===undefined) throw Error(`${at}: bone shader input names unknown rig joint ${JSON.stringify(id)}`);
    return {index,weight:weights[id]!};
  });
  const ranked=full.filter(lane=>lane.weight>0);
  if (!ranked.length || ranked.length>4) throw Error(`${at}: bone shader inputs require one to four positive influences`);
  ranked.sort((a,b)=>b.weight-a.weight || a.index-b.index);
  const maximum=ranked[0]!.weight;
  const sum=full.reduce((total,lane)=>total+lane.weight/maximum,0);
  const indices=[0,0,0,0], values=[0,0,0,0];
  ranked.forEach(({index,weight},lane)=>{
    const packed=Math.trunc((weight/maximum/sum)*65535);
    if (index>65535 || packed===0) throw Error(`${at}: bone shader input cannot represent this influence in UINT16/UNORM16`);
    indices[lane]=index;
    values[lane]=packed;
  });
  return [indices,values] as const;
}

/** Emit the strict GPU scene for authored render channels, lighting, or non-default quality. */
export function compileRenderScene(root: string, scene: SceneInspection,
    bindings: readonly { instance: string; mesh: string; resource?: string }[] = [], camera?: RenderCamera,
    forcedViewport?: { width: number; height: number }, shaderOptions?: ShaderToolOptions,
    textureBlits: readonly TextureBlit[] = [], drawableFormats: ReadonlyMap<string, DrawableSeed> = new Map(),
    ambient?: RenderCamera['ambient'], cameraTextures: readonly (CameraTexture & {view: RenderCamera})[] = [],
    usesCameraMasks = camera?.cullMask !== undefined, ambientInherited = false, emitLightIds = false,
    poseResources?: ReadonlyMap<string,string>, packed?: PackedGeometry,
    webSurfaces: readonly PackedWebSurface[] = []): CompiledRenderScene | undefined {
  const webTextures = webSurfaces.filter(page => page.spatial);
  for (const page of webTextures) {
    if (cameraTextures.some(texture => texture.id === page.id))
      throw Error(`webSurfaces: spatial web surface ${page.id} conflicts with a camera texture id`);
    if (!scene.materials?.length) throw Error(`webSurfaces: unused spatial web surface ${page.id}`);
  }
  const roomProbes=scene.reflectionProbes ?? [];
  if (roomProbes.length && !scene.materials?.some(material=>material.shader?.environmentLighting))
    throw Error('static reflection probes require at least one authored lit spatial material with environment lighting enabled');
  const authored = !!scene.bakedGI || !!roomProbes.length || !!textureBlits.length || !!scene.sky || !!scene.particles?.length || !!scene.fogVolumes?.length ||
    scene.lights !== undefined || !!scene.materials?.length ||
    usesCameraMasks || scene.instances.some(instance => instance.renderLayers !== undefined || instance.castShadow || instance.receiveShadow) ||
    scene.meshes.some(mesh => mesh.vertices.some(vertex => vertex.uv2 || vertex.normal));
  if (!authored && !forcedViewport && !ambient && camera?.exposure === undefined) return undefined;
  // A scene that used the flat renderer had automatic bounds framing.
  const fit = !authored && !camera && forcedViewport;
  const lo: Vec3 = [Infinity, Infinity, Infinity], hi: Vec3 = [-Infinity, -Infinity, -Infinity];
  root = realpathSync.native(resolve(root));
  const lights = scene.lights;
  const diffuse = bakeDiffuse(scene,transformPosition,normalTransform);
  if (scene.meshes.some(mesh => mesh.points) && lights?.some(light => light.type !== 'directional' && light.shadows))
    throw Error('point meshes cannot be combined with local-light shadows');
  const hasMaterialOutline = scene.materials?.some(material => material.toonOutline !== undefined);
  const hasBaseSampler = scene.materials?.some(material => material.baseSampler !== undefined);
  const hasMaterialMask = scene.materials?.some(material => material.alphaCutoff !== undefined);
  const hasMaterialInteriorInk = scene.materials?.some(material => material.toonInteriorInk !== undefined);
  const hasMaterialShader = scene.materials?.some(material => material.shader !== undefined);
  const wireframeMaterials = new Set(scene.materials?.filter(m => m.shader?.wireframe).map(m => m.path));
  const fragmentDepthMaterials = new Set(scene.materials?.filter(m=>m.shader?.fragmentDepth).map(m=>m.path));
  const instanceCustomMaterials = new Set(scene.materials?.filter(m => m.shader?.instanceCustom).map(m => m.path));
  if (fragmentDepthMaterials.size && scene.fogVolumes?.length)
    throw Error(`${scene.scene}: authored fragment DEPTH does not support volume fog`);
  const normalRoughness = scene.materials?.some(m => m.shader?.samplers?.some(s => s.color === 'normal_roughness')) ?? false;
  const sampleCoverage=scene.materials?.some(m=>m.shader?.colorPolicy?.samples) ?? false;
  const nonMix=scene.materials?.some(m=>m.shader?.colorPolicy && m.shader.colorPolicy.blend!=='blend_mix');
  if (nonMix && scene.fogVolumes?.length) throw Error(`${scene.scene}: non-mix spatial blend modes do not support volume fog`);
  if (sampleCoverage && (nonMix || scene.fogVolumes?.length || scene.particles?.length ||
      scene.meshes.some(mesh=>mesh.points) || hasMaterialOutline || scene.materials?.some(m=>
        m.shadowOnly || m.shader?.shadowToOpacity || m.shader?.stencil || m.shader?.wireframe ||
        m.shader?.fragmentDepth || m.shader?.depthPrepassAlpha || m.shader?.depthTestDisabled ||
        m.shader?.depthTestInverted || m.shader?.skinDiffusion ||
        m.shader?.samplers?.some(s=>['screen','depth','normal_roughness'].includes(s.color)))))
    throw Error(`${scene.scene}: spatial alpha-to-coverage needs a compatible color/ownership pass; incompatible material effects present`);
  const skinDiffusion=scene.materials?.some(m=>m.shader?.skinDiffusion) ?? false;
  if (skinDiffusion && (normalRoughness || scene.particles?.length || scene.meshes.some(m=>m.points) ||
      hasMaterialOutline || scene.materials?.some(m=>m.shadowOnly || m.shader?.shadowToOpacity ||
        m.shader?.stencil || m.shader?.wireframe || m.shader?.depthPrepassAlpha ||
        m.shader?.samplers?.some(s=>s.color==='depth'))))
    throw Error(`${scene.scene}: spatial skin diffusion cannot share the opaque pass with normal/depth readers, particles, points, outlines, shadow-only, stencil, wireframe or alpha depth prepass`);
  if (normalRoughness && (scene.fogVolumes?.length || scene.particles?.length ||
      scene.meshes.some(m => m.points) || hasMaterialOutline || scene.materials?.some(
        m => m.shadowOnly || m.shader?.shadowToOpacity || m.shader?.stencil || m.shader?.wireframe))) {
    throw Error(`${scene.scene}: spatial normal/roughness texture cannot be combined with fog, particles, points, outlines, shadow-only materials, stencil or wireframe`);
  }
  const stencilMaterials = (scene.materials ?? []).flatMap(material =>
    material.shader?.stencil ? [{path: material.path, stencil: material.shader.stencil,
      bits: material.stencilBits, occluded: material.shader.depthTestDisabled}] : []);
  if (stencilMaterials.length) {
    const bitMode=stencilMaterials.some(m=>m.bits);
    const writers = new Set(stencilMaterials.filter(({stencil}) => stencil.op === 'write').map(({stencil}) => stencil.ref));
    const depthFailWriters = new Set(stencilMaterials.filter(({stencil}) => stencil.op === 'write_depth_fail').map(({stencil}) => stencil.ref));
    const writtenBits=[...writers].reduce((bits,ref)=>bits|ref,0);
    if (bitMode && stencilMaterials.some(m=>!m.bits))
      throw Error(`${scene.scene}: stencilBits requires all stencil materials to opt in`);
    for (const {path, stencil, occluded} of stencilMaterials) {
      if (stencil.op==='write_depth_fail' && writers.has(stencil.ref))
        throw Error(`${path}: spatial stencil reference cannot mix ordinary and depth-fail writers`);
      if (stencil.op==='read' && (bitMode ? (stencil.ref & ~writtenBits)!==0 :
          !(occluded?depthFailWriters:writers).has(stencil.ref)))
        throw Error(`${path}: spatial stencil reader reference ${stencil.ref} has no matching authored writer`);
    }
    if (scene.fogVolumes?.length || scene.particles?.length || scene.meshes.some(mesh => mesh.points) ||
        lights?.some(light => light.type !== 'directional' && light.shadows) || hasMaterialOutline ||
        scene.materials?.some(m => m.shadowOnly || m.shader?.shadowToOpacity ||
          m.shader?.samplers?.some(s => s.color === 'screen' || s.color === 'depth'))) {
      throw Error(`${scene.scene}: spatial stencil cannot be combined with fog, particles, point meshes, local-light shadows, toonOutline, shadow-only materials, or spatial screen/depth textures`);
    }
  }
  const alphaPrepass=scene.materials?.some(m=>m.shader?.depthPrepassAlpha);
  if (alphaPrepass && (stencilMaterials.length || scene.fogVolumes?.length || normalRoughness ||
      scene.materials?.some(m=>m.shader?.samplers?.some(s=>s.color==='screen' || s.color==='depth'))))
    throw Error(`${scene.scene}: depth_prepass_alpha does not support stencil, fog or viewport snapshots`);
  const occlusionMeshes=new Set(scene.materials?.filter(m=>m.shader?.depthPrepassAlpha || m.shader?.depthTestInverted ||
    (m.shader?.depthTestDisabled && m.shader?.stencil?.op==='read')).map(m=>m.path));
  if (occlusionMeshes.size && scene.materials?.some(m=>!!m.shader?.colorPolicy?.samples))
    throw Error(`${scene.scene}: spatial occlusion does not support alpha-to-coverage sample ownership`);
  const depthReaders = new Set(scene.materials?.filter(m => m.shader?.samplers?.some(s => s.color === 'depth')).map(m => m.path));
  if (depthReaders.size && scene.fogVolumes?.length) throw Error('spatial hint_depth_texture does not support volume fog composition');
  const shaderMaterials = new Set(scene.materials?.filter(material => material.shader?.usesVertex).map(material => material.path));
  const modelMaterials = new Set(scene.materials?.filter(material =>
    material.shader?.usesVertex || material.shader?.fragmentModel ||
      (roomProbes.length && material.shader?.environmentLighting)).map(material => material.path));
  const models = new Map(scene.models.map(model => [model.path, model]));
  const meshes = new Map(scene.meshes.map(mesh => [mesh.path, mesh]));
  const collisionModes = new Map<string, boolean>();
  const collisionInstances = new Map(scene.instances.map(instance => [instance.id,instance]));
  let collisionCount = 0, collisionTriangles = 0;
  for (const emitter of scene.particles ?? []) for (const collider of emitter.colliders) {
    if (collider.shape !== 'model') continue;
    const instance = collisionInstances.get(collider.instance);
    if (!instance) throw Error(`particle collider references unknown scene instance ${collider.instance}`);
    const previous = collisionModes.get(collider.instance);
    if (previous !== undefined) {
      if (previous !== collider.deformed)
        throw Error(`particle collider ${collider.instance} must use the same deformed option in all emitters`);
      continue;
    }
    collisionModes.set(collider.instance, collider.deformed);
    let hasTriangles = false;
    for (const path of models.get(instance.model)!.meshes) {
      const mesh = meshes.get(path)!;
      if (!mesh.triangles.length) continue;
      hasTriangles = true;
      if (++collisionCount > maxParticleCollisionModels ||
          (collisionTriangles += mesh.triangles.length) > maxParticleCollisionTriangles)
        throw Error('particle model collider scene budget exceeded (16 meshes, 16384 triangles)');
      if (mesh.triangles.some(row => row.material !== undefined && shaderMaterials.has(row.material)))
        throw Error(`particle collider ${instance.id}: GPU vertex deformation is not supported`);
    }
    if (!hasTriangles) throw Error(`particle collider ${instance.id} has no triangles`);
  }
  const spatialBindings = (scene.materials ?? []).flatMap(material => material.shaderSamplerBindings ?? []);
  const spatialTexturePaths = spatialBindings.filter((binding): binding is string => typeof binding === 'string');
  const hasSurface = scene.materials?.some(material => material.surface !== undefined);
  const receivers = new Set(scene.materials?.filter(m => m.shadowOnly || m.shader?.shadowToOpacity).map(m => m.path));
  if (receivers.size && scene.fogVolumes?.length) throw Error('shadow compositing does not support volumetric fog');
  const hasTypedLight = emitLightIds || lights?.some(light => light.type !== 'directional' || light.shadows);
  const residentMaterials = new Set(scene.materials?.filter(material => material.baseTextureResidency === 'camera').map(material => material.path));
  const channelMaterials = new Map((scene.materials ?? []).flatMap(m => {
    const mask = m.vertexColorAsAlbedo ? 1 : m.shader?.vertexChannels;
    return mask ? [[m.path, mask] as const] : [];
  }));
  const hasBoneReaders=[...channelMaterials.values()].some(mask=>mask&boneMask);
  const feedbackMaterials = new Set(scene.materials?.filter(m => m.shader?.streamingLod).map(m=>m.path));
  const version = feedbackMaterials.size ? 19 : scene.materials?.some(m => m.shader?.depthTestDisabled) ? 18 :
    scene.bakedGI ? 17 : hasBoneReaders ? 16 : roomProbes.length ? 15 : wireframeMaterials.size || scene.materials?.some(m => m.shader?.shadowVertex) ?
    14 : channelMaterials.size ? 13 : residentMaterials.size ? 12 : scene.meshes.some(mesh => mesh.points) ? 11 :
    hasSurface || hasTypedLight || receivers.size || scene.instances.some(i => i.castShadow || i.receiveShadow) ? 10 :
    spatialBindings.length || usesCameraMasks || scene.instances.some(i => i.renderLayers !== undefined) ||
    camera?.exposure !== undefined || ambient || textureBlits.length || scene.sky || scene.particles?.length || scene.fogVolumes?.length ||
    lights?.some(light => light.type === 'directional' && light.angularDiameterDegrees !== undefined) ? 9 :
    modelMaterials.size ? 8 : hasMaterialShader ? 7 : hasMaterialMask || hasMaterialInteriorInk ? 6 :
    hasMaterialOutline || hasBaseSampler ? 5 : scene.materials?.some(material => material.fragment) ? 4 :
    scene.materials?.some(material => material.toonRamp) ? 3 : (lights?.length ?? 0) > 1 ? 2 : 1;
  const lines = [`DOMIRO_SCENE ${version}`];
  if (camera) lines.push(cameraRecord(camera));
  if (camera?.cullMask !== undefined) lines.push(`camera_mask ${camera.cullMask}`);
  if (camera?.exposure !== undefined) lines.push(`camera_exposure ${wireShaderNumber(camera.exposure)}`);
  if (camera?.ambient) lines.push(`camera_ambient ${Number(camera.ambient.enabled)} ${camera.ambient.source} ${camera.ambient.color!.join(' ')} ${camera.ambient.intensity}`);
  if (ambient) lines.push(`ambient ${Number(ambient.enabled)} ${ambient.source} ${ambient.color!.join(' ')} ${ambient.intensity}${ambientInherited ? ' INHERITED' : ''}`);
  if (lights?.length === 0) lines.push('light 0 1 0 1 1 1 0');
  else if (lights) for (const light of lights) {
    if (version < 10 && light.type === 'directional') {
      const size = light.angularDiameterDegrees === undefined ? '' : ` SIZE ${wireShaderNumber(light.angularDiameterDegrees)}`;
      lines.push(`light ${[...light.direction, ...light.color, light.intensity].join(' ')}${size}`);
      continue;
    }
    const fields = ['light3', Buffer.from(light.id,'utf8').toString('hex'), light.type,
      ...light.color, light.intensity, Number(light.shadows)];
    if (light.type === 'directional') fields.push(...light.direction,light.angularDiameterDegrees??0);
    else {
      fields.push(...light.position,light.range,light.decay);
      if (light.type === 'spot') fields.push(...light.direction,light.spotAngleDegrees,light.spotAttenuation);
    }
    lines.push(fields.join(' '));
  }
  const resources: RenderResource[] = [];
  const indexByPath = new Map<string, {index: number; width: number; height: number; format: DrawableFormat}>();
  const indexByContent = new Map<string, number>();
  const blitTargets = new Set(textureBlits.flatMap(pass => pass.targets));
  for (const material of scene.materials ?? []) {
    const path = material.surface?.normalTexture;
    if (path === undefined) continue;
    if (blitTargets.has(path) || drawableFormats.has(path)) {
      throw Error(`${path}: a normalTexture must be a static TGA, not a drawable or texture_blit target`);
    }
  }
  for (const path of spatialTexturePaths) {
    if (blitTargets.has(path)) throw Error(`${path}: a texture_blit target cannot also be a spatial sampler input`);
    if (drawableFormats.has(path)) throw Error(`${path}: a typed drawable cannot also be a spatial sampler input`);
  }
  const particleTexturePaths = new Set<string>();
  if (scene.particleDrawAssets?.length) {
    const materialPaths = new Set<string>();
    for (const asset of scene.particleDrawAssets) for (const mesh of asset.meshes) {
      for (const {material} of mesh.triangles) if (material !== undefined) materialPaths.add(material);
    }
    for (const material of scene.materials ?? []) if (materialPaths.has(material.path)) {
      if (residentMaterials.has(material.path)) throw Error(`${material.path}: camera texture residency is not supported for particle draw materials`);
      if (material.shader?.depthTestDisabled) throw Error(`${material.path}: depth_test_disabled is not supported for particle draw materials`);
      if (material.shader?.fragmentDepth) throw Error(`${material.path}: authored fragment DEPTH is not supported for particle draw materials`);
      if (material.shader?.colorPolicy) throw Error(`${material.path}: authored spatial blend/coverage is not supported for particle draw materials`);
      if (material.baseTexture !== undefined) particleTexturePaths.add(material.baseTexture);
      if (material.lightmap !== undefined) particleTexturePaths.add(material.lightmap);
      if (material.surface?.normalTexture !== undefined) particleTexturePaths.add(material.surface.normalTexture);
    }
  }
  for (const p of scene.particles ?? []) if (p.draw?.image !== undefined) particleTexturePaths.add(p.draw.image);
  for (const path of particleTexturePaths) {
    if (blitTargets.has(path)) throw Error(`${path}: a texture_blit target cannot also be a particle draw texture`);
    if (drawableFormats.has(path)) throw Error(`${path}: a typed drawable cannot also be a particle draw texture`);
  }
  const sealedPaths = new Set([...roomProbes.map(p=>p.radiance), ...spatialTexturePaths, ...particleTexturePaths,
    ...textureBlits.flatMap(pass => [...pass.sources, ...pass.targets])]);
  const assets = new Set<string>();
  let textureCount = 0;
  function diffuseTexture(image:DiffuseImage) {
    const hash=createHash('sha256').update(image.content).digest('hex');
    const output=`texture-${hash}.tga`;
    const stored=indexByContent.get(`gi:${hash}`);
    if(stored!==undefined) return stored;
    if(textureCount===1024 || (pixels+=image.width*image.height)>maximumPixels) throw Error('bakedGI scene texture budget exceeded');
    const index=textureCount++;
    indexByContent.set(`gi:${hash}`,index);
    if(!assets.has(output)) resources.push({path:output,content:image.content});
    assets.add(output);
    lines.push(`gi_texture ${output}`);
    return index;
  }
  const residentByContent = new Map<string, number>();
  let pixels = 0;
  const webSlots = new Map<string, number>();
  function packedWeb(id: string, where: string): number {
    const existing = webSlots.get(id);
    if (existing !== undefined) return existing;
    const page = webTextures.find(texture => texture.id === id);
    if (!page) throw Error(`${where}: unknown spatial web surface ${id}`);
    if (textureCount === 1024 || (pixels += page.width * page.height) > maximumPixels)
      throw Error('scene texture budget exceeded');
    const index = textureCount++;
    webSlots.set(id, index);
    lines.push(`web_texture ${id} ${page.width} ${page.height}`);
    return index;
  }
  const cameraSlots = new Map<string, number>();
  function packedCamera(id: string, where: string): number {
    const existing = cameraSlots.get(id);
    if (existing !== undefined) return existing;
    const entry = cameraTextures.find(texture => texture.id === id);
    if (!entry) throw Error(`${where}: unknown camera texture ${id}`);
    if (textureCount === 1024 || (pixels += entry.width * entry.height) > maximumPixels) {
      throw Error('scene texture budget exceeded');
    }
    const index = textureCount++;
    cameraSlots.set(id, index);
    const {view} = entry;
    const a = view.ambient;
    const environment = a ? ` AMBIENT ${Number(a.enabled)} ${a.source} ${a.color!.join(' ')} ${a.intensity}` : '';
    lines.push(`camera_texture ${id} ${entry.width} ${entry.height} ${view.cullMask ?? 0xffff_ffff} ${view.exposure ?? 1} ${cameraRecord(view).slice(7)}${environment}`);
    return index;
  }
  function packedTexture(path: string, probeId?: string) {
    const existing = indexByPath.get(path);
    if (existing !== undefined) return existing;
    const texture = readTexture(root, path);
    if (probeId !== undefined && (texture.width!==64 || texture.height!==512 ||
        texture.content.length!==18+64*512*4 || texture.content[0]!==0 || texture.content[2]!==2 ||
        texture.content[16]!==32 || texture.content[17]!==0x28))
      throw Error(`${probeId}: expected a 64 × 512 RGBE atlas from domiro bake reflection`);
    const drawable = drawableFormats.get(path);
    // Hash the stored representation. A reflection atlas has its own exact layout.
    if (probeId === undefined) texture.content = compactTga(texture.content);
    const output = `texture-${createHash('sha256').update(texture.content).digest('hex')}.tga`;
    const sealed = sealedPaths.has(path);
    let index = sealed ? undefined : indexByContent.get(output);
    if (index === undefined) {
      if (textureCount === 1024 || (pixels += texture.pixels) > maximumPixels) throw Error('scene texture budget exceeded');
      index = textureCount++;
      // Equal seed bytes do not alias two drawable textures named by distinct paths.
      if (!sealed) indexByContent.set(output, index);
      if (!assets.has(output)) resources.push({path: output, content: texture.content});
      assets.add(output);
      lines.push(`${sealed ? 'sealed_texture' : 'texture'} ${output}`);
      if (drawable) lines.push(`drawable_format ${index} ${drawable.format}${drawable.initialColor ?
        ` seed ${drawable.initialColor.map(wireShaderNumber).join(' ')}` : ''}`);
    }
    const packed = {index, width: texture.width, height: texture.height, format: drawable?.format ?? 'rgba8' as const};
    indexByPath.set(path, packed);
    return packed;
  }
  for (const probe of roomProbes) {
    if (drawableFormats.has(probe.radiance) || blitTargets.has(probe.radiance))
      throw Error(`${probe.id}: room reflection radiance must be immutable`);
    const atlas=packedTexture(probe.radiance,probe.id);
    const bounds=[...probe.min,...probe.max].map(wireShaderNumber).join(' ');
    lines.push(`reflection_probe ${probe.id} ${bounds} ${atlas.index}`);
  }
  function packedResidentTexture(path: string, streaming=false): number {
    if (blitTargets.has(path) || drawableFormats.has(path))
      throw Error(`${path}: camera texture residency requires an immutable TGA, not a drawable or texture_blit target`);
    const texture = readTexture(root, path);
    if (Math.max(texture.width, texture.height) > 2048)
      throw Error(`${path}: camera-resident texture exceeds 2048×2048`);
    texture.content = compactTga(texture.content);
    const output = `texture-${createHash('sha256').update(texture.content).digest('hex')}.tga`;
    const key=streaming ? `feedback:${output}` : output;
    const existing = residentByContent.get(key);
    if (existing !== undefined) return existing;
    if (residentByContent.size === 32 || textureCount === 1024 || (pixels += texture.pixels) > maximumPixels)
      throw Error('camera texture residency exceeds the 32-slot or scene texture budget');
    const index = textureCount++;
    residentByContent.set(key, index);
    if (!assets.has(output)) resources.push({path: output, content: texture.content});
    assets.add(output);
    lines.push(`${streaming ? 'feedback_texture' : 'resident_texture'} ${output}`);
    return index;
  }
  const materialIndices = new Map<string, number>();
  const materials = ['material opaque 1 1 1 1 -1 -1'];
  const packShader = createShaderPacker(root, shaderOptions,
    {sky: skyShaderWrapper, particles: particleWrapper, fog: fogShaderWrapper, texture_blit: blitShaderWrapper},
    normalRoughness || skinDiffusion, !!roomProbes.length, sampleCoverage);
  const shaderResources = new Map<string, RenderResource>();
  function addShaderResource(resource: RenderResource) {
    if (!shaderResources.has(resource.path) && shaderResources.size === 16) throw Error('scene supports at most 16 distinct shader programs');
    shaderResources.set(resource.path, resource);
  }
  if (scene.sky) {
    const resource = packShader(scene.sky, 'sky');
    addShaderResource(resource);
    const uniforms = scene.sky.uniforms.filter(uniform => uniform.scope === 'material');
    const values = uniforms.flatMap(uniform => uniform.value.map(wireShaderNumber));
    lines.push(`sky ${[resource.path, uniforms.length, ...values].join(' ')}`);
  }
  for (const material of scene.materials ?? []) {
    if (materials.length === 65_536) throw Error('scene material budget exceeded');
    materialIndices.set(material.path, materials.length);
    const ramp = material.toonRamp;
    const suffix = ramp ? ` toon ${ramp.length} ${ramp.flatMap(({threshold, color}) => [Math.fround(threshold), ...color.map(Math.fround)]).join(' ')}` : '';
    const fragment = material.fragment;
    const program = fragment ? ` frag ${fragment.length} ${fragment.map(node =>
      node[0] === 'constant' ? `constant ${node.slice(1).map(value => Math.fround(Number(value)).toPrecision(9)).join(' ')}` :
        node.join(' ')).join(' ')}` : '';
    const outline = material.toonOutline ?
      ` outline ${[material.toonOutline.thickness, ...material.toonOutline.color].map(Math.fround).join(' ')}` : '';
    const sampler = material.baseSampler;
    const baseSampling = sampler ? ` BASE_SAMPLER ${sampler.wrapS} ${sampler.wrapT} ${sampler.minFilter} ${sampler.magFilter}` : '';
    const mask = material.alphaCutoff === undefined ? '' : ` MASK ${material.alphaCutoff}`;
    const ink = material.toonInteriorInk;
    const inkFields = ink ? ` INK ${[ink.widthPx, ...ink.color, ink.creaseDegrees].map(Math.fround).join(' ')} ${Number(ink.materialBoundary)}` : '';
    let shaderFields = '';
    if (material.shader) {
      const resource = packShader(material.shader, 'spatial');
      const {uniforms} = material.shader;
      addShaderResource(resource);
      const values = uniforms.flatMap(uniform => uniform.value.map(wireShaderNumber));
      shaderFields = ` SHADER ${[resource.path, uniforms.length, ...values].join(' ')}`;
      const samplerBindings = material.shaderSamplerBindings ?? [];
      if (samplerBindings.length !== (material.shader.samplers?.length ?? 0)) {
        throw Error(`${material.path}: spatial sampler bindings differ from shader reflection`);
      }
      if (samplerBindings.length) {
        const slots = samplerBindings.map((binding, i) => {
          if (binding === null) {
            const role = material.shader!.samplers![i]!.color;
            if (role !== 'screen' && role !== 'depth' && role !== 'normal_roughness') throw Error(`${material.path}: invalid implicit viewport sampler`);
            return role;
          }
          return typeof binding === 'string' ? packedTexture(binding).index :
            'residentTexture' in binding ? packedResidentTexture(binding.residentTexture, true) :
            'webSurface' in binding ? packedWeb(binding.webSurface, material.path) :
            packedCamera(binding.cameraTexture, material.path);
        });
        shaderFields += ` SAMPLERS ${slots.length} ${slots.join(' ')}`;
      }
      if (material.shader.depthTestDisabled) shaderFields += ' DEPTH_TEST_DISABLED';
      if (material.shader.fragmentDepth) shaderFields += ' FRAGMENT_DEPTH';
      if (material.shader.vertexLighting) shaderFields += ' VERTEX_LIGHTING';
      if (material.shader.instanceCustom) shaderFields += ' INSTANCE_CUSTOM';
      if (material.shader.fogOverride) shaderFields += ' FOG_OVERRIDE';
      if (material.shader.colorPolicy) {
        const {blend, flags, samples} = material.shader.colorPolicy;
        shaderFields += ` SPATIAL_COVERAGE ${blend} ${flags} ${samples}`;
      }
      const occlusion=material.stencilBits?'bits':material.shader.stencil?.op==='write_depth_fail'?'depth_fail':
        material.shader.depthTestInverted?'inverted':material.shader.depthTestDisabled && material.shader.stencil?.op==='read'?'occluded_read':
        material.shader.depthPrepassAlpha?'alpha_prepass':undefined;
      if (occlusion) shaderFields+=` OCCLUSION ${occlusion}`;
    }
    const baseIndex = material.baseTexture === undefined ? -1 :
      residentMaterials.has(material.path) ? packedResidentTexture(material.baseTexture) : packedTexture(material.baseTexture).index;
    const bakeIndex = material.lightmap === undefined ? -1 : packedTexture(material.lightmap).index;
    const surface = material.surface;
    const surfaceFields = surface ? ` SURFACE ${surface.normalTexture === undefined ? -1 : packedTexture(surface.normalTexture).index} ${
      [surface.normalScale, surface.anisotropy, ...surface.anisotropyFlow, surface.roughness, surface.clearcoat, surface.clearcoatRoughness]
        .map(value => wireShaderNumber(Math.fround(value))).join(' ')}` : '';
    const t = surface?.transmittance;
    const transmissionFields = t ? ` TRANSMITTANCE ${[...t.color,t.amount,t.depth,t.boost]
      .map(value=>wireShaderNumber(Math.fround(value))).join(' ')}` : '';
    const vertexColor = material.vertexColorAsAlbedo ? ' VERTEX_COLOR_AS_ALBEDO' : '';
    const receiver = material.shadowOnly ? ' SHADOW_ONLY' : '';
    materials.push(`material ${material.alphaMode} ${material.baseColorFactor.join(' ')} ${baseIndex} ${bakeIndex}${suffix}${program}${outline}${baseSampling}${mask}${inkFields}${surfaceFields}${transmissionFields}${receiver}${shaderFields}${vertexColor}`);
  }
  for (const page of webTextures)
    if (!webSlots.has(page.id)) throw Error(`webSurfaces: unused spatial web surface ${page.id}`);
  const imageSlots = new Map<string, number>();
  for (const p of scene.particles ?? []) {
    const path = p.draw?.image;
    if (path === undefined || imageSlots.has(path)) continue;
    if (materials.length === 65_536) throw Error('scene material budget exceeded');
    imageSlots.set(path, materials.length);
    materials.push(`material blend 1 1 1 1 ${packedTexture(path).index} -1`);
  }
  const giSlots=new Map<string,Map<number,number>>();
  for(const instance of scene.instances) {
    const dynamic=instance.bakedGI==='dynamic';
    const image=dynamic?diffuse.grid:diffuse.maps.get(instance.id);
    if (!image) continue;
    const tex=diffuseTexture(image), slots=new Map<number,number>();
    giSlots.set(instance.id,slots);
    const grid=scene.bakedGI?.probes;
    const mode=dynamic?`grid ${[...grid!.min,...grid!.max,...grid!.dimensions].map(wireShaderNumber).join(' ')}`:'uv2';
    for(const path of models.get(instance.model)!.meshes) for(const row of meshes.get(path)!.triangles) {
      const slot=row.material===undefined?0:materialIndices.get(row.material)!;
      if(slots.has(slot))continue;
      if(materials.length===65_536)throw Error('bakedGI scene material budget exceeded');
      const words=materials[slot]!.split(' ');
      words[7]=String(tex);
      slots.set(slot,materials.length);
      materials.push(`${words.join(' ')} BAKED_GI ${mode}`);
    }
  }
  lines.push(...materials);
  for (const pass of textureBlits) {
    const resource = packShader(pass.shader, 'texture_blit');
    addShaderResource(resource);
    lines.push(textureBlitRecord(pass,resource.path,packedTexture));
  }
  if (scene.particles?.length) {
    const {rows, resources: programs} = packParticles(scene.particles, shader => packShader(shader, 'particles'));
    for (const program of programs) addShaderResource(program);
    lines.push(...rows);
    const drawIndices = new Map<string, number>();
    for (const [index, asset] of (scene.particleDrawAssets ?? []).entries()) {
      drawIndices.set(asset.path, index);
      lines.push(`particle_draw_mesh ${index}`);
      for (const mesh of asset.meshes) {
        const at = `particle draw: ${mesh.path}`;
        const corners = mesh.vertices.map(vertex =>
          [...vertex.position, ...(vertex.normal ?? zeroNormal), ...vertex.uv, ...(vertex.uv2 ?? [0, 0])]
            .map(value => finiteFloat(value, at)).join(' '));
        for (const {indices, material} of mesh.triangles) {
          if (material !== undefined && depthReaders.has(material))
            throw Error(`${at}: particle draw does not support viewport depth sampling`);
          if (material !== undefined && feedbackMaterials.has(material))
            throw Error(`${at}: particle draw cannot use STREAMING_LOD`);
          const slot = material === undefined ? 0 : materialIndices.get(material)!;
          lines.push(`particle_draw_tri ${index} ${slot} ${indices.map(i => corners[i]).join(' ')}`);
        }
      }
    }
    for (const p of scene.particles) {
      if (p.trail?.material !== undefined)
        lines.push(`particle_trail_material ${p.id} ${materialIndices.get(p.trail.material)!}`);
      const path = p.draw?.model ?? p.draw?.mesh;
      if (path !== undefined) lines.push(`particle_draw ${p.id} model ${drawIndices.get(path)}`);
      else if (p.draw?.image !== undefined) lines.push(`particle_draw ${p.id} image ${imageSlots.get(p.draw.image)}`);
    }
  }
  if (scene.fogVolumes?.length) {
    const {rows, resources: programs} = packFogVolumes(scene.fogVolumes, shader => packShader(shader, 'fog'));
    for (const program of programs) addShaderResource(program);
    lines.push(...rows);
  }
  resources.push(...shaderResources.values());

  const animated = new Set(bindings.map(({instance, mesh}) => JSON.stringify([instance, mesh])));
  const skinResources=hasBoneReaders?new Map(bindings.map(b=>[JSON.stringify([b.instance,b.mesh]),b.resource])):undefined;
  const skinPalettes=hasBoneReaders?new Map<string,Map<string,number>>():undefined;
  const paletteFor=(instance:string,path:string) => {
    const resource=skinResources?.get(JSON.stringify([instance,path]));
    if (!resource) return undefined;
    const cached=skinPalettes!.get(resource);
    if (cached) return cached;
    const content=poseResources?.get(resource);
    if (!content) throw Error(`${instance}/${path}: bone shader inputs require the compiled pose resource`);
    const joints: unknown=JSON.parse(content).rig?.joints;
    if (!Array.isArray(joints)) throw Error(`${instance}/${path}: expected rig.joints for bone shader inputs`);
    const palette=new Map<string,number>();
    joints.forEach((joint,index)=>{
      if (typeof joint?.id!=='string' || !joint.id || palette.has(joint.id))
        throw Error(`${instance}/${path}: invalid or duplicate rig joint for bone shader inputs`);
      palette.set(joint.id,index);
    });
    skinPalettes!.set(resource,palette);
    return palette;
  };
  let triangles = 0;
  let modelCount = 0;
  let activeChannels = 0;
  let drawIndex = 0;
  const templates = new Map<object,string>();
  // Keep the same traversal as AppPack's position-only scene; pose ranges address these rows by index.
  for (const instance of scene.instances) {
    for (const path of models.get(instance.model)!.meshes) {
      const mesh = meshes.get(path)!;
      const rows = meshDrawRows(mesh);
      let boneVertices: Map<string,ReturnType<typeof skinTuple> | undefined> | undefined;
      if (mesh.points && instance.castShadow) throw Error(`${instance.id}/${path}: point meshes cannot cast triangle shadows`);
      if (mesh.points && rows.some(({material})=>material !== undefined &&
          scene.materials?.some(m=>m.path===material && m.shader?.vertexLighting)))
        throw Error(`${instance.id}/${path}: vertex_lighting requires triangle meshes`);
      const collisionPose = collisionModes.get(instance.id);
      if (collisionPose !== undefined && mesh.triangles.length)
        lines.push(`particle_collision_model ${instance.id} ${triangles} ${mesh.triangles.length} ${Number(collisionPose)} ${instance.transform.join(' ')}`);
      triangles += rows.length;
      if (triangles > 1_000_000) throw Error('scene draw row budget exceeded');
      const at = `${instance.id}/${path}`;
      if ((mesh.points || instance.castShadow || instance.receiveShadow) &&
          rows.some(({material})=>material!==undefined && occlusionMeshes.has(material)))
        throw Error(`${at}: occlusion materials require triangles without castShadow or receiveShadow`);
      if (instance.castShadow && rows.some(({material}) => material !== undefined && wireframeMaterials.has(material)))
        throw Error(`${at}: wireframe cannot cast triangle shadows`);
      if ((mesh.points || instance.castShadow || instance.receiveShadow) &&
          rows.some(({material}) => material !== undefined && fragmentDepthMaterials.has(material)))
        throw Error(`${at}: authored fragment DEPTH requires triangles without castShadow or receiveShadow`);
      if (rows.some(({material}) => material && receivers.has(material)) && (mesh.points || instance.castShadow || !instance.receiveShadow))
        throw Error(`${at}: shadow compositor requires triangle mesh with receiveShadow and without castShadow`);
      const dynamic = animated.has(JSON.stringify([instance.id, path]));
      const hasLocal = rows.some(({material}) => material !== undefined && shaderMaterials.has(material));
      const hasModel = rows.some(({material}) => material !== undefined && modelMaterials.has(material));
      const model = hasModel ? modelCount++ : -1;
      if (hasModel) {
        const custom = instance.instanceCustom;
        const readsCustom = custom && rows.some(({material}) => material !== undefined && instanceCustomMaterials.has(material));
        lines.push(`shader_model ${instance.transform.join(' ')}${readsCustom ? ` INSTANCE_CUSTOM ${custom.map(wireShaderNumber).join(' ')}` : ''}`);
      }
      const block = rows.length && packed ? packed.block(drawIndex++) : undefined;
      const firstBatch = lines.length;
      let batchCount = 0, batchMaterial = -1, batchMask = 0;
      const flush = () => {
        if (!batchCount) return;
        const shadows = Number(!!instance.castShadow) | (Number(!!instance.receiveShadow)<<1);
        lines.push(`indexed ${batchCount} ${batchMaterial} ${instance.renderLayers ?? 1} ${shadows} ${batchMask}`);
        batchCount = 0;
        batchMask = 0;
      };
      const local = hasLocal && !block ? mesh.vertices.map(vertex =>
        [...vertex.position, ...(vertex.normal ?? zeroNormal)].map(value => finiteFloat(value, at)).join(' ')) : [];
      const toNormal = !dynamic && mesh.vertices.some(vertex => vertex.normal) ? normalTransform(instance.transform) : undefined;
      const positions: number[][] | undefined = fit ? [] : undefined;
      const corners = mesh.vertices.map(vertex => {
        const position = transformPosition(instance.transform, vertex.position, at).map(value => finiteFloat(value, at));
        positions?.push(position);
        const normal = vertex.normal && toNormal ? toNormal(vertex.normal, at) : zeroNormal;
        const uv = [...vertex.uv, ...(vertex.uv2 ?? [0, 0])].map(value => finiteFloat(value, at));
        return block ? '' : [...position, ...normal, ...uv].join(' ');
      });
      for (const {indices: slots, material, pointCount} of rows) {
        if (pointCount !== undefined && material !== undefined && residentMaterials.has(material))
          throw Error(`${at}: point geometry cannot use a camera-resident base texture`);
        const indices = pointCount === undefined ? slots : slots.slice(0, pointCount);
        if (positions) for (const i of indices) for (let axis = 0; axis < 3; axis++) {
          lo[axis] = Math.min(lo[axis], positions[i][axis]);
          hi[axis] = Math.max(hi[axis], positions[i][axis]);
        }
        const authoredSlot = material === undefined ? 0 : materialIndices.get(material)!;
        const index = giSlots.get(instance.id)?.get(authoredSlot) ?? authoredSlot;
        const payload = !block && material !== undefined && modelMaterials.has(material)
          ? ` MODEL ${model}${shaderMaterials.has(material) ? ` ${indices.map(i => local[i]).join(' ')}` : ''}` : '';
        const layers = instance.renderLayers === undefined ? '' : ` LAYERS ${instance.renderLayers}`;
        const shadow = instance.castShadow || instance.receiveShadow ?
          ` SHADOW ${Number(!!instance.castShadow)} ${Number(!!instance.receiveShadow)}` : '';
        const wanted = material === undefined ? 0 : channelMaterials.get(material) ?? 0;
        let mask = 0, attributes = '';
        if (wanted) for (const [lane,name] of meshVertexChannels.entries()) {
          if (!(wanted & (1<<lane))) continue;
          const base = lane === 0 ? 1 : 0;
          if (!indices.some(i=>mesh.vertices[i]![name]?.some(x=>x!==base))) continue;
          mask |= 1<<lane;
          if (block) continue;
          for (const i of indices) {
            const value = mesh.vertices[i]![name];
            attributes += value ? ` ${value.map(wireShaderNumber).join(' ')}` :
              lane === 0 ? ' 1 1 1 1' : ' 0 0 0 0';
          }
        }
        if (wanted&boneMask) {
          boneVertices ??= new Map();
          const tuples=indices.map(i=>{
            const vertex=mesh.vertices[i]!, id=vertex.sourceVertexId;
            if (!boneVertices!.has(id)) {
              const weights=vertex.weights;
              boneVertices!.set(id,weights && Object.keys(weights).length ?
                skinTuple(weights,paletteFor(instance.id,path),`${at}/${id}`) : undefined);
            }
            return boneVertices!.get(id);
          });
          if (block) {
            block.bones ??= new Map();
            tuples.forEach((tuple,i)=>{ if(tuple) block.bones!.set(indices[i]!,tuple); });
          }
          for (let lane=0;lane<2;++lane) if ((wanted & (1<<(5+lane))) && tuples.some(x=>x?.[lane]?.some(Boolean))) {
            mask |= 1<<(5+lane);
            if (!block) for (const tuple of tuples) attributes+=tuple ? ` ${tuple[lane]!.join(' ')}` : noSkinTuple;
          }
        }
        activeChannels |= mask;
        if (block) {
          if (index!==batchMaterial) flush();
          batchMaterial=index;
          batchCount++;
          batchMask|=mask;
          block.lanes|=mask;
          continue;
        }
        const primitive = pointCount === undefined ? 'triangle' : `points ${pointCount}`;
        lines.push(`${primitive} ${index} ${indices.map(i => corners[i]).join(' ')}${payload}${layers}${shadow}${mask ? ` ATTRS ${mask}${attributes}` : ''}`);
      }
      flush();
      if (block && lines.length-firstBatch>1) {
        // Only fold byte-identical spans. GI clones, layers, shadow switches
        // and per-palette attribute changes must not inherit another draw.
        const sequence=lines.slice(firstBatch).join('\n');
        const first=templates.get(block);
        if(first===undefined) templates.set(block,sequence);
        else if(first===sequence) {
          lines.length=firstBatch;
          lines.push('indexed_repeat');
        }
      }
    }
  }
  const usedLanes=activeChannels.toString(2).replaceAll('0','').length;
  if (triangles*3*usedLanes > 4_194_304)
    throw Error('scene vertex channel budget exceeded');
  if (fit && triangles) {
    const verticalSize = Math.max(0.001, (hi[0] - lo[0]) * fit.height / fit.width, hi[1] - lo[1]) / 0.9;
    const distance = Math.max(5, verticalSize, hi[2] - lo[2], Math.abs(hi[2]) * 1e-5);
    const target: Vec3 = [(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2];
    lines.splice(1, 0, cameraRecord({ projection: 'orthographic', verticalSize, target,
      eye: [target[0], target[1], hi[2] + distance], near: 0.1, far: 4 * distance }));
  }
  return {path: 'scene.draw', content: `${lines.join('\n')}\n`, resources, materialSlots: materialIndices,
    ...(hasMaterialOutline ? {materialOutline: true} : {}), ...(hasMaterialMask ? {materialMask: true} : {}),
    ...(hasMaterialInteriorInk ? {materialInteriorInk: true} : {}), ...(hasMaterialShader ? {materialShader: true} : {}),
    ...(residentMaterials.size || feedbackMaterials.size ? {textureResidency: true} : {})};
}
