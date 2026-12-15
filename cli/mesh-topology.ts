import { invalid, readMesh, safeNumber, splitCorner, splitVertex, translate, type Face, type Mesh, type Vec2, type Vec3, type Vertex } from './mesh-edit';
import { unitVector } from './render-materials';

type HalfEdge = { face: Face; corner: number; from: string; to: string };

const edgeKey = (a: string, b: string): string => JSON.stringify(a < b ? [a, b] : [b, a]);

function edgeIncidences(faces: Iterable<Face>): Map<string, HalfEdge[]> {
  const edges = new Map<string, HalfEdge[]>();
  for (const face of faces) {
    const { corners } = face;
    for (let corner = 0; corner < corners.length; corner++) {
      const from = corners[corner].vertex, to = corners[(corner + 1) % corners.length].vertex;
      const key = edgeKey(from, to);
      const entry = { face, corner, from, to };
      const edge = edges.get(key);
      if (edge) edge.push(entry);
      else edges.set(key, [entry]);
    }
  }
  return edges;
}

function assertOrientedEdge(edge: HalfEdge[], path: string): void {
  const [first, second] = edge;
  if (edge.length > 2 || (second && first.from === second.from)) {
    invalid(path, `non-manifold or inconsistently wound edge ${JSON.stringify([first.from, first.to])} on faces ${edge.map(hit => JSON.stringify(hit.face.id)).join(', ')}`);
  }
}

type Adjacency = Map<string, string[]>;
function link(adjacency: Adjacency, a: string, b: string): void {
  for (const [from, to] of [[a, b], [b, a]]) {
    const neighbors = adjacency.get(from);
    if (neighbors) neighbors.push(to);
    else adjacency.set(from, [to]);
  }
}

function assertConnected(nodes: Iterable<string>, adjacency: Adjacency, path: string, subject: string): void {
  const unseen = new Set(nodes);
  const first = unseen.values().next().value;
  if (first === undefined) return;
  const stack = [first];
  unseen.delete(first);
  while (stack.length) {
    for (const neighbor of adjacency.get(stack.pop()!) ?? []) {
      if (unseen.delete(neighbor)) stack.push(neighbor);
    }
  }
  if (unseen.size) invalid(path, `${subject} is disconnected at ${JSON.stringify(unseen.values().next().value)}`);
}

function assertDistinctFaces(faces: Face[], modified: ReadonlySet<string>, path: string): void {
  const seen = new Map<string, Face>();
  for (const face of faces) {
    const key = JSON.stringify(face.corners.map(corner => corner.vertex).sort());
    const other = seen.get(key);
    if (other && (modified.has(face.id) || modified.has(other.id))) {
      invalid(path, `faces ${JSON.stringify([face.id, other.id])} use the same vertex set`);
    }
    seen.set(key, face);
  }
}

export function assertAddedFaces(mesh: Mesh, added: ReadonlySet<string>): void {
  const path = 'mesh.add_faces';
  assertDistinctFaces(mesh.faces, added, path);
  for (const edge of edgeIncidences(mesh.faces).values()) {
    if (edge.some(hit => added.has(hit.face.id))) assertOrientedEdge(edge, path);
  }
}

function areaVector(points: Vec3[]): Vec3 {
  // Scale face-local points before multiplying to avoid underflow on tiny meshes.
  const [ox, oy, oz] = points[0];
  let scale = 0;
  for (const [x, y, z] of points) scale = Math.max(scale, Math.abs(x - ox), Math.abs(y - oy), Math.abs(z - oz));
  if (scale === 0) return [0, 0, 0];
  let px = 0, py = 0, pz = 0, nx = 0, ny = 0, nz = 0;
  for (const [x, y, z] of points) {
    const ax = (x - ox) / scale, ay = (y - oy) / scale, az = (z - oz) / scale;
    nx += py * az - pz * ay;
    ny += pz * ax - px * az;
    nz += px * ay - py * ax;
    px = ax; py = ay; pz = az;
  }
  return [nx, ny, nz];
}

