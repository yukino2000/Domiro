import { triangulate } from './asset-triangulation';
import { unitVector } from './render-materials';

export type Vec2 = [number, number];
export type Vec3 = [number, number, number];
type Fields = Record<string, unknown>;

export type Vertex = Fields & {
  id: string;
  position: Vec3;
  weights?: Record<string, number>;
  morphs?: Record<string, Vec3>;
  morphNormals?: Record<string, Vec3>;
};
export type Corner = Fields & { vertex: string; uv: Vec2; uv2?: Vec2; normal?: Vec3 };
export type Face = Fields & { id: string; corners: Corner[]; material?: string };
export type Mesh = Fields & { format: 'domiro.mesh/1'; vertices: Vertex[]; faces: Face[] };

export function invalid(path: string, reason: string): never {
  throw new Error(`${path}: ${reason}`);
}

export function safeNumber(value: number, path: string): number {
  if (!Number.isFinite(value) || Math.abs(value) > Number.MAX_SAFE_INTEGER) {
    invalid(path, 'expected a finite number within the safe numeric range');
  }
  return value;
}

export function translate(position: Vec3, delta: Vec3, path: string): Vec3 {
  const next: Vec3 = [
    safeNumber(position[0] + delta[0], path),
    safeNumber(position[1] + delta[1], path),
    safeNumber(position[2] + delta[2], path),
  ];
  if (next.every((component, axis) => component === position[axis])) invalid(path, 'displacement rounds to the original position');
  return next;
}

// Opaque attributes survive the edit only if they are valid JSON data.
export function checkJson(value: unknown, path: string, ancestors = new Set<object>()): void {
  if (value === null || typeof value === 'boolean' || typeof value === 'string') return;
  if (typeof value === 'number') { safeNumber(value, path); return; }
  if (typeof value !== 'object') invalid(path, 'expected JSON data');
  const array = Array.isArray(value);
  const prototype = Object.getPrototypeOf(value);
  if (array ? prototype !== Array.prototype : prototype !== Object.prototype && prototype !== null) {
    invalid(path, 'expected a plain JSON object or array');
  }
  if (ancestors.has(value)) invalid(path, 'cyclic JSON data');
  ancestors.add(value);
  const keys = Reflect.ownKeys(value);
  if (array && keys.length !== value.length + 1) invalid(path, 'expected a dense JSON array');
  for (const key of keys) {
    if (array && key === 'length') continue;
    if (typeof key !== 'string' || (array && (!/^(0|[1-9]\d*)$/.test(key) || Number(key) >= value.length))) {
      invalid(path, 'unsupported JSON property');
    }
    const property = Object.getOwnPropertyDescriptor(value, key)!;
    const child = array ? `${path}[${key}]` : `${path}.${key}`;
    if (!property.enumerable || !('value' in property)) invalid(child, 'expected an enumerable data property');
    checkJson(property.value, child, ancestors);
  }
  ancestors.delete(value);
}

export function record(value: unknown, path: string): Fields {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) invalid(path, 'expected an object');
  return value as Fields;
}

export function array(value: unknown, path: string): unknown[] {
  if (!Array.isArray(value)) invalid(path, 'expected an array');
  return value;
}

export function tuple(value: unknown, size: 2, path: string): Vec2;
export function tuple(value: unknown, size: 3, path: string): Vec3;
export function tuple(value: unknown, size: 2 | 3, path: string): Vec2 | Vec3 {
  if (!Array.isArray(value) || value.length !== size || value.some(item => typeof item !== 'number')) {
    invalid(path, `expected ${size} numbers`);
  }
  return value as Vec2 | Vec3;
}

export function id(value: unknown, path: string): string {
  if (typeof value !== 'string' || !value || value.trim() !== value || /[\u0000-\u001f\u007f]/.test(value)) {
    invalid(path, 'expected a non-empty ID without surrounding whitespace or control characters');
  }
  return value;
}

function readVertices(value: unknown): Map<string, Vertex> {
  const vertices = new Map<string, Vertex>();
  for (const [i, item] of array(value, 'mesh.vertices').entries()) {
    const path = `mesh.vertices[${i}]`;
    const vertex = record(item, path);
    const name = id(vertex.id, `${path}.id`);
    if (vertices.has(name)) invalid(`${path}.id`, `duplicate vertex ID ${JSON.stringify(name)}`);
    tuple(vertex.position, 3, `${path}.position`);
    if (Object.hasOwn(vertex, 'weights')) {
      for (const [bone, weight] of Object.entries(record(vertex.weights, `${path}.weights`))) {
        id(bone, `${path}.weights bone`);
        if (typeof weight !== 'number' || weight < 0) invalid(`${path}.weights.${bone}`, 'expected a nonnegative weight');
      }
    }
    for (const field of ['morphs', 'morphNormals'] as const) {
      if (!Object.hasOwn(vertex, field)) continue;
      for (const [key, offset] of Object.entries(record(vertex[field], `${path}.${field}`))) {
        id(key, `${path}.${field} key`);
        const at = `${path}.${field}[${JSON.stringify(key)}]`;
        tuple(offset, 3, at);
        if (field === 'morphNormals' && (!vertex.morphs || !Object.hasOwn(vertex.morphs, key))) {
          invalid(at, 'expected a matching target in this vertex’s morphs');
        }
      }
    }
    vertices.set(name, vertex as Vertex);
  }
  return vertices;
}

