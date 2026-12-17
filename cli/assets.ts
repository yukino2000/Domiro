import { createHash } from 'node:crypto';
import { readFileSync, realpathSync, statSync } from 'node:fs';
import { isAbsolute, relative, resolve, sep } from 'node:path';
import { decodeMesh } from './mesh-codec';
import { triangulate, type TriangleIndices, type Vec2, type Vec3 } from './asset-triangulation';
import { compileLights, compileMaterial, unitVector, type RenderLight, type RenderMaterial } from './render-materials';
import { applyShaderUniformOverrides, createShaderInspector, type CompiledShader, type ShaderToolOptions } from './render-shader';
import { inspectParticles, type ParticleEmitter } from './render-particles';
import { inspectFogVolumes, type CompiledFogVolume } from './fog-scene';
import { parseShaderGlobals } from './shader-host-properties';
import { readBakedGI, type BakedGIRole, type BakedGISettings } from './baked-gi';

type AssetFile = { path: string; absolute: string };
/** Row-major affine matrix mapping model coordinates into right-handed Y-up world coordinates. */
export type AffineTransform = readonly [
  number, number, number, number,
  number, number, number, number,
  number, number, number, number,
];
type Instance = Readonly<{ id: string; model: string; parent?: string;
  renderLayers?: number;
  instanceCustom?: readonly [number, number, number, number];
  castShadow?: boolean; receiveShadow?: boolean;
  bakedGI?: BakedGIRole;
  /** Resolved model-to-world affine, including all ancestors. */
  transform: AffineTransform;
  /** Authored model-to-parent affine for a child occurrence. */
  localTransform?: AffineTransform;
}>;
type Model = { path: string; meshes: string[] };
export const meshVertexChannels = ['color', 'custom0', 'custom1', 'custom2', 'custom3'] as const;
type MeshVertexChannels = Partial<Record<typeof meshVertexChannels[number], [number, number, number, number]>>;
type SourceVertex = MeshVertexChannels & {
  position: Vec3;
  weights?: Readonly<Record<string, number>>;
  morphs?: Readonly<Record<string, Vec3>>;
  morphNormals?: Readonly<Record<string, Vec3>>;
};
type CornerAttributes = MeshVertexChannels & { uv: Vec2; uv2?: Vec2; normal?: Vec3 };
type RenderVertex = SourceVertex & CornerAttributes & { sourceVertexId: string };
type RenderTriangle = { faceId: string; indices: TriangleIndices; material?: string };
type RenderMesh = {
  path: string;
  sourceVertexCount: number;
  faceCount: number;
  vertices: RenderVertex[];
  triangles: RenderTriangle[];
  points?: { reference?: string; material?: string };
};
const sourceVertexFields = ['id', 'position', 'weights', 'morphs', 'morphNormals', ...meshVertexChannels];
const meshCornerFields = ['vertex', 'uv', 'uv2', 'normal', ...meshVertexChannels];
/** Pose and ownership keep the existing fixed-width row indices. A point row
 * packs up to three source vertices; padding is never submitted to raster. */
export function meshDrawRows(mesh: RenderMesh): {indices: TriangleIndices; material?: string; pointCount?: number}[] {
  if (!mesh.points) return mesh.triangles;
  const rows = [];
  for (let i = 0; i < mesh.vertices.length; i += 3) {
    const count = Math.min(3, mesh.vertices.length - i);
    rows.push({indices: [i, count >= 2 ? i + 1 : i, count === 3 ? i + 2 : i] as TriangleIndices,
      material: mesh.points.material, pointCount: count});
  }
  return rows;
}
type ParticleDrawAsset = { path: string; meshes: RenderMesh[] };

type MaterialBinding = { reference: string; where: string; uv2: boolean; first: number; end: number };
type MeshDerivation = { render: RenderMesh; bindings: MaterialBinding[] };
type MeshCacheEntry = { digest: string; sourceBytes: number; derived: MeshDerivation };
type MeshBuildStats = { tessellatedMeshes: number; reusedMeshes: number };
type MeshCacheLimits = { maxEntries?: number; maxSourceBytes?: number };
export type MeshBuildSession = { readonly lastStats: Readonly<MeshBuildStats> };
type MeshCache = {
  root: string;
  entries: Map<string, MeshCacheEntry>;
  maxEntries: number;
  maxSourceBytes: number;
  sourceBytes: number;
  stats: MeshBuildStats;
};

const meshCaches = new WeakMap<MeshBuildSession, MeshCache>();

/** Retains only in-process derivations for one canonical root. The byte limit counts
 *  input bytes retained by identity, not JS heap or the size of an inspected scene. */
export function createMeshBuildSession(root: string, {maxEntries = 128, maxSourceBytes = 16 * 1024 * 1024}: MeshCacheLimits = {}): MeshBuildSession {
  if (![maxEntries, maxSourceBytes].every(limit => Number.isSafeInteger(limit) && limit >= 0)) {
    throw Error('mesh cache limits must be nonnegative safe integers');
  }
  const cache: MeshCache = {
    root: canonicalRoot(root), entries: new Map(), maxEntries, maxSourceBytes, sourceBytes: 0,
    stats: {tessellatedMeshes: 0, reusedMeshes: 0},
  };
  const session: MeshBuildSession = {get lastStats() { return {...cache.stats}; }};
  meshCaches.set(session, cache);
  return session;
}