function extrusionSign(face: Face, vertices: ReadonlyMap<string, Vertex>, delta: Vec3): number {
  const [nx, ny, nz] = areaVector(face.corners.map(corner => vertices.get(corner.vertex)!.position));
  const directionScale = Math.max(...delta.map(Math.abs));
  const dx = delta[0] / directionScale, dy = delta[1] / directionScale, dz = delta[2] / directionScale;
  const alignment = nx * dx + ny * dy + nz * dz;
  if (Math.abs(alignment) <= 1e-12 * Math.hypot(nx, ny, nz) * Math.hypot(dx, dy, dz)) {
    invalid('mesh.extrude', `displacement is tangent to selected face ${JSON.stringify(face.id)}`);
  }
  return Math.sign(alignment);
}

/** Cut opposite sides of each quad in an explicit boundary-to-boundary strip or closed ring. */
export function cutLoop(mesh: Mesh, vertices: ReadonlyMap<string, Vertex>, faces: Face[], edges: [string, string][], t: number, prefix: string): Mesh {
  const path = 'mesh.cut_loop';
  const closed = faces.length === edges.length;
  if (edges.length < 2 || (!closed && faces.length !== edges.length - 1)) {
    invalid(path, 'an open strip needs one more edge than faces; a closed ring needs equal counts');
  }
  const incidences = edgeIncidences(mesh.faces);
  const seen = new Set<string>();
  const cuts = edges.map(([from, to], i) => {
    const at = `${path} edge ${JSON.stringify([from, to])}`;
    const key = edgeKey(from, to);
    if (seen.has(key)) invalid(at, 'repeated edge');
    seen.add(key);
    const hits = incidences.get(key);
    if (!hits) invalid(at, 'edge not found');
    assertOrientedEdge(hits, at);
    const previous = i === 0 ? (closed ? faces.at(-1) : undefined) : faces[i - 1];
    const next = faces.at(i);
    if (hits.length !== (previous && next ? 2 : 1) ||
        (previous && !hits.some(hit => hit.face === previous)) || (next && !hits.some(hit => hit.face === next))) {
      invalid(at, 'incident faces do not match the path; open endpoints must be boundary edges');
    }
    const vertex = splitVertex(vertices.get(from)!, vertices.get(to)!, t, `${prefix}:v:${i}`, at);
    if (vertices.has(vertex.id)) invalid(at, `duplicate vertex ID ${JSON.stringify(vertex.id)}`);
    return { from, vertex, hits };
  });
  const replacements = new Map<string, [Face, Face]>();
  for (const [i, face] of faces.entries()) {
    const at = `${path} face ${JSON.stringify(face.id)}`;
    const entry = cuts[i], exit = cuts[(i + 1) % cuts.length];
    const a = entry.hits.find(hit => hit.face === face)!.corner;
    const b = exit.hits.find(hit => hit.face === face)!.corner;
    const { corners } = face;
    if (corners.length !== 4 || (a + 2) % 4 !== b) invalid(at, 'cut must cross opposite edges of a quad');
    const p = corners[(a + 1) % 4], q = corners[b], r = corners[(b + 1) % 4], s = corners[a];
    const start = splitCorner(s, p, entry.from, t, entry.vertex.id, `${at} entry`);
    const end = splitCorner(q, r, exit.from, t, exit.vertex.id, `${at} exit`);
    // A chord outside a concave quad can create simple loops with reversed winding.
    const pPos = vertices.get(p.vertex)!.position, qPos = vertices.get(q.vertex)!.position;
    const rPos = vertices.get(r.vertex)!.position, sPos = vertices.get(s.vertex)!.position;
    const [nx, ny, nz] = areaVector([sPos, pPos, qPos, rPos]);
    const first = areaVector([entry.vertex.position, pPos, qPos, exit.vertex.position]);
    const second = areaVector([exit.vertex.position, rPos, sPos, entry.vertex.position]);
    for (const [x, y, z] of [first, second]) {
      if (!(x * nx + y * ny + z * nz > 0)) invalid(at, 'cut leaves the face interior or collapses a half');
    }
    replacements.set(face.id, [
      { ...face, corners: [start, p, q, end] },
      { ...face, id: `${prefix}:face:${face.id}`, corners: [end, r, s, start] },
    ]);
  }
  return {
    ...mesh,
    vertices: [...mesh.vertices, ...cuts.map(cut => cut.vertex)],
    faces: mesh.faces.flatMap(face => replacements.get(face.id) ?? [face]),
  };
}

