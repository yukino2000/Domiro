import { array, checkJson, id, invalid, readMesh, record, splitEdge, translate, tuple, type Mesh, type Vec3, type Vertex } from './mesh-edit';
import { assertAddedFaces, cutLoop, extrudeFaces, mirrorFaces, weldVertices } from './mesh-topology';
import { shadeByAngle } from './mesh-normals';

function operation(value: unknown): Record<string, unknown> {
  checkJson(value, 'op');
  return record(value, 'op');
}

function fields(op: Record<string, unknown>, ...expected: string[]): void {
  for (const name of Object.keys(op)) {
    if (name !== 'op' && !expected.includes(name)) invalid(`op.${name}`, 'unsupported field');
  }
}

function list(value: unknown, path: string): unknown[] {
  const items = array(value, path);
  if (items.length === 0) invalid(path, 'expected a nonempty array');
  return items;
}

function select<T>(value: unknown, path: string, index: ReadonlyMap<string, T>): Map<string, T> {
  const selected = new Map<string, T>();
  for (const [i, item] of list(value, path).entries()) {
    const name = id(item, `${path}[${i}]`);
    if (selected.has(name)) invalid(path, `duplicate selection ${JSON.stringify(name)}`);
    const entry = index.get(name);
    if (entry === undefined) invalid(path, `unknown ID ${JSON.stringify(name)}`);
    selected.set(name, entry);
  }
  return selected;
}

function displacement(value: unknown): Vec3 {
  const delta = tuple(value, 3, 'op.delta');
  if (delta.every(component => component === 0)) invalid('op.delta', 'expected a nonzero displacement');
  return delta;
}

function edgeIds(value: unknown, path: string): [string, string] {
  const edge = array(value, path);
  if (edge.length !== 2) invalid(path, 'expected two endpoint IDs');
  const a = id(edge[0], `${path}[0]`), b = id(edge[1], `${path}[1]`);
  if (a === b) invalid(path, 'edge endpoints must be distinct');
  return [a, b];
}

function fraction(value: unknown): number {
  if (typeof value !== 'number' || !(value > 0 && value < 1)) invalid('op.at', 'expected a split fraction strictly between 0 and 1');
  return value;
}

function normalizeWeights(weights: Map<string, number>, path: string): Map<string, number> {
  let max = 0;
  for (const weight of weights.values()) max = Math.max(max, weight);
  if (max === 0) invalid(path, 'expected a positive weight total; use null to clear weights');
  // Scale first so subnormal input totals do not round away relative proportions.
  let total = 0;
  for (const weight of weights.values()) total += weight / max;
  for (const [key, weight] of weights) {
    const normalized = (weight / max) / total;
    if (weight > 0 && normalized === 0) invalid(`${path}[${JSON.stringify(key)}]`, 'normalized weight is below representable precision');
    weights.set(key, normalized);
  }
  return weights;
}

function smoothWeights(mesh: Mesh, vertices: ReadonlyMap<string, Vertex>, selected: ReadonlyMap<string, Vertex>, strength: number): Mesh {
  if (strength === 0) return mesh;
  const neighbors = new Map<string, Set<string>>();
  for (const vertex of selected.keys()) neighbors.set(vertex, new Set());
  for (const { corners } of mesh.faces) {
    for (let i = 0; i < corners.length; i++) {
      const a = corners[i].vertex, b = corners[(i + 1) % corners.length].vertex;
      neighbors.get(a)?.add(b);
      neighbors.get(b)?.add(a);
    }
  }
  const snapshot = new Map<string, Map<string, number>>();
  function originalWeights(vertex: Vertex): ReadonlyMap<string, number> | undefined {
    const source = vertex.weights;
    if (!source) return undefined;
    let weights = snapshot.get(vertex.id);
    if (!weights) {
      const keys = Object.keys(source).sort();
      weights = normalizeWeights(new Map(keys.map(key => [key, source[key]])), `mesh vertex ${JSON.stringify(vertex.id)}.weights`);
      snapshot.set(vertex.id, weights);
    }
    return weights;
  }
  return { ...mesh, vertices: mesh.vertices.map(vertex => {
    const adjacent = neighbors.get(vertex.id);
    if (!adjacent) return vertex;
    const path = `mesh.smooth_weights vertex ${JSON.stringify(vertex.id)}`;
    const self = originalWeights(vertex);
    if (!self) invalid(path, 'selected vertex is unbound; assign weights before smoothing');
    const sum = new Map<string, number>();
    let count = 0;
    for (const name of [...adjacent].sort()) {
      const weights = originalWeights(vertices.get(name)!);
      if (!weights) continue;
      count++;
      for (const [key, weight] of weights) if (weight > 0) sum.set(key, (sum.get(key) ?? 0) + weight);
    }
    if (!count) invalid(path, 'selected vertex has no bound edge neighbors');
    const blended = new Map<string, number>();
    const keys = new Set([...self.keys(), ...sum.keys()]);
    for (const key of [...keys].sort()) {
      const a = self.get(key) ?? 0, b = sum.get(key) ?? 0;
      const weight = (1 - strength) * a + strength * (b / count);
      if (weight > 0) blended.set(key, weight);
      else if ((strength < 1 && a > 0) || b > 0) invalid(`${path}.weights[${JSON.stringify(key)}]`, 'blended weight is below representable precision');
    }
    return { ...vertex, weights: Object.fromEntries(normalizeWeights(blended, `${path}.weights`)) };
  }) };
}