function freezeDerivation(value: object): void {
  // Derived objects originate here (not in caller data), and can share attribute tuples.
  for (const child of Object.values(value)) {
    if (child !== null && typeof child === 'object' && !Object.isFrozen(child)) freezeDerivation(child);
  }
  Object.freeze(value);
}

export type SceneInspection = {
  projectId: string;
  scene: string;
  coordinateSystem: 'right-handed-y-up';
  pose: 'rest';
  counts: {
    instances: number;
    models: number;
    meshes: number;
    sourceVertices: number;
    faces: number;
    renderVertices: number;
    triangles: number;
  };
  instances: Instance[];
  models: Model[];
  meshes: RenderMesh[];
  materials?: RenderMaterial[];
  lights?: RenderLight[];
  sky?: CompiledShader;
  reflectionProbes?: {id:string; min:Vec3; max:Vec3; radiance:string}[];
  bakedGI?: BakedGISettings;
  particles?: ParticleEmitter[];
  particleDrawAssets?: ParticleDrawAsset[];
  fogVolumes?: CompiledFogVolume[];
};

const decoder = new TextDecoder('utf-8', {fatal: true});
const message = (error: unknown): string => error instanceof Error ? error.message : String(error);
const identity = Object.freeze<AffineTransform>([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0]);

function fail(where: string, reason: string): never {
  throw Error(`${where}: ${reason}`);
}

function record(value: unknown, where: string, keys?: readonly string[]): Record<string, unknown> {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) fail(where, 'expected an object');
  const result = value as Record<string, unknown>;
  if (keys) for (const key of Object.keys(result)) {
    if (!keys.includes(key)) fail(where, `unsupported field ${JSON.stringify(key)}`);
  }
  return result;
}

function text(value: unknown, where: string): string {
  if (typeof value !== 'string' || !value.trim()) fail(where, 'expected a non-empty string');
  return value;
}

function stableId(value: unknown, where: string): string {
  if (typeof value !== 'string' || !value.length || value.trim() !== value || /[\u0000-\u001f\u007f]/.test(value)) {
    fail(where, 'expected a non-empty ID without surrounding whitespace or control characters');
  }
  return value;
}

function list(value: unknown, where: string): unknown[] {
  if (!Array.isArray(value)) fail(where, 'expected an array');
  return value;
}

function vector(value: unknown, size: 2, where: string): Vec2;
function vector(value: unknown, size: 3, where: string): Vec3;
function vector(value: unknown, size: 4, where: string): [number, number, number, number];
function vector(value: unknown, size: 2 | 3 | 4, where: string): Vec2 | Vec3 | [number, number, number, number] {
  if (!Array.isArray(value) || value.length !== size ||
      !value.every(part => typeof part === 'number' && Number.isFinite(part))) {
    fail(where, `expected ${size} finite numbers`);
  }
  return value as Vec2 | Vec3 | [number, number, number, number];
}

function compileTransform(value: unknown, where: string): AffineTransform {
  if (value === undefined) return identity;
  const {translation, rotation, scale} = record(value, where, ['translation', 'rotation', 'scale']);
  const [tx, ty, tz] = translation === undefined ? [0, 0, 0] : vector(translation, 3, `${where}.translation`);
  const [sx, sy, sz] = scale === undefined ? [1, 1, 1] : vector(scale, 3, `${where}.scale`);
  if (sx <= 0 || sy <= 0 || sz <= 0) fail(`${where}.scale`, 'expected strictly positive components');
  if (rotation === undefined) return [sx, 0, 0, tx, 0, sy, 0, ty, 0, 0, sz, tz];

  const [rx, ry, rz, rw] = vector(rotation, 4, `${where}.rotation`);
  const max = Math.max(Math.abs(rx), Math.abs(ry), Math.abs(rz), Math.abs(rw));
  if (max === 0) fail(`${where}.rotation`, 'expected a nonzero quaternion [x,y,z,w]');
  const qx = rx / max, qy = ry / max, qz = rz / max, qw = rw / max;
  const norm = Math.hypot(qx, qy, qz, qw);
  const x = qx / norm, y = qy / norm, z = qz / norm, w = qw / norm;
  const result: AffineTransform = [
    (1 - 2 * (y*y + z*z)) * sx, 2 * (x*y - z*w) * sy, 2 * (x*z + y*w) * sz, tx,
    2 * (x*y + z*w) * sx, (1 - 2 * (x*x + z*z)) * sy, 2 * (y*z - x*w) * sz, ty,
    2 * (x*z - y*w) * sx, 2 * (y*z + x*w) * sy, (1 - 2 * (x*x + y*y)) * sz, tz,
  ];
  if (!result.every(Number.isFinite)) fail(where, 'transform exceeds the finite numeric range');
  return result;
}