// The cap keeps each selected face's ID and UV chart. Only its region boundary grows walls.
export function extrudeFaces(mesh: Mesh, vertices: ReadonlyMap<string, Vertex>, selection: ReadonlyMap<string, Face>, delta: Vec3, prefix: string): Mesh {
  const path = 'mesh.extrude';
  const boundary: HalfEdge[] = [];
  const adjacency: Adjacency = new Map();
  const incoming = new Set<string>(), outgoing = new Set<string>();
  for (const edge of edgeIncidences(mesh.faces).values()) {
    const selected = edge.filter(hit => selection.has(hit.face.id));
    if (!selected.length) continue;
    assertOrientedEdge(edge, path);
    if (selected.length === 2) {
      link(adjacency, selected[0].face.id, selected[1].face.id);
    } else {
      const [side] = selected;
      if (incoming.has(side.to) || outgoing.has(side.from)) invalid(path, `branching region boundary at edge ${JSON.stringify([side.from, side.to])}`);
      incoming.add(side.to);
      outgoing.add(side.from);
      boundary.push(side);
    }
  }
  assertConnected(selection.keys(), adjacency, path, 'selected face region');
  if (!boundary.length) invalid(path, 'a closed selection has no boundary to extrude');
  for (const name of incoming) if (!outgoing.has(name)) invalid(path, `open region boundary at vertex ${JSON.stringify(name)}`);

  const copies = new Map<string, Vertex>();
  let side = 0;
  const caps = mesh.faces.map(face => {
    if (!selection.has(face.id)) return face;
    const sign = extrusionSign(face, vertices, delta);
    if (side && side !== sign) invalid(path, `displacement crosses opposite sides of selected face ${JSON.stringify(face.id)}`);
    side = sign;
    const corners = face.corners.map(corner => {
      const source = vertices.get(corner.vertex)!;
      let next = copies.get(source.id);
      if (!next) {
        next = { ...source, id: `${prefix}:${source.id}`, position: translate(source.position, delta, `${path} vertex ${JSON.stringify(source.id)}`) };
        copies.set(source.id, next);
      }
      return { ...corner, vertex: next.id };
    });
    return { ...face, corners };
  });
  const walls: Face[] = boundary.map(({ face, corner, from, to }, index) => {
    const id = `${prefix}:side:${face.id}:${corner}`;
    const a = vertices.get(from)!, b = vertices.get(to)!;
    const capA = copies.get(from)!, capB = copies.get(to)!;
    const wall: Face = { id, corners: [] };
    if (face.material !== undefined) wall.material = face.material;
    const normal = face.corners[0].normal
      ? unitVector(areaVector([a.position, b.position, capB.position, capA.position]), `${path} wall ${JSON.stringify(id)}`)
      : undefined;
    const uv: Vec2[] = [[0, 0], [1, 0], [1, 1], [0, 1]];
    wall.corners = [a, b, capB, capA].map((vertex, i) => ({
      vertex: vertex.id, uv: uv[i],
      ...(face.corners[0].uv2 ? { uv2: [(index + uv[i][0]) / boundary.length, uv[i][1]] as Vec2 } : {}),
      ...(normal ? { normal } : {}),
    }));
    return wall;
  });
  // Existing base IDs survive, including those no longer referenced by a cap.
  return { ...mesh, vertices: [...mesh.vertices, ...copies.values()], faces: [...caps, ...walls] };
}