function editDeformation(mesh: Mesh, vertices: ReadonlyMap<string, Vertex>, input: unknown, field: 'weights' | 'morphs'): Mesh {
  const edited = new Map<string, Vertex>();
  for (const [i, item] of list(input, 'op.rows').entries()) {
    const path = `op.rows[${i}]`;
    const row = record(item, path);
    for (const key of Object.keys(row)) {
      if (key !== 'vertex' && key !== field && !(field === 'morphs' && key === 'morphNormals'))
        invalid(`${path}.${key}`, 'unsupported field');
    }
    const name = id(row.vertex, `${path}.vertex`);
    const original = vertices.get(name);
    if (!original) invalid(`${path}.vertex`, `unknown vertex ID ${JSON.stringify(name)}`);
    if (edited.has(name)) invalid(`${path}.vertex`, `duplicate vertex ID ${JSON.stringify(name)}`);
    const next = { ...original };
    const at = `${path}.${field}`;
    const value = row[field];
    if (field === 'weights' && value === null) {
      delete next.weights;
    } else if (field === 'weights') {
      const weights = new Map<string, number>();
      for (const [key, weight] of Object.entries(record(value, at))) {
        id(key, `${at} joint ID`);
        if (typeof weight !== 'number' || weight < 0) invalid(`${at}[${JSON.stringify(key)}]`, 'expected a nonnegative weight');
        weights.set(key, weight);
      }
      next.weights = Object.fromEntries(normalizeWeights(weights, at));
    } else {
      const morphs = new Map(Object.entries(original.morphs ?? {}));
      const normals = new Map(Object.entries(original.morphNormals ?? {}));
      let edits = 0;
      for (const [key, map] of [['morphs', morphs], ['morphNormals', normals]] as const) {
        if (!Object.hasOwn(row, key)) continue;
        const fieldPath = `${path}.${key}`;
        const updates = Object.entries(record(row[key], fieldPath));
        if (!updates.length) invalid(fieldPath, 'expected at least one morph edit');
        edits += updates.length;
        for (const [target, delta] of updates) {
          const channel = `${fieldPath}[${JSON.stringify(target)}]`;
          id(target, `${fieldPath} morph ID`);
          if (delta === null) {
            if (!map.delete(target)) invalid(channel, 'cannot remove an unknown morph');
          } else {
            const [x, y, z] = tuple(delta, 3, channel);
            map.set(target, [x, y, z]);
          }
        }
      }
      if (!edits) invalid(at, 'expected at least one morph edit');
      for (const key of normals.keys()) {
        if (morphs.has(key)) continue;
        const changed = row.morphNormals as Record<string, unknown> | undefined;
        if (changed && Object.hasOwn(changed, key))
          invalid(`${path}.morphNormals[${JSON.stringify(key)}]`, 'expected a matching target in this vertex’s morphs');
        normals.delete(key); // Removing the position target removes its companion delta.
      }
      if (morphs.size) next.morphs = Object.fromEntries(morphs);
      else delete next.morphs;
      if (normals.size) next.morphNormals = Object.fromEntries(normals);
      else delete next.morphNormals;
    }
    edited.set(name, next);
  }
  if (field === 'morphs' && [...edited.values()].some(v => v.morphNormals)) {
    if (mesh.primitive === 'points') invalid('op.rows', 'morphNormals require triangle mesh corner normals');
    for (const face of mesh.faces) {
      if (face.corners.some(c => !c.normal && edited.get(c.vertex)?.morphNormals))
        invalid('op.rows', `face ${JSON.stringify(face.id)} requires a base normal on each corner using a morphNormals vertex`);
    }
  }
  // Only deformation fields change; positions and topology were already checked.
  return { ...mesh, vertices: mesh.vertices.map(vertex => edited.get(vertex.id) ?? vertex) };
}