/** Apply the resolved affine without changing the shared mesh. */
export function transformPosition(transform: AffineTransform, [x, y, z]: Vec3, where = 'instance transform'): Vec3 {
  const world: Vec3 = [
    transform[0] * x + transform[1] * y + transform[2] * z + transform[3],
    transform[4] * x + transform[5] * y + transform[6] * z + transform[7],
    transform[8] * x + transform[9] * y + transform[10] * z + transform[11],
  ];
  if (!world.every(Number.isFinite)) fail(where, 'transformed position exceeds the finite numeric range');
  return world;
}

function composeAffine(parent: AffineTransform, local: AffineTransform, where: string): AffineTransform {
  const rows: number[] = [];
  for (let r = 0; r < 12; r += 4) {
    for (let c = 0; c < 4; ++c) {
      const result = parent[r]! * local[c]! + parent[r + 1]! * local[c + 4]! + parent[r + 2]! * local[c + 8]!;
      rows.push(c === 3 ? result + parent[r + 3]! : result);
    }
  }
  if (!rows.every(Number.isFinite)) fail(where, 'composed world transform exceeds the finite numeric range');
  return Object.freeze(rows) as unknown as AffineTransform;
}

function resolveInstances(instances: readonly Instance[], scenePath: string): Instance[] {
  if (instances.length > 4096 && instances.some(instance => instance.parent !== undefined)) {
    fail(scenePath, 'scene hierarchy supports at most 4096 instances');
  }
  const byId = new Map(instances.map((instance, i) => [instance.id, { instance, where: `${scenePath}: instances[${i}].parent` }]));
  const resolved = new Map<string, { world: AffineTransform; depth: number }>();
  return instances.map(row => {
    const pending = new Set<string>();
    const chain: Instance[] = [];
    let current: Instance | undefined = row;
    while (current && !resolved.has(current.id)) {
      const { where } = byId.get(current.id)!;
      if (pending.has(current.id)) fail(where, `parent cycle involving ${JSON.stringify(current.id)}`);
      if (current.parent === current.id) fail(where, 'instance cannot parent itself');
      pending.add(current.id);
      chain.push(current);
      if (chain.length > 128) fail(where, 'hierarchy exceeds 128 instances on one parent chain');
      if (current.parent === undefined) break;
      const next: { instance: Instance; where: string } | undefined = byId.get(current.parent);
      if (!next) fail(where, `unknown parent instance ${JSON.stringify(current.parent)}`);
      current = next.instance;
    }
    for (let i = chain.length - 1; i >= 0; --i) {
      const node = chain[i]!;
      const where = byId.get(node.id)!.where;
      const parent = node.parent === undefined ? undefined : resolved.get(node.parent)!;
      const depth = (parent?.depth ?? 0) + 1;
      if (depth > 128) fail(where, 'hierarchy exceeds 128 instances on one parent chain');
      const world = parent ? composeAffine(parent.world, node.transform, where) : node.transform;
      resolved.set(node.id, { world, depth });
    }
    return Object.freeze(row.parent === undefined ? row :
      { ...row, localTransform: row.transform, transform: resolved.get(row.id)!.world });
  });
}

function claim(ids: Set<string>, id: string, where: string): void {
  if (ids.has(id)) fail(where, `duplicate ID ${JSON.stringify(id)}`);
  ids.add(id);
}

export function projectFile(projectRoot: string, value: unknown, where: string): AssetFile {
  const path = text(value, where).replaceAll('\\', '/');
  if (path.startsWith('/') || path.includes(':') || path.includes('\0') || path.split('/').includes('..')) {
    fail(where, `expected a project-root-relative path without parent traversal, got ${JSON.stringify(value)}`);
  }
  let absolute: string;
  try {
    absolute = realpathSync.native(resolve(projectRoot, path));
  } catch (error) {
    fail(where, `cannot resolve ${JSON.stringify(value)}: ${message(error)}`);
  }
  const canonical = relative(projectRoot, absolute);
  if (canonical === '..' || canonical.startsWith(`..${sep}`) || isAbsolute(canonical)) {
    fail(where, `reference ${JSON.stringify(value)} resolves outside the project root`);
  }
  if (!canonical) fail(where, `reference ${JSON.stringify(value)} names the project root, not a file`);
  return {path: canonical.split(sep).join('/'), absolute};
}

function readAssetBytes(file: AssetFile): Buffer {
  try {
    if (!statSync(file.absolute).isFile()) throw Error('expected a regular file');
    return readFileSync(file.absolute);
  } catch (error) {
    fail(file.absolute, message(error));
  }
}

function readAsset(file: AssetFile, format: string, fields?: readonly string[], bytes = readAssetBytes(file)): Record<string, unknown> {
  let value: unknown;
  try {
    value = format === 'domiro.mesh/1' ? decodeMesh(bytes) : JSON.parse(decoder.decode(bytes));
  } catch (error) {
    fail(file.absolute, message(error));
  }
  const asset = record(value, file.absolute);
  if (asset.format !== format) fail(file.absolute, `expected format ${JSON.stringify(format)}`);
  if (fields) record(asset, file.absolute, fields);
  return asset;
}