const positionKey = (point: Vec3): string => point.join(',');

function validateFace(item: unknown, path: string, vertices: ReadonlyMap<string, Vertex>, faceIds: Set<string>): Face {
  const face = record(item, path);
  const name = id(face.id, `${path}.id`);
  if (Object.hasOwn(face, 'material')) {
    const value = face.material;
    if (typeof value !== 'string' || !value.trim()) invalid(`${path}.material`, 'expected a project-relative material path');
    const normalized = value.replaceAll('\\', '/');
    if (normalized.startsWith('/') || normalized.includes(':') || normalized.includes('\0') || normalized.split('/').includes('..')) {
      invalid(`${path}.material`, 'expected a project-relative material path without parent traversal');
    }
  }
  if (faceIds.has(name)) invalid(`${path}.id`, `duplicate face ID ${JSON.stringify(name)}`);
  faceIds.add(name);
  const corners = array(face.corners, `${path}.corners`);
  if (corners.length < 3) invalid(`${path}.corners`, 'a face needs at least three corners');
  const vertexIds = new Set<string>();
  const points: Vec3[] = [];
  let uv2Count = 0, normalCount = 0;
  for (const [index, item] of corners.entries()) {
    const cornerPath = `${path}.corners[${index}]`;
    const corner = record(item, cornerPath);
    const name = id(corner.vertex, `${cornerPath}.vertex`);
    const vertex = vertices.get(name);
    if (!vertex) invalid(`${cornerPath}.vertex`, `unknown vertex ${JSON.stringify(name)}`);
    if (vertexIds.has(name)) invalid(`${cornerPath}.vertex`, `repeated vertex ${JSON.stringify(name)} in face`);
    vertexIds.add(name);
    tuple(corner.uv, 2, `${cornerPath}.uv`);
    if (Object.hasOwn(corner, 'uv2')) {
      tuple(corner.uv2, 2, `${cornerPath}.uv2`);
      uv2Count++;
    }
    if (Object.hasOwn(corner, 'normal')) {
      const normal = tuple(corner.normal, 3, `${cornerPath}.normal`);
      if (normal.every(component => component === 0)) invalid(`${cornerPath}.normal`, 'expected a nonzero normal');
      normalCount++;
    }
    else if (vertex.morphNormals && Object.keys(vertex.morphNormals).length) {
      invalid(`${cornerPath}.normal`, 'a corner using a morphNormals vertex requires an authored base normal');
    }
    points.push(vertex.position);
  }
  if (uv2Count !== 0 && uv2Count !== corners.length) invalid(path, 'uv2 must be specified on all corners of a face or none');
  if (normalCount !== 0 && normalCount !== corners.length) invalid(path, 'normal must be specified on all corners of a face or none');
  triangulate(points, reason => invalid(`${path} (${JSON.stringify(name)})`, reason));
  return face as Face;
}

export function readMesh(asset: unknown): { mesh: Mesh; vertices: Map<string, Vertex>; faces: Map<string, Face> } {
  checkJson(asset, 'mesh');
  const raw = record(asset, 'mesh');
  const source = raw.primitive === 'points' && raw.faces === undefined ? { ...raw, faces: [] } : raw;
  if (source.format !== 'domiro.mesh/1') invalid('mesh.format', 'expected domiro.mesh/1');
  if (Object.hasOwn(source, 'edges')) invalid('mesh.edges', 'explicit edges are not supported');
  const vertices = readVertices(source.vertices);
  if (source.primitive === 'points' && [...vertices.values()].some(v => v.morphNormals && Object.keys(v.morphNormals).length))
    invalid('mesh.vertices', 'morphNormals require triangle mesh corner normals');
  const faces = new Map<string, Face>();
  const faceIds = new Set<string>();
  for (const [i, item] of array(source.faces, 'mesh.faces').entries()) {
    const face = validateFace(item, `mesh.faces[${i}]`, vertices, faceIds);
    faces.set(face.id, face);
  }
  return { mesh: source as Mesh, vertices, faces };
}

const blend = (a: number, b: number, t: number): number => a === b ? a : (1 - t) * a + t * b;
const blend3 = (a: Vec3, b: Vec3, t: number, path: string): Vec3 => [
  safeNumber(blend(a[0], b[0], t), path),
  safeNumber(blend(a[1], b[1], t), path),
  safeNumber(blend(a[2], b[2], t), path),
];