export function mirrorFaces(mesh: Mesh, vertices: ReadonlyMap<string, Vertex>, selection: ReadonlyMap<string, Face>, axis: 0 | 1 | 2, at: number, prefix: string): Mesh {
  const path = 'mesh.mirror';
  let side = 0;
  const copies = new Map<string, Vertex>();
  const faces: Face[] = [];
  for (const face of mesh.faces) {
    if (!selection.has(face.id)) continue;
    let hasOffPlaneCorner = false;
    const corners = face.corners.map(corner => {
      const vertex = vertices.get(corner.vertex)!;
      const distance = vertex.position[axis] - at;
      if (distance !== 0) {
        hasOffPlaneCorner = true;
        if (side && Math.sign(distance) !== side) invalid(path, 'selected faces must lie on one side of the mirror plane');
        side = Math.sign(distance);
      }
      let next = copies.get(vertex.id);
      if (!next) {
        const position: Vec3 = [...vertex.position];
        position[axis] = safeNumber(at - distance, `${path} vertex ${JSON.stringify(vertex.id)}`);
        if (distance !== 0 && Math.sign(position[axis] - at) !== -Math.sign(distance)) invalid(path, 'reflection rounds to the mirror plane');
        next = { ...vertex, id: `${prefix}:${vertex.id}`, position };
        for (const field of ['morphs', 'morphNormals'] as const) {
          if (!vertex[field]) continue;
          next[field] = Object.fromEntries(Object.entries(vertex[field]).map(([key, delta]) => {
            const reflected: Vec3 = [...delta];
            reflected[axis] = delta[axis] === 0 ? 0 : -delta[axis];
            return [key, reflected];
          }));
        }
        copies.set(vertex.id, next);
      }
      if (!corner.normal) return { ...corner, vertex: next.id };
      const normal: Vec3 = [...corner.normal];
      normal[axis] = normal[axis] === 0 ? 0 : -normal[axis];
      return { ...corner, vertex: next.id, normal };
    });
    if (!hasOffPlaneCorner) invalid(path, `face ${JSON.stringify(face.id)} lies entirely on the mirror plane`);
    // A reflection changes handedness. Keep UV and all corner data attached while reversing winding.
    corners.reverse();
    faces.push({ ...face, id: `${prefix}:${face.id}`, corners });
  }
  return { ...mesh, vertices: [...mesh.vertices, ...copies.values()], faces: [...mesh.faces, ...faces] };
}

function sameJson(a: unknown, b: unknown): boolean {
  if (a === b) return true;
  if (typeof a !== 'object' || a === null || typeof b !== 'object' || b === null || Array.isArray(a) !== Array.isArray(b)) return false;
  const left = Object.entries(a);
  return left.length === Object.keys(b).length && left.every(([key, value]) => Object.hasOwn(b, key) && sameJson(value, (b as Record<string, unknown>)[key]));
}

export function weldVertices(mesh: Mesh, vertices: ReadonlyMap<string, Vertex>, replacements: ReadonlyMap<string, string>, targets: ReadonlySet<string>): Mesh {
  const path = 'mesh.weld';
  for (const [remove, keep] of replacements) {
    const winner = vertices.get(keep)!, loser = vertices.get(remove)!;
    const keys = new Set([...Object.keys(winner), ...Object.keys(loser)]);
    for (const key of keys) {
      if (key === 'id' || (Object.hasOwn(winner, key) === Object.hasOwn(loser, key) && sameJson(winner[key], loser[key]))) continue;
      const affected = mesh.faces.filter(face => face.corners.some(corner => corner.vertex === remove || corner.vertex === keep));
      invalid(path, `vertices ${JSON.stringify([keep, remove])} differ in ${JSON.stringify(key)}; affected faces ${JSON.stringify(affected.map(face => face.id))}`);
    }
  }
  const modified = new Set<string>();
  const faces = mesh.faces.map(face => {
    if (!face.corners.some(corner => replacements.has(corner.vertex))) return face;
    modified.add(face.id);
    return { ...face, corners: face.corners.map(corner => {
      const keep = replacements.get(corner.vertex);
      return keep === undefined ? corner : { ...corner, vertex: keep };
    }) };
  });
  const result = readMesh({ ...mesh, vertices: mesh.vertices.filter(vertex => !replacements.has(vertex.id)), faces }).mesh;
  assertDistinctFaces(faces, modified, path);
  const incident = new Map<string, Set<string>>(), adjacency = new Map<string, Adjacency>();
  for (const edge of edgeIncidences(faces).values()) {
    const [first, second] = edge;
    for (const endpoint of [first.from, first.to]) {
      if (!targets.has(endpoint)) continue;
      assertOrientedEdge(edge, path);
      const ids = incident.get(endpoint) ?? new Set<string>();
      for (const hit of edge) ids.add(hit.face.id);
      incident.set(endpoint, ids);
      if (second) {
        const neighbors = adjacency.get(endpoint) ?? new Map();
        link(neighbors, first.face.id, second.face.id);
        adjacency.set(endpoint, neighbors);
      }
    }
  }
  for (const [vertex, ids] of incident) {
    assertConnected(ids, adjacency.get(vertex) ?? new Map(), path, `face fan at ${JSON.stringify(vertex)}`);
  }
  return result;
}