function vertexChannels(input: Record<string, unknown>, where: string, into: MeshVertexChannels) {
  for (const lane of meshVertexChannels) {
    if (!Object.hasOwn(input,lane)) continue;
    const at = `${where}.${lane}`;
    const data = vector(input[lane],4,at);
    if (lane === 'color' && data.some(x=>x<0 || x>1)) fail(at,'expected linear RGBA in [0,1]');
    if (data.some(x=>!Number.isFinite(Math.fround(x)) || (x!==0 && Math.fround(x)===0)))
      fail(at,'expected finite representable binary32 components');
    into[lane] = data.map(Math.fround) as typeof data;
  }
}

/** Match the deformation data accepted by splitEdge; inspection preserves rather than normalizes it. */
function vertexAttributes(vertex: Record<string, unknown>, where: string): SourceVertex {
  const result: SourceVertex = {position: vector(vertex.position, 3, `${where}.position`)};
  vertexChannels(vertex,where,result);
  if (Object.hasOwn(vertex, 'weights')) {
    const weights = record(vertex.weights, `${where}.weights`);
    for (const [bone, weight] of Object.entries(weights)) {
      stableId(bone, `${where}.weights bone`);
      if (typeof weight !== 'number' || !Number.isFinite(weight) || weight < 0 || weight > Number.MAX_SAFE_INTEGER) {
        fail(`${where}.weights[${JSON.stringify(bone)}]`, 'expected a finite nonnegative weight within the safe numeric range');
      }
    }
    result.weights = weights as Record<string, number>;
  }
  for (const field of ['morphs', 'morphNormals'] as const) {
    if (!Object.hasOwn(vertex, field)) continue;
    const deltas = record(vertex[field], `${where}.${field}`);
    for (const [key, offset] of Object.entries(deltas)) {
      stableId(key, `${where}.${field} key`);
      const at = `${where}.${field}[${JSON.stringify(key)}]`;
      if (vector(offset, 3, at).some(component => Math.abs(component) > Number.MAX_SAFE_INTEGER)) {
        fail(at, 'expected a morph delta within the safe numeric range');
      }
      if (field === 'morphNormals' && (!result.morphs || !Object.hasOwn(result.morphs, key))) {
        fail(at, 'expected a matching target in this vertex’s morphs');
      }
    }
    if (field === 'morphs' || Object.keys(deltas).length) result[field] = deltas as Record<string, Vec3>;
  }
  return result;
}