/** Apply one JSON authoring operation. No writes to the input mesh or operation. */
export function applyMeshOp(asset: unknown, value: unknown): Mesh {
  const op = operation(value);
  if (op.op === 'mesh.split_edge') {
    fields(op, 'edge', 'at', 'newVertex');
    const [a, b] = edgeIds(op.edge, 'op.edge');
    return splitEdge(asset, a, b, fraction(op.at), id(op.newVertex, 'op.newVertex'));
  }
  const { mesh, vertices, faces } = readMesh(asset);
  switch (op.op) {
    case 'mesh.shade_by_angle': {
      fields(op, 'faces', 'degrees');
      if (typeof op.degrees !== 'number' || op.degrees < 0 || op.degrees > 180)
        invalid('op.degrees', 'expected an angle in [0,180]');
      const selected = 'faces' in op ? select(op.faces, 'op.faces', faces) : faces;
      return shadeByAngle(mesh, vertices, selected, op.degrees);
    }
    case 'mesh.set_weights':
    case 'mesh.set_morphs': {
      fields(op, 'rows');
      return editDeformation(mesh, vertices, op.rows, op.op === 'mesh.set_weights' ? 'weights' : 'morphs');
    }
    case 'mesh.smooth_weights': {
      fields(op, 'vertices', 'strength');
      if (typeof op.strength !== 'number' || op.strength < 0 || op.strength > 1) invalid('op.strength', 'expected a number in [0, 1]');
      return smoothWeights(mesh, vertices, select(op.vertices, 'op.vertices', vertices), op.strength);
    }
    case 'mesh.add_vertices': {
      fields(op, 'vertices');
      return readMesh({ ...mesh, vertices: [...mesh.vertices, ...list(op.vertices, 'op.vertices')] }).mesh;
    }
    case 'mesh.add_faces': {
      fields(op, 'faces');
      const next = readMesh({ ...mesh, faces: [...mesh.faces, ...list(op.faces, 'op.faces')] }).mesh;
      assertAddedFaces(next, new Set(next.faces.slice(mesh.faces.length).map(face => face.id)));
      return next;
    }
    case 'mesh.move': {
      fields(op, 'vertices', 'delta');
      const moved = select(op.vertices, 'op.vertices', vertices);
      const delta = displacement(op.delta);
      return readMesh({ ...mesh, vertices: mesh.vertices.map(vertex => moved.has(vertex.id)
        ? { ...vertex, position: translate(vertex.position, delta, `vertex ${JSON.stringify(vertex.id)}`) }
        : vertex) }).mesh;
    }
    case 'mesh.cut_loop': {
      fields(op, 'edges', 'faces', 'at', 'prefix');
      const edges = list(op.edges, 'op.edges').map((edge, i) => edgeIds(edge, `op.edges[${i}]`));
      const path = [...select(op.faces, 'op.faces', faces).values()];
      return readMesh(cutLoop(mesh, vertices, path, edges, fraction(op.at), id(op.prefix, 'op.prefix'))).mesh;
    }
    case 'mesh.extrude': {
      fields(op, 'faces', 'delta', 'prefix');
      return readMesh(extrudeFaces(mesh, vertices, select(op.faces, 'op.faces', faces), displacement(op.delta), id(op.prefix, 'op.prefix'))).mesh;
    }
    case 'mesh.mirror': {
      fields(op, 'faces', 'axis', 'at', 'prefix');
      const axis = op.axis === 'x' ? 0 : op.axis === 'y' ? 1 : op.axis === 'z' ? 2 : invalid('op.axis', 'expected x, y, or z');
      if (typeof op.at !== 'number') invalid('op.at', 'expected a plane coordinate');
      return readMesh(mirrorFaces(mesh, vertices, select(op.faces, 'op.faces', faces), axis, op.at, id(op.prefix, 'op.prefix'))).mesh;
    }
    case 'mesh.weld': {
      fields(op, 'pairs');
      const replacements = new Map<string, string>();
      const targets = new Set<string>();
      for (const [i, item] of list(op.pairs, 'op.pairs').entries()) {
        const path = `op.pairs[${i}]`;
        const pair = record(item, path);
        for (const key of Object.keys(pair)) if (key !== 'keep' && key !== 'remove') invalid(`${path}.${key}`, 'unsupported field');
        const keep = id(pair.keep, `${path}.keep`), remove = id(pair.remove, `${path}.remove`);
        if (keep === remove || replacements.has(remove)) invalid(path, 'expected distinct IDs and a unique remove ID');
        if (!vertices.has(keep) || !vertices.has(remove)) invalid(path, 'unknown keep or remove vertex ID');
        targets.add(keep);
        replacements.set(remove, keep);
      }
      for (const target of targets) if (replacements.has(target)) invalid('op.pairs', 'a kept vertex cannot also be removed');
      return weldVertices(mesh, vertices, replacements, targets);
    }
    default: return invalid('op.op', 'expected mesh.add_vertices, mesh.add_faces, mesh.move, mesh.split_edge, mesh.cut_loop, mesh.extrude, mesh.mirror, mesh.weld, mesh.set_weights, mesh.set_morphs, mesh.shade_by_angle or mesh.smooth_weights');
  }
}