export function splitCorner(first: Corner, second: Corner, from: string, t: number, vertex: string, path: string): Corner {
  const [a, b] = first.vertex === from ? [first, second] : [second, first];
  const corner: Corner = { vertex, uv: [
    safeNumber(blend(a.uv[0], b.uv[0], t), `${path}.uv`),
    safeNumber(blend(a.uv[1], b.uv[1], t), `${path}.uv`),
  ] };
  if (a.uv2 && b.uv2) {
    corner.uv2 = [
      safeNumber(blend(a.uv2[0], b.uv2[0], t), `${path}.uv2`),
      safeNumber(blend(a.uv2[1], b.uv2[1], t), `${path}.uv2`),
    ];
  }
  if (a.normal && b.normal) {
    const at = `${path}.normal`;
    corner.normal = unitVector(blend3(unitVector(a.normal, at), unitVector(b.normal, at), t, at), at);
  }
  return corner;
}
const zero: Vec3 = [0, 0, 0];

export function splitVertex(a: Vertex, b: Vertex, t: number, newId: string, path: string): Vertex {
  const position = blend3(a.position, b.position, t, path);
  const key = positionKey(position);
  if (key === positionKey(a.position) || key === positionKey(b.position)) {
    invalid(path, 'zero-length edge or split position rounds to an endpoint');
  }
  const result: Vertex = { id: newId, position };
  if (a.weights || b.weights) {
    const weights = new Map<string, number>();
    for (const [bone, weight] of Object.entries(a.weights ?? {})) weights.set(bone, weight * (1 - t));
    for (const [bone, weight] of Object.entries(b.weights ?? {})) weights.set(bone, (weights.get(bone) ?? 0) + weight * t);
    let sum = 0;
    for (const weight of weights.values()) sum += weight;
    if (sum === 0 && [a.weights, b.weights].some(map => map && Object.values(map).some(weight => weight > 0))) {
      invalid('split weights', 'influences are below representable precision');
    }
    for (const [bone, weight] of weights) {
      if (weight === 0) weights.delete(bone);
      else weights.set(bone, weight / sum);
    }
    result.weights = Object.fromEntries(weights);
  }
  for (const field of ['morphs', 'morphNormals'] as const) {
    if (!a[field] && !b[field]) continue;
    const deltas = new Map<string, Vec3>();
    const end = b[field];
    for (const [key, offset] of Object.entries(a[field] ?? {})) {
      deltas.set(key, blend3(offset, end && Object.hasOwn(end, key) ? end[key] : zero, t, `split ${field}.${key}`));
    }
    for (const [key, offset] of Object.entries(end ?? {})) {
      if (!deltas.has(key)) deltas.set(key, blend3(zero, offset, t, `split ${field}.${key}`));
    }
    result[field] = Object.fromEntries(deltas);
  }
  return result;
}

/**
 * Split a boundary or two-face edge in an implicit, corner-loop mesh. The fraction is from
 * a toward b regardless of face orientation. Sparse influences/offsets default to zero;
 * positive blended weights are normalized, while unweighted vertices stay unweighted.
 * Throws on invalid input. Existing JSON extension fields are preserved, not interpolated;
 * unchanged records are shared with the input. No input writes, including on failure.
 */
export function splitEdge(mesh: unknown, a: string, b: string, t: number, newId: string): Mesh {
  id(a, 'edge start'); id(b, 'edge end'); id(newId, 'new vertex ID');
  if (a === b) invalid('edge', 'endpoints must be distinct');
  if (!(typeof t === 'number' && t > 0 && t < 1)) invalid('split fraction', 'expected a number strictly between 0 and 1');
  const { mesh: source, vertices } = readMesh(mesh);
  const start = vertices.get(a), end = vertices.get(b);
  if (!start || !end) invalid('edge', `unknown endpoint in ${JSON.stringify([a, b])}`);
  if (vertices.has(newId)) invalid('new vertex ID', `duplicate vertex ID ${JSON.stringify(newId)}`);
  const inserted = splitVertex(start, end, t, newId, 'edge');
  const splitKey = positionKey(inserted.position);
  let hits = 0;
  const faces = source.faces.map((face, index) => {
    const path = `mesh.faces[${index}]`;
    const { corners } = face;
    for (let i = 0; i < corners.length; i++) {
      const first = corners[i], second = corners[(i + 1) % corners.length];
      const forward = first.vertex === a && second.vertex === b;
      if (!forward && !(first.vertex === b && second.vertex === a)) continue;
      if (++hits > 2) invalid('edge', `ambiguous non-manifold edge ${JSON.stringify([a, b])} (more than two incident faces)`);
      if (corners.some(corner => positionKey(vertices.get(corner.vertex)!.position) === splitKey)) {
        invalid(path, 'split position coincides with an existing face corner');
      }
      const corner = splitCorner(first, second, a, t, newId, `${path}.split corner`);
      const updated = corners.slice();
      updated.splice(i + 1, 0, corner);
      return { ...face, corners: updated };
    }
    return face;
  });
  if (hits === 0) invalid('edge', `no face has adjacent endpoints ${JSON.stringify([a, b])}`);
  const result = { ...source, vertices: [...source.vertices, inserted], faces };
  return readMesh(result).mesh;
}