function deriveMesh(file: AssetFile, bytes: Buffer): MeshDerivation {
  const mesh = readAsset(file, 'domiro.mesh/1', ['format', 'vertices', 'faces', 'primitive', 'material'], bytes);
  if (mesh.primitive !== undefined && mesh.primitive !== 'triangles' && mesh.primitive !== 'points')
    fail(`${file.path}: primitive`, 'expected triangles or points');
  const source = new Map<string, SourceVertex>();
  list(mesh.vertices, `${file.path}: vertices`).forEach((value, i) => {
    const where = `${file.path}: vertices[${i}]`;
    const vertex = record(value, where, sourceVertexFields);
    const id = stableId(vertex.id, `${where}.id`);
    if (source.has(id)) fail(`${where}.id`, `duplicate ID ${JSON.stringify(id)}`);
    source.set(id, vertexAttributes(vertex, where));
  });
  if (mesh.primitive === 'points') {
    if (!source.size) fail(`${file.path}: vertices`, 'point meshes need at least one source vertex');
    if (Array.from(source.values()).some(vertex => vertex.morphNormals))
      fail(`${file.path}: vertices`, 'morphNormals require triangle mesh corner normals');
    // Retained author faces and their corner attributes are not a point source.
    const faceCount = mesh.faces === undefined ? 0 : list(mesh.faces, `${file.path}: faces`).length;
    const reference = mesh.material === undefined ? undefined : text(mesh.material, `${file.path}: material`);
    const vertices: RenderVertex[] = Array.from(source, ([sourceVertexId, vertex]) =>
      ({sourceVertexId, ...vertex, uv: [0, 0], normal: [0, 0, 1]}));
    return {render: {path: file.path, sourceVertexCount: source.size, faceCount, vertices, triangles: [],
      points: reference === undefined ? {} : {reference}}, bindings: []};
  }
  if (mesh.material !== undefined) fail(`${file.path}: material`, 'mesh-wide material requires primitive points');

  const vertices: RenderVertex[] = [];
  const triangles: RenderTriangle[] = [];
  const bindings: MaterialBinding[] = [];
  const indexByCorner = new Map<string, number>();
  const faceIds = new Set<string>();
  const faces = list(mesh.faces, `${file.path}: faces`);
  faces.forEach((value, faceIndex) => {
    const where = `${file.path}: faces[${faceIndex}]`;
    const face = record(value, where, ['id', 'corners', 'material']);
    const faceId = stableId(face.id, `${where}.id`);
    claim(faceIds, faceId, `${where}.id`);
    const at = `${where} (${JSON.stringify(faceId)})`;
    const corners = list(face.corners, `${at}.corners`);
    if (corners.length < 3) fail(`${at}.corners`, 'a face needs at least 3 corners');
    const reference = face.material === undefined ? undefined : text(face.material, `${at}.material`);
    const cornerIds = new Set<string>();
    const faceCorners = corners.map((value, i) => {
      const where = `${at}.corners[${i}]`;
      const corner = record(value, where, meshCornerFields);
      const sourceVertexId = stableId(corner.vertex, `${where}.vertex`);
      const vertex = source.get(sourceVertexId);
      if (!vertex) fail(`${where}.vertex`, `unknown vertex ID ${JSON.stringify(sourceVertexId)}`);
      claim(cornerIds, sourceVertexId, `${where}.vertex`);
      const attributes: CornerAttributes = {uv: vector(corner.uv, 2, `${where}.uv`)};
      vertexChannels(corner,where,attributes);
      if (corner.uv2 !== undefined) attributes.uv2 = vector(corner.uv2, 2, `${where}.uv2`);
      if (corner.normal !== undefined) attributes.normal = unitVector(vector(corner.normal, 3, `${where}.normal`), `${where}.normal`);
      if (vertex.morphNormals && !attributes.normal) {
        fail(`${where}.normal`, 'a corner using a morphNormals vertex requires an authored base normal');
      }
      return {sourceVertexId, vertex, attributes};
    });
    for (const field of ['uv2', 'normal'] as const) {
      if (!faceCorners.every(corner => (corner.attributes[field] !== undefined) === (faceCorners[0].attributes[field] !== undefined))) {
        fail(at, `${field} must be authored on all corners of a face or none`);
      }
    }
    const polygon = triangulate(faceCorners.map(corner => corner.vertex.position), reason => fail(at, reason));
    const indices = faceCorners.map(({sourceVertexId, vertex, attributes}) => {
      const keyFields: unknown[] = [sourceVertexId, attributes.uv, attributes.uv2, attributes.normal];
      if (meshVertexChannels.some(lane=>attributes[lane] || vertex[lane])) {
        for (const lane of meshVertexChannels) keyFields.push(attributes[lane] ?? vertex[lane]);
      }
      const key = JSON.stringify(keyFields);
      const existing = indexByCorner.get(key);
      if (existing !== undefined) return existing;
      const index = vertices.length;
      indexByCorner.set(key, index);
      vertices.push({sourceVertexId, ...vertex, ...attributes});
      return index;
    });
    const first = triangles.length;
    for (const [a, b, c] of polygon) {
      triangles.push({faceId, indices: [indices[a], indices[b], indices[c]]});
    }
    if (reference !== undefined) {
      // Keep a range, not a diagnostic string and a binding for every triangle.
      // UV2 changes still need their own first-failing face on a material edit.
      const uv2 = faceCorners[0].attributes.uv2 !== undefined;
      const last = bindings.at(-1);
      if (last && last.end === first && last.reference === reference && last.uv2 === uv2) {
        last.end = triangles.length;
      } else {
        bindings.push({reference, where: at, uv2, first, end: triangles.length});
      }
    }
  });
  return {render: {path: file.path, sourceVertexCount: source.size, faceCount: faces.length, vertices, triangles}, bindings};
}

type MeshScanBudget = {entries: number; bytes: number};

function compileMesh(file: AssetFile, materialFor: (value: unknown, where: string) => RenderMaterial,
    cache?: MeshCache, budget?: MeshScanBudget): RenderMesh {
  const bytes = readAssetBytes(file);
  const digest = cache && createHash('sha256').update(bytes).digest('hex');
  const previous = cache?.entries.get(file.absolute);
  const hit = previous !== undefined && previous.digest === digest;
  const derived = hit ? previous.derived : deriveMesh(file, bytes);
  const retain = cache !== undefined && (budget?.entries ?? cache.maxEntries) > 0 &&
    bytes.length <= (budget?.bytes ?? cache.maxSourceBytes);
  if (retain && budget) {
    budget.entries--;
    budget.bytes -= bytes.length;
  }
  if (cache) cache.stats[hit ? 'reusedMeshes' : 'tessellatedMeshes']++;
  // The compiler only rebinds materials. Inspection callers still own mutable data.
  const render = !hit && !retain ? derived.render : !budget ? structuredClone(derived.render) : {
    ...derived.render,
    triangles: derived.bindings.length ? derived.render.triangles.map(row => ({...row})) : derived.render.triangles,
  };

  // A mesh digest says nothing about the current lexical reference target, material
  // document, or its texture/lightmap dependencies. Rebind them even on a hit.
  if (derived.render.points?.reference !== undefined) {
    const material = materialFor(derived.render.points.reference, `${file.path}: material`);
    if (material.shader?.particleTrails) fail(file.path, 'particle_trails material requires particles[].trail.material');
    if (material.shader?.shadowVertex) fail(file.path, 'IN_SHADOW_PASS vertex geometry requires triangles');
    if (material.shader?.wireframe) fail(file.path, 'wireframe requires a triangle mesh, not points');
    if (material.shader?.depthTestDisabled) fail(file.path, 'depth_test_disabled requires a triangle mesh, not points');
    if (material.shader?.colorPolicy) fail(file.path, 'authored spatial blend/coverage requires a triangle mesh');
    if (material.lightmap || material.toonOutline || material.toonInteriorInk || material.surface?.normalTexture)
      fail(file.path, 'point meshes do not support lightmaps, tangent-space normal maps or toon edge effects');
    if (material.alphaMode === 'blend' || material.shader?.usesAlpha ||
        material.shader?.samplers?.some(s => s.color === 'screen' || s.color === 'depth'))
      fail(file.path, 'point meshes require opaque or cutout coverage without viewport screen/depth samplers');
    render.points = {material: material.path};
  }
  for (const {reference, where, uv2, first, end} of derived.bindings) {
    const material = materialFor(reference, `${where}.material`);
    if (material.shader?.particleTrails) fail(where, 'particle_trails material requires particles[].trail.material');
    if (material.shader?.pointBuiltins) fail(where, 'POINT_SIZE and POINT_COORD require a point mesh');
    if (material.lightmap && !uv2) fail(where, 'a lightmapped face requires uv2 on every corner');
    for (let i = first; i < end; i++) render.triangles[i].material = material.path;
  }

  if (cache && digest !== undefined && (previous || retain)) {
    if (previous) {
      cache.entries.delete(file.absolute);
      cache.sourceBytes -= previous.sourceBytes;
    }
    if (retain) {
      while (cache.entries.size >= cache.maxEntries || cache.sourceBytes > cache.maxSourceBytes - bytes.length) {
        const oldest = cache.entries.entries().next().value!;
        cache.entries.delete(oldest[0]);
        cache.sourceBytes -= oldest[1].sourceBytes;
      }
      if (!hit) freezeDerivation(derived);
      cache.entries.set(file.absolute, {digest, sourceBytes: bytes.length, derived});
      cache.sourceBytes += bytes.length;
    }
  }
  return render;
}

function canonicalRoot(root: string): string {
  const requestedRoot = resolve(root);
  try {
    return realpathSync.native(requestedRoot);
  } catch (error) {
    fail(requestedRoot, message(error));
  }
}

/** Inspect current dependencies and model-local rest geometry without executing project code. */
export function inspectScene(root: string, session?: MeshBuildSession, shaderOptions?: ShaderToolOptions,
    usage: 'inspect' | 'compile' = 'inspect'): SceneInspection {
  const projectRoot = canonicalRoot(root);
  const cache = session && meshCaches.get(session);
  if (session && (!cache || cache.root !== projectRoot)) fail(projectRoot, 'mesh build session belongs to a different canonical project root');
  if (cache) cache.stats = {tessellatedMeshes: 0, reusedMeshes: 0};
  // Admit a stable working set in traversal order. Otherwise a sequential scan
  // larger than the cache evicts its own next hit on every hot reload.
  const budget = usage === 'compile' && cache ? {entries: cache.maxEntries, bytes: cache.maxSourceBytes} : undefined;
  const marker = projectFile(projectRoot, 'domiro.project.json', resolve(root));
  const project = readAsset(marker, 'domiro.project/1');
  const application = record(project.application, `${marker.path}: application`);
  const projectId = text(application.id, `${marker.path}: application.id`);
  const entry = projectFile(projectRoot, application.entryScene, `${marker.path}: application.entryScene`);
  const scene = readAsset(entry, 'domiro.scene/1', ['format', 'instances', 'lights', 'environment', 'particles', 'fogVolumes', 'bakedGI']);
  const bakedGI = Object.hasOwn(scene,'bakedGI') ? readBakedGI(scene.bakedGI,`${entry.path}: bakedGI`) : undefined;
  const lights = scene.lights === undefined ? undefined : compileLights(scene.lights, `${entry.path}: lights`);
  const modelByPath = new Map<string, Model>();
  const meshByPath = new Map<string, RenderMesh>();
  const instanceIds = new Set<string>();
  const materialByPath = new Map<string, RenderMaterial>();
  const globals = shaderOptions?.globalSchema === undefined && Object.hasOwn(project, 'shaderGlobals')
    ? parseShaderGlobals(project.shaderGlobals, `${marker.path}: shaderGlobals`) : undefined;
  const inspectShader = createShaderInspector(projectRoot, globals
    ? {...shaderOptions, globalSchema: Object.fromEntries(Array.from(globals, ([name, {type}]) => [name, type]))}
    : shaderOptions);
  const particles = inspectParticles(scene.particles,
    (input, at) => inspectShader(projectFile(projectRoot, input, at), 'particles'), `${entry.path}: particles`);
  const fogVolumes = inspectFogVolumes(scene.fogVolumes,
    (input, at) => inspectShader(projectFile(projectRoot, input, at), 'fog'), `${entry.path}: fogVolumes`);
  const whereEnvironment = `${entry.path}: environment`;
  const environment = scene.environment === undefined ? undefined : record(scene.environment, whereEnvironment, ['sky','reflectionProbes']);
  let sky: CompiledShader | undefined;
  const reflectionIds=new Set<string>();
  const reflectionProbes=environment?.reflectionProbes===undefined ? [] :
    list(environment.reflectionProbes,`${whereEnvironment}.reflectionProbes`).map((raw,i)=>{
      const where=`${whereEnvironment}.reflectionProbes[${i}]`;
      if (i>=4) fail(where,'at most four static reflection probes');
      const input=record(raw,where,['id','min','max','radiance']);
      const id=text(input.id,`${where}.id`);
      if (!/^[A-Za-z][A-Za-z0-9_-]{0,63}$/.test(id)) fail(`${where}.id`,'expected a probe name (ASCII identifier)');
      claim(reflectionIds,id,where);
      const bound=(value:unknown,axis:string) => vector(value,3,`${where}.${axis}`).map(Math.fround) as Vec3;
      const min=bound(input.min,'min'), max=bound(input.max,'max');
      if (!min.every((v,j)=>Number.isFinite(v) && Number.isFinite(max[j]) && v<max[j]!))
        fail(where,'probe requires positive finite binary32 extent on all axes');
      const radiance=projectFile(projectRoot,input.radiance,`${where}.radiance`).path;
      if (!radiance.toLowerCase().endsWith('.tga')) fail(`${where}.radiance`,'expected a baked .tga reflection atlas');
      return {id,min,max,radiance};
    });
  if (environment?.sky !== undefined) {
    const where = `${whereEnvironment}.sky`;
    const binding = record(environment.sky, where, ['shader', 'uniforms']);
    sky = inspectShader(projectFile(projectRoot, binding.shader, `${where}.shader`), 'sky');
    applyShaderUniformOverrides(sky, binding.uniforms, `${where}.uniforms`);
  }
  // Scoped to one inspection: resolve each authored path once, including on
  // mesh-cache hits. A later watch build may see a different alias target.
  const materialByReference = new Map<string, RenderMaterial>();
  function materialFor(value: unknown, where: string): RenderMaterial {
    if (typeof value === 'string') {
      const known = materialByReference.get(value);
      if (known) return known;
    }
    const file = projectFile(projectRoot, value, where);
    let material = materialByPath.get(file.path);
    if (!material) {
      material = compileMaterial(file, readAsset, (input, at) => projectFile(projectRoot, input, at).path,
        (input, at) => inspectShader(projectFile(projectRoot, input, at), 'spatial'));
      materialByPath.set(file.path, material);
    }
    if (typeof value === 'string') materialByReference.set(value, material);
    return material;
  }

  function meshFor(file: AssetFile): RenderMesh {
    let mesh = meshByPath.get(file.path);
    if (!mesh) {
      mesh = compileMesh(file, materialFor, cache, budget);
      meshByPath.set(file.path, mesh);
    }
    return mesh;
  }

  function modelFor(file: AssetFile): Model {
    const existing = modelByPath.get(file.path);
    if (existing) return existing;
    const model = readAsset(file, 'domiro.model/1', ['format', 'meshes']);
    const paths = new Set<string>();
    const meshes = list(model.meshes, `${file.path}: meshes`).map((value, i) => {
      const where = `${file.path}: meshes[${i}]`;
      const mesh = projectFile(projectRoot, value, where);
      if (paths.has(mesh.path)) fail(where, `duplicate mesh reference ${JSON.stringify(mesh.path)}`);
      paths.add(mesh.path);
      return meshFor(mesh).path;
    });
    const resolved = {path: file.path, meshes};
    modelByPath.set(file.path, resolved);
    return resolved;
  }

  const authored = list(scene.instances, `${entry.path}: instances`).map((value, i): Instance => {
    const where = `${entry.path}: instances[${i}]`;
    const instance = record(value, where, ['id', 'model', 'parent', 'transform', 'renderLayers', 'castShadow', 'receiveShadow', 'bakedGI', 'instanceCustom']);
    const id = stableId(instance.id, `${where}.id`);
    claim(instanceIds, id, `${where}.id`);
    const parent = Object.hasOwn(instance, 'parent') ? stableId(instance.parent, `${where}.parent`) : undefined;
    const transform = Object.freeze(compileTransform(instance.transform, `${where}.transform`));
    const model = modelFor(projectFile(projectRoot, instance.model, `${where}.model`));
    const layers = instance.renderLayers;
    if (Object.hasOwn(instance, 'renderLayers') &&
        (typeof layers !== 'number' || !Number.isInteger(layers) || layers < 0 || layers > 0xffff_ffff)) {
      fail(`${where}.renderLayers`, 'expected an unsigned 32-bit mask');
    }
    for (const flag of ['castShadow','receiveShadow'] as const)
      if (Object.hasOwn(instance,flag) && typeof instance[flag] !== 'boolean') fail(`${where}.${flag}`,'expected a boolean');
    const role = instance.bakedGI;
    if (role !== undefined && (!bakedGI || (role !== 'static' && role !== 'dynamic' && role !== 'occluder')))
      fail(`${where}.bakedGI`,'expected static, dynamic or occluder with scene bakedGI configured');
    const customAt = `${where}.instanceCustom`;
    const custom = Object.hasOwn(instance, 'instanceCustom') ? vector(instance.instanceCustom, 4, customAt) : undefined;
    if (custom?.some(v => !Number.isFinite(Math.fround(v)) || (v !== 0 && Math.fround(v) === 0)))
      fail(customAt, 'expected finite representable binary32 components');
    return {id, model: model.path, transform, ...(parent === undefined ? {} : {parent}),
      ...(custom ? {instanceCustom: [Math.fround(custom[0]),Math.fround(custom[1]),Math.fround(custom[2]),Math.fround(custom[3])] as const} : {}),
      ...(typeof layers === 'number' ? {renderLayers: layers} : {}),
      ...(role === 'static' || role === 'dynamic' || role === 'occluder' ? {bakedGI: role} : {}),
      ...(instance.castShadow === true ? {castShadow: true} : {}),
      ...(instance.receiveShadow === true ? {receiveShadow: true} : {})};
  });
  const instances = resolveInstances(authored, entry.path);
  const models = [...modelByPath.values()];
  const meshes = [...meshByPath.values()];
  const counts = {
    instances: instances.length, models: models.length, meshes: meshes.length,
    sourceVertices: 0, faces: 0, renderVertices: 0, triangles: 0,
  };
  for (const mesh of meshes) {
    counts.sourceVertices += mesh.sourceVertexCount;
    counts.faces += mesh.faceCount;
    counts.renderVertices += mesh.vertices.length;
    counts.triangles += mesh.triangles.length;
  }

  // Keep particle-only geometry out of the instance triangle stream and its pose ranges.
  // First use in authored emitter order assigns each canonical reference one packet.
  const particleDrawAssets = new Map<string, ParticleDrawAsset>();
  const checkedParticleMaterials = new Set<string>();
  let particleTriangles = 0;
  for (const [index, p] of particles.entries()) {
    if (p.trail?.material !== undefined) {
      const where = `${entry.path}: particles[${index}].trail.material`;
      const material = materialFor(p.trail.material,where);
      if (!material.shader?.particleTrails) fail(where,'expected a spatial material with render_mode particle_trails');
      if (material.shaderSamplerBindings?.some(binding=>typeof binding !== 'string'))
        fail(where,'particle trail samplers must reference sealed texture files');
      p.trail.material = material.path;
    }
    if (!p.draw) continue;
    const {image, model, mesh} = p.draw;
    const kind = image !== undefined ? 'image' : model !== undefined ? 'model' : 'mesh';
    const where = `${entry.path}: particles[${index}].draw.${kind}`;
    const file = projectFile(projectRoot, image ?? model ?? mesh, where);
    p.draw = {[kind]: file.path};
    if (kind === 'image') continue;
    const key = `${kind}:${file.path}`;
    if (particleDrawAssets.has(key)) continue;
    if (particleDrawAssets.size === 8) fail(where, 'scene supports at most 8 particle draw meshes or models');
    const geometry = kind === 'model' ? modelFor(file).meshes.map(path => meshByPath.get(path)!) : [meshFor(file)];
    if (geometry.some(m => m.points)) fail(where, 'point meshes cannot be used as particle draw geometry');
    const triangles = geometry.reduce((count, m) => count + m.triangles.length, 0);
    if (!triangles) fail(where, `${file.path}: particle draw geometry is empty`);
    if (triangles > 8192) fail(where, `${file.path}: particle draw geometry exceeds 8192 triangles`);
    particleTriangles += triangles;
    if (particleTriangles > 32_768) fail(where, 'scene particle draw geometry exceeds 32768 triangles');
    for (const m of geometry) for (const {material} of m.triangles) {
      if (material === undefined || checkedParticleMaterials.has(material)) continue;
      const surface = materialByPath.get(material)!;
      if (surface.shader?.wireframe) fail(where, `${material}: particle draw does not support wireframe`);
      if (surface.shader?.usesVertex) fail(where, `${material}: particle draw does not support a spatial vertex shader`);
      if (surface.shaderSamplerBindings?.some(binding => typeof binding !== 'string')) {
        fail(where, `${material}: particle draw spatial samplers must reference sealed texture files, not camera or screen textures`);
      }
      if (surface.toonOutline) fail(where, `${material}: particle draw does not support toonOutline`);
      if (surface.toonInteriorInk) fail(where, `${material}: particle draw does not support toonInteriorInk`);
      checkedParticleMaterials.add(material);
    }
    particleDrawAssets.set(key, {path: file.path, meshes: geometry});
  }
  const materials = materialByPath.size ? [...materialByPath.values()] : undefined;
  return {projectId, scene: entry.path, coordinateSystem: 'right-handed-y-up', pose: 'rest', counts, instances, models, meshes,
    ...(materials && {materials}), ...(lights && {lights}), ...(sky && {sky}), ...(particles.length ? {particles} : {}),
    ...(reflectionProbes.length ? {reflectionProbes} : {}),
    ...(bakedGI ? {bakedGI} : {}),
    ...(particleDrawAssets.size ? {particleDrawAssets: [...particleDrawAssets.values()]} : {}),
    ...(fogVolumes.length ? {fogVolumes} : {})};
}
