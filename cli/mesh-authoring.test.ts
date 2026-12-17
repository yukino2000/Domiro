import { expect, test } from 'bun:test';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { inspectScene } from './assets';
import { decodeMesh, encodeMesh } from './mesh-codec';
import { initProject } from './init';
import { applyMeshOp } from './mesh-authoring';
import type { Face, Mesh, Vec2, Vec3, Vertex } from './mesh-edit';
import { compilePoseAssets } from './pose-assets';

const blank: Mesh = { format: 'domiro.mesh/1', vertices: [], faces: [] };
const vertices: Vertex[] = [
  { id: 'a', position: [0, 0, 0], weights: { root: 1 }, morphs: { shift: [0, 1, 0] } },
  { id: 'b', position: [2, 0, 0], weights: { root: 0.4, tip: 0.6 }, morphs: { shift: [1, 2, 3] } },
  { id: 'c', position: [0, 2, 0], morphs: { shift: [0, 2, 0] } },
  { id: 'd', position: [2, 2, 0] },
];
const front: Face = { id: 'front', corners: [
  { vertex: 'a', uv: [0, 0] }, { vertex: 'b', uv: [1, 0] }, { vertex: 'c', uv: [0, 1] },
] };
const back: Face = { id: 'back', corners: [
  { vertex: 'c', uv: [2, 1] }, { vertex: 'b', uv: [3, 0] }, { vertex: 'd', uv: [3, 1] },
] };

function patch(faces: Face[] = [front, back]): Mesh {
  return applyMeshOp(applyMeshOp(blank, { op: 'mesh.add_vertices', vertices }), { op: 'mesh.add_faces', faces });
}

const loop = (face: Face) => face.corners.map(corner => corner.vertex);

test('angle shading crosses UV seams, not creases, unselected faces, or vertex-only contacts', () => {
  const side: Face = { id:'side', corners:[
    {vertex:'b',uv:[0,0]}, {vertex:'a',uv:[8,0], uvNote:'seam'}, {vertex:'z',uv:[0,1]} ] };
  const point: Face = {id:'point',corners:['a','p','q'].map(vertex=>({vertex,uv:[0,0]}))};
  const mesh: Mesh = {...blank, vertices:[...vertices,
    {id:'z',position:[0,0,3]}, {id:'p',position:[0,-2,0]}, {id:'q',position:[0,0,-3]}],
    faces:[front,side,point]};
  const shade = (degrees:number, faces?:string[]) => applyMeshOp(mesh,
    {op:'mesh.shade_by_angle',degrees,...(faces?{faces}:{})});
  const out = shade(90);
  expect(out.faces[0].corners[0].normal![1]).toBeCloseTo(Math.SQRT1_2, 12);
  expect(out.faces[0].corners[0].normal![2]).toBeCloseTo(Math.SQRT1_2, 12);
  expect(out.faces[1].corners[1]).toEqual({...side.corners[1],normal:out.faces[0].corners[0].normal!});
  expect(out.faces[2].corners[0].normal).toEqual([1,0,0]);
  expect(out.vertices).toEqual(mesh.vertices);
  expect(shade(89).faces[0].corners[0].normal).toEqual([0,0,1]);
  expect(shade(120,['front']).faces).toEqual([shade(89).faces[0],side,point]);
  expect(mesh.faces[0].corners[0].normal).toBeUndefined();
  expect(()=>shade(181)).toThrow(/degrees/);
  expect(()=>shade(90,['other'])).toThrow(/unknown ID/);
});

test('authors stable IDs from blank, moves only selected source points, and rejects collapsing a face', () => {
  const source = patch();
  const moved = applyMeshOp(source, { op: 'mesh.move', vertices: ['b', 'd'], delta: [1, 0, 0] });
  expect(moved.vertices.map(({ id, position }) => [id, position])).toEqual([
    ['a', [0, 0, 0]], ['b', [3, 0, 0]], ['c', [0, 2, 0]], ['d', [3, 2, 0]],
  ]);
  expect(moved.vertices[1]).toEqual({ ...vertices[1], position: [3, 0, 0] });
  expect(moved.faces).toEqual([front, back]);
  expect(blank).toEqual({ format: 'domiro.mesh/1', vertices: [], faces: [] });
  expect(source.vertices).toEqual(vertices);
  expect(() => applyMeshOp(source, { op: 'mesh.move', vertices: ['b'], delta: [-2, 0, 0] })).toThrow(/mesh.faces\[0\]/);
  expect(() => applyMeshOp(source, { op: 'mesh.add_vertices', vertices: [vertices[0]] })).toThrow(/duplicate vertex ID/);
  expect(() => applyMeshOp(source, { op: 'mesh.add_faces', faces: [{ ...front, id: 'same' }] })).toThrow(/same vertex set/);
  expect(() => applyMeshOp(source, { op: 'mesh.move', vertices: ['b', 'b'], delta: [1, 0, 0] })).toThrow(/duplicate selection/);
});

test('extrudes a contiguous UV-seamed patch once with shared cap vertices and boundary-only walls', () => {
  const source = patch();
  const next = applyMeshOp(source, { op: 'mesh.extrude', faces: ['back', 'front'], delta: [0, 0, 2], prefix: 'cap' });
  expect(next.faces.map(face => [face.id, loop(face)])).toEqual([
    ['front', ['cap:a', 'cap:b', 'cap:c']], ['back', ['cap:c', 'cap:b', 'cap:d']],
    ['cap:side:front:0', ['a', 'b', 'cap:b', 'cap:a']], ['cap:side:front:2', ['c', 'a', 'cap:a', 'cap:c']],
    ['cap:side:back:1', ['b', 'd', 'cap:d', 'cap:b']], ['cap:side:back:2', ['d', 'c', 'cap:c', 'cap:d']],
  ]);
  expect(next.faces[0].corners[1].uv).toEqual([1, 0]);
  expect(next.faces[1].corners[1].uv).toEqual([3, 0]);
  expect(next.faces[2].corners.map(corner => corner.uv)).toEqual([[0, 0], [1, 0], [1, 1], [0, 1]]);
  expect(next.vertices.find(vertex => vertex.id === 'cap:b')).toEqual({ ...vertices[1], id: 'cap:b', position: [2, 0, 2] });
  const split = applyMeshOp(next, { op: 'mesh.split_edge', edge: ['cap:a', 'cap:b'], at: 0.5, newVertex: 'middle' });
  expect(split.vertices.at(-1)).toEqual({ id: 'middle', position: [1, 0, 2], weights: { root: 0.7, tip: 0.3 }, morphs: { shift: [0.5, 1.5, 1.5] } });
  expect(split.faces.filter(face => loop(face).includes('middle')).map(face => face.id)).toEqual(['front', 'cap:side:front:0']);
  expect(source.faces).toEqual([front, back]);
});

test('keeps the outside face attached, and rejects tangent, disconnected, and overoccupied extrusions', () => {
  const source = patch();
  const extrude = { op: 'mesh.extrude', faces: ['front'], delta: [0, 0, 1], prefix: 'cap' };
  const extruded = applyMeshOp(source, extrude);
  expect(extruded.faces[1]).toEqual(back);
  expect(loop(extruded.faces.find(face => face.id === 'cap:side:front:1')!)).toEqual(['b', 'c', 'cap:c', 'cap:b']);
  expect(() => applyMeshOp(source, { ...extrude, delta: [1, 1, 0] })).toThrow(/tangent/);
  const disconnected = applyMeshOp(source, { op: 'mesh.mirror', faces: ['front'], axis: 'x', at: -1, prefix: 'copy' });
  expect(() => applyMeshOp(disconnected, { ...extrude, faces: ['front', 'copy:front'] })).toThrow(/disconnected/);
  const occupied = { ...source, faces: [...source.faces, { id: 'third', corners: [front.corners[1], front.corners[2], back.corners[2]] }] };
  expect(() => applyMeshOp(occupied, extrude)).toThrow(/non-manifold.*third/);
});

test('mirrors morph vectors and winding, then explicitly welds the seam without overwriting per-face UVs', () => {
  const right = patch([front]);
  const mirrored = applyMeshOp(right, { op: 'mesh.mirror', faces: ['front'], axis: 'x', at: 0, prefix: 'left' });
  expect(loop(mirrored.faces[1])).toEqual(['left:c', 'left:b', 'left:a']);
  expect(mirrored.faces[1].corners.map(corner => corner.uv)).toEqual([[0, 1], [1, 0], [0, 0]]);
  expect(mirrored.vertices.find(vertex => vertex.id === 'left:b')).toEqual({
    id: 'left:b', position: [-2, 0, 0], weights: { root: 0.4, tip: 0.6 }, morphs: { shift: [-1, 2, 3] },
  });
  const addedUv: Vec2 = [7, 8];
  const seamVariant = { ...mirrored, faces: [mirrored.faces[0], { ...mirrored.faces[1], corners: mirrored.faces[1].corners.map(corner =>
    corner.vertex === 'left:a' ? { ...corner, uv: addedUv } : corner) }] };
  expect(() => applyMeshOp(seamVariant, { op: 'mesh.weld', pairs: [{ keep: 'a', remove: 'left:a' }] })).toThrow(/face fan.*disconnected/);
  const welded = applyMeshOp(seamVariant, { op: 'mesh.weld', pairs: [{ keep: 'a', remove: 'left:a' }, { keep: 'c', remove: 'left:c' }] });
  expect(loop(welded.faces[1])).toEqual(['c', 'left:b', 'a']);
  expect(welded.faces.map(face => face.corners.find(corner => corner.vertex === 'a')!.uv)).toEqual([[0, 0], [7, 8]]);
  expect(welded.vertices.map(vertex => vertex.id)).toEqual(['a', 'b', 'c', 'd', 'left:b']);
  const split = applyMeshOp(welded, { op: 'mesh.split_edge', edge: ['a', 'c'], at: 0.5, newVertex: 'joined' });
  expect(split.faces.map(face => face.corners.find(corner => corner.vertex === 'joined')!.uv)).toEqual([[0, 0.5], [3.5, 4.5]]);
});

test('rejects weld disagreements before changing topology and never silently welds a reflected plane', () => {
  const source = patch([front]);
  expect(() => applyMeshOp(source, { op: 'mesh.mirror', faces: ['front'], axis: 'z', at: 0, prefix: 'plane' })).toThrow(/entirely on the mirror plane/);
  expect(() => applyMeshOp(source, { op: 'mesh.mirror', faces: ['front'], axis: 'x', at: 1, prefix: 'straddle' })).toThrow(/one side/);
  const next = applyMeshOp(source, { op: 'mesh.add_vertices', vertices: [
    { ...vertices[0], id: 'different-weight', weights: { root: 0.5 } },
    { ...vertices[0], id: 'different-morph', morphs: { shift: [0, 2, 0] } },
    { ...vertices[0], id: 'different-position', position: [0, 0, 1] },
  ] });
  const before = structuredClone(next);
  for (const [variant, reason] of [['different-weight', 'weights'], ['different-morph', 'morphs'], ['different-position', 'position']]) {
    expect(() => applyMeshOp(next, { op: 'mesh.weld', pairs: [{ keep: 'a', remove: variant }] })).toThrow(new RegExp(`a.*${variant}.*${reason}.*front`));
  }
  expect(next).toEqual(before);
});

test('writes authored geometry that compiles with the same source IDs and separate seam render vertices', () => {
  const dir = mkdtempSync(join(tmpdir(), 'domiro-authoring-'));
  try {
    const { projectRoot } = initProject(join(dir, 'desk'));
    const meshPath = inspectScene(projectRoot).meshes[0].path;
    const mesh = applyMeshOp(patch(), { op: 'mesh.extrude', faces: ['front', 'back'], delta: [0, 0, 2], prefix: 'cap' });
    writeFileSync(join(projectRoot, meshPath), encodeMesh(mesh));
    const [compiled] = inspectScene(projectRoot).meshes;
    expect(compiled.triangles.map(triangle => triangle.faceId)).toEqual([
      'front', 'back', 'cap:side:front:0', 'cap:side:front:0', 'cap:side:front:2', 'cap:side:front:2',
      'cap:side:back:1', 'cap:side:back:1', 'cap:side:back:2', 'cap:side:back:2',
    ]);
    const first = ['front', 'back'].map(faceId => compiled.triangles.find(triangle => triangle.faceId === faceId)!);
    const corners = first.map(triangle => triangle.indices.map(index => compiled.vertices[index]).find(vertex => vertex.sourceVertexId === 'cap:b')!);
    expect(corners.map(vertex => vertex.uv)).toEqual([[1, 0], [3, 0]]);
    expect(corners.map(vertex => vertex.weights)).toEqual([vertices[1].weights, vertices[1].weights]);
    expect(corners.map(vertex => vertex.morphs)).toEqual([vertices[1].morphs, vertices[1].morphs]);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('authors an attributed tube from blank and cuts an actual closed ring of eight quads', () => {
  const outline = ['a', 'b', 'd', 'c'];
  const material = 'materials/tube.material.json';
  const uv: Vec2[] = [[0, 0], [1, 0], [1, 1], [0, 1]];
  const cap: Face = { id: 'cap', material, corners: outline.map((vertex, i) => ({
    vertex, uv: uv[i], uv2: [uv[i][0] + 5, uv[i][1] + 7], normal: [0, 0, 2],
  })) };
  const tube = applyMeshOp(patch([cap]), { op: 'mesh.extrude', faces: ['cap'], delta: [0, 0, 2], prefix: 'rise' });
  const walls = outline.map((_, i) => `rise:side:cap:${i}`);
  const edges = outline.map(vertex => [vertex, `rise:${vertex}`]);
  const ring = applyMeshOp(tube, { op: 'mesh.cut_loop', faces: walls, edges, at: 0.25, prefix: 'ring' });
  expect(ring.faces[0]).toEqual({ ...cap, corners: cap.corners.map(corner => ({ ...corner, vertex: `rise:${corner.vertex}` })) });
  expect(ring.faces.every(face => face.material === material)).toBe(true);
  expect(ring.faces.slice(1).map(face => [face.id, loop(face)])).toEqual([
    [walls[0], ['ring:v:0', 'a', 'b', 'ring:v:1']],
    [`ring:face:${walls[0]}`, ['ring:v:1', 'rise:b', 'rise:a', 'ring:v:0']],
    [walls[1], ['ring:v:1', 'b', 'd', 'ring:v:2']],
    [`ring:face:${walls[1]}`, ['ring:v:2', 'rise:d', 'rise:b', 'ring:v:1']],
    [walls[2], ['ring:v:2', 'd', 'c', 'ring:v:3']],
    [`ring:face:${walls[2]}`, ['ring:v:3', 'rise:c', 'rise:d', 'ring:v:2']],
    [walls[3], ['ring:v:3', 'c', 'a', 'ring:v:0']],
    [`ring:face:${walls[3]}`, ['ring:v:0', 'rise:a', 'rise:c', 'ring:v:3']],
  ]);
  expect(ring.faces[1].corners[0]).toEqual({ vertex: 'ring:v:0', uv: [0, 0.25], uv2: [0, 0.25], normal: [0, -1, 0] });
  expect(ring.faces[7].corners[3]).toEqual({ vertex: 'ring:v:0', uv: [1, 0.25], uv2: [1, 0.25], normal: [-1, 0, 0] });
  expect(ring.faces[3].corners[0].uv2).toEqual([0.25, 0.25]);
  expect(ring.vertices.find(vertex => vertex.id === 'ring:v:1')).toEqual({ ...vertices[1], id: 'ring:v:1', position: [2, 0, 0.5] });
  const snapshot = structuredClone(tube);
  expect(() => applyMeshOp(tube, { op: 'mesh.cut_loop', faces: walls.slice(0, 3), edges, at: 0.25, prefix: 'ring' })).toThrow(/boundary edges/);
  expect(tube).toEqual(snapshot);
  const dir = mkdtempSync(join(tmpdir(), 'domiro-authoring-ring-'));
  try {
    const { projectRoot } = initProject(join(dir, 'desk'));
    const meshPath = inspectScene(projectRoot).meshes[0].path;
    mkdirSync(join(projectRoot, 'materials'), { recursive: true });
    writeFileSync(join(projectRoot, material), JSON.stringify({ format: 'domiro.material/1', baseColorFactor: [0.2, 0.4, 0.6, 1] }));
    writeFileSync(join(projectRoot, meshPath), encodeMesh(ring));
    const [compiled] = inspectScene(projectRoot).meshes;
    const variants = compiled.vertices.filter(vertex => vertex.sourceVertexId === 'ring:v:0');
    expect(variants.map(({ uv2, normal, weights }) => ({ uv2, normal, weights }))).toEqual([
      { uv2: [0, 0.25], normal: [0, -1, 0], weights: { root: 1 } },
      { uv2: [1, 0.25], normal: [-1, 0, 0], weights: { root: 1 } },
    ]);
    expect(compiled.triangles.map(triangle => triangle.material)).toEqual(Array(18).fill(material));
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('cuts an open boundary-to-boundary strip and leaves each join welded across two original faces', () => {
  const points: Vertex[] = ['a', 'b', 'c', 'd', 'e', 'f'].map((id, i) => ({ id, position: [Math.floor(i / 2), i % 2, 0] }));
  const faces: Face[] = [['a', 'c', 'd', 'b'], ['c', 'e', 'f', 'd']].map((ring, i) => ({
    id: `p${i}`, corners: ring.map((vertex, j) => ({ vertex, uv: [j, i] })),
  }));
  const source = applyMeshOp(applyMeshOp(blank, { op: 'mesh.add_vertices', vertices: points }), { op: 'mesh.add_faces', faces });
  const result = applyMeshOp(source, { op: 'mesh.cut_loop', faces: ['p0', 'p1'], edges: [['a', 'b'], ['d', 'c'], ['e', 'f']], at: 0.25, prefix: 'strip' });
  expect(result.faces.map(loop)).toEqual([
    ['strip:v:0', 'a', 'c', 'strip:v:1'], ['strip:v:1', 'd', 'b', 'strip:v:0'],
    ['strip:v:1', 'c', 'e', 'strip:v:2'], ['strip:v:2', 'f', 'd', 'strip:v:1'],
  ]);
  expect(result.vertices.slice(-3).map(vertex => vertex.position)).toEqual([[0, 0.25, 0], [1, 0.75, 0], [2, 0.25, 0]]);
  const cornerUvs = result.faces.filter(face => face.id === 'p0' || face.id === 'p1')
    .map(face => face.corners.find(corner => corner.vertex === 'strip:v:1')!.uv);
  expect(cornerUvs).toEqual([[1.75, 0], [2.25, 1]]);
});

test('moves and welds without dropping authored corner channels, and mirrors directions and face material', () => {
  const face: Face = {
    ...front,
    material: 'materials/red.material.json',
    corners: front.corners.map(({ vertex, uv }) => ({ vertex, uv, uv2: [uv[0] + 2, uv[1] - 3], normal: [2, 0, 1] })),
  };
  const original = patch([face]);
  const moved = applyMeshOp(original, { op: 'mesh.move', vertices: ['b'], delta: [1, 0, 0] });
  expect(moved.faces[0]).toEqual(face);
  const mirrored = applyMeshOp(moved, { op: 'mesh.mirror', faces: ['front'], axis: 'x', at: 0, prefix: 'left' });
  expect(mirrored.faces[1]).toEqual({
    ...face, id: 'left:front', corners: [...face.corners].reverse().map(corner => ({ ...corner, vertex: `left:${corner.vertex}`, normal: [-2, 0, 1] })),
  });
  const edited = mirrored.faces[1].corners.at(-1)!;
  edited.uv2 = [9, 8];
  const joined = applyMeshOp(mirrored, { op: 'mesh.weld', pairs: [{ keep: 'a', remove: 'left:a' }, { keep: 'c', remove: 'left:c' }] });
  expect(joined.faces[0]).toEqual(face);
  expect(joined.faces[1].corners.at(-1)).toEqual({ ...edited, vertex: 'a' });
});

test('edits normalized weights and named morphs atomically by stable vertex ID', () => {
  const source = patch();
  const before = structuredClone(source);
  const weighted = applyMeshOp(source, { op: 'mesh.set_weights', rows: [
    { vertex: 'b', weights: { ['__proto__']: 2 * Number.MIN_VALUE, tip: Number.MIN_VALUE, zero: 0 } },
    { vertex: 'a', weights: null },
  ] });
  expect(weighted.vertices[1].weights).toEqual({ ['__proto__']: 2 / 3, tip: 1 / 3, zero: 0 });
  expect(Object.hasOwn(weighted.vertices[0], 'weights')).toBe(false);
  expect(weighted.vertices[1].morphs).toEqual({ shift: [1, 2, 3] });
  const morphed = applyMeshOp(weighted, { op: 'mesh.set_morphs', rows: [
    { vertex: 'b', morphs: { ['constructor']: [0, 0, 0], curl: [-1, 0, 3] } },
    { vertex: 'a', morphs: { shift: null } },
    { vertex: 'c', morphs: { shift: [4, 5, 6] } },
  ] });
  expect(morphed.vertices[1].morphs).toEqual({ shift: [1, 2, 3], ['constructor']: [0, 0, 0] satisfies Vec3, curl: [-1, 0, 3] });
  expect(Object.hasOwn(morphed.vertices[0], 'morphs')).toBe(false);
  expect(morphed.vertices[2].morphs).toEqual({ shift: [4, 5, 6] });
  expect(morphed.vertices[1].weights).toEqual(weighted.vertices[1].weights!);
  expect(morphed.faces).toEqual(before.faces);
  expect(source).toEqual(before);
});

test('rejects the entire batch for invalid IDs, zero skin totals or invalid morph edits', () => {
  const mesh = patch();
  const before = structuredClone(mesh);
  for (const [bad, message] of [
    [{ vertex: 'a', weights: { root: 1 } }, /duplicate vertex ID/],
    [{ vertex: 'missing', weights: { root: 1 } }, /unknown vertex ID/],
    [{ weights: { root: 1 } }, /vertex.*ID/],
    [{ vertex: 'b', weights: { tip: 0 } }, /positive weight total/],
    [{ vertex: 'b', weights: {} }, /positive weight total/],
    [{ vertex: 'b', weights: { tip: -1 } }, /nonnegative weight/],
    [{ vertex: 'b', weights: { tip: Infinity } }, /safe numeric range/],
  ] as const) {
    expect(() => applyMeshOp(mesh, { op: 'mesh.set_weights', rows: [{ vertex: 'a', weights: null }, bad] })).toThrow(message);
  }
  for (const [bad, message] of [
    [{ vertex: 'a', morphs: { shift: [0, 0, 0] } }, /duplicate vertex ID/],
    [{ vertex: 'missing', morphs: { shift: [0, 0, 0] } }, /unknown vertex ID/],
    [{ vertex: 'b', morphs: { missing: null } }, /unknown morph/],
    [{ vertex: 'b', morphs: { shift: [1, 2] } }, /expected 3 numbers/],
    [{ vertex: 'b', morphs: { shift: [1, NaN, 3] } }, /safe numeric range/],
  ] as const) {
    expect(() => applyMeshOp(mesh, { op: 'mesh.set_morphs', rows: [{ vertex: 'a', morphs: { shift: null } }, bad] })).toThrow(message);
  }
  expect(mesh).toEqual(before);
});

function smoothingPatch(): Mesh {
  const source = patch();
  const weights: Record<string, number>[] = [{ root: 2 }, { tip: 3 }, { mid: 4 }, { root: 6, mid: 2 }];
  return { ...source, vertices: source.vertices.map((vertex, i) => ({ ...vertex, weights: weights[i] })) };
}

test('smooths adjacent selected source vertices in one pass without double-counting their seam edge', () => {
  const mesh = smoothingPatch();
  const before = structuredClone(mesh);
  const op = { op: 'mesh.smooth_weights', vertices: ['b', 'c'], strength: 0.5 };
  const next = applyMeshOp(mesh, op);
  expect(applyMeshOp(mesh, { ...op, vertices: ['c', 'b'] })).toEqual(next);
  expect(applyMeshOp({ ...mesh, faces: [...mesh.faces].reverse() }, op).vertices).toEqual(next.vertices);
  for (const [i, expected] of [[1, { mid: 5 / 24, root: 7 / 24, tip: 0.5 }], [2, { mid: 13 / 24, root: 7 / 24, tip: 1 / 6 }]] as const) {
    const actual = next.vertices[i].weights!;
    expect(Object.keys(actual)).toEqual(['mid', 'root', 'tip']);
    for (const [bone, weight] of Object.entries(expected)) expect(actual[bone]).toBeCloseTo(weight, 14);
  }
  expect(next.vertices.filter(vertex => vertex.id !== 'b' && vertex.id !== 'c')).toEqual([before.vertices[0], before.vertices[3]]);
  expect(next.vertices.map(({ weights: _, ...other }) => other)).toEqual(before.vertices.map(({ weights: _, ...other }) => other));
  expect(next.faces).toEqual(before.faces);
  expect(mesh).toEqual(before);
});

test('full smoothing uses only author polygon edges and ignores explicitly unbound neighbors', () => {
  const quad: Face = { id: 'quad', corners: [front.corners[0], front.corners[1], back.corners[2], front.corners[2]] };
  const mesh = patch([quad]);
  const next = applyMeshOp(mesh, { op: 'mesh.smooth_weights', vertices: ['a'], strength: 1 });
  expect(next.vertices[0].weights).toEqual({ root: 0.4, tip: 0.6 });
  // On the quad, c is an unbound edge neighbor; d is bound but diagonally opposite a.
  const oppositeWeighted = applyMeshOp(smoothingPatch(), { op: 'mesh.set_weights', rows: [{ vertex: 'c', weights: null }] });
  const source = { ...oppositeWeighted, faces: [quad] };
  const smoothed = applyMeshOp(source, { op: 'mesh.smooth_weights', vertices: ['a'], strength: 1 });
  expect(smoothed.vertices[0].weights).toEqual({ tip: 1 });
  expect(smoothed.vertices[3].weights).toEqual({ root: 6, mid: 2 });
});

test('rejects a mixed invalid smoothing batch and leaves all vertices unchanged', () => {
  const mesh = smoothingPatch();
  const before = structuredClone(mesh);
  const op = { op: 'mesh.smooth_weights', vertices: ['b'], strength: 0.5 };
  expect(applyMeshOp(mesh, { ...op, strength: 0 })).toEqual(before);
  for (const strength of [-0.01, 1.01, Infinity, NaN, '0.5']) {
    expect(() => applyMeshOp(mesh, { ...op, strength })).toThrow(/op.strength/);
  }
  for (const [vertices, message] of [[[], /nonempty/], [['b', 'missing'], /unknown ID/], [['b', 'b'], /duplicate selection/]] as const) {
    expect(() => applyMeshOp(mesh, { ...op, vertices })).toThrow(message);
  }
  const unbound = applyMeshOp(mesh, { op: 'mesh.set_weights', rows: [{ vertex: 'c', weights: null }] });
  expect(() => applyMeshOp(unbound, { ...op, vertices: ['b', 'c'] })).toThrow(/"c".*unbound/);
  const zero = { ...mesh, vertices: mesh.vertices.map(vertex => vertex.id === 'd' ? { ...vertex, weights: { root: 0 } } : vertex) };
  expect(() => applyMeshOp(zero, op)).toThrow(/"d".*positive weight total/);
  expect(() => applyMeshOp(zero, { ...op, vertices: ['d'] })).toThrow(/"d".*positive weight total/);
  const isolated = { ...mesh, vertices: [...mesh.vertices, { id: 'solo', position: [9, 9, 9], weights: { root: 1 } }] };
  expect(() => applyMeshOp(isolated, { ...op, vertices: ['b', 'solo'] })).toThrow(/"solo".*no bound edge neighbors/);
  expect(() => applyMeshOp(patch(), { ...op, vertices: ['c'] })).toThrow(/unbound/);
  expect(mesh).toEqual(before);
});

const poseBinary = process.env.DOMIRO_POSE_TEST_BIN ?? join(import.meta.dir, '..', 'dist',
  process.platform === 'win32' ? 'domiro-pose.exe' : 'domiro-pose');

test.if(Boolean(process.env.DOMIRO_POSE_TEST_BIN) || existsSync(poseBinary))('exports identical native seam positions after authored assignment and CLI smoothing', () => {
  const dir = mkdtempSync(join(tmpdir(), 'domiro-edit-pose-'));
  try {
    const { projectRoot } = initProject(join(dir, 'desk'));
    const scene = inspectScene(projectRoot);
    const [{ path: meshPath }] = scene.meshes;
    const rig = { format: 'domiro.rig/1', id: 'tail', joints: [
      { id: 'root', parent: null }, { id: 'tip', parent: 'root' }, { id: 'mid', parent: 'root' },
    ] };
    const identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1];
    const skin = { format: 'domiro.skin/1', rig: rig.id, mesh: meshPath, modelFromRig: identity, inverseBind: { root: identity, tip: identity, mid: identity } };
    const clip = { format: 'domiro.clip/1', rig: rig.id, duration: 1,
      tracks: [
        { joint: 'tip', translation: [{ time: 0, value: [0, 0, 0] }, { time: 1, value: [4, 0, 0] }] },
        { joint: 'mid', translation: [{ time: 0, value: [0, 0, 0] }, { time: 1, value: [0, 6, 0] }] },
      ],
      morphWeights: { shift: [{ time: 0, value: 0 }, { time: 1, value: 1 }] },
    };
    for (const [file, doc] of [['tail.rig.json', rig], ['tail.skin.json', skin], ['reach.clip.json', clip]] as const) {
      writeFileSync(join(projectRoot, file), JSON.stringify(doc));
    }
    const bindings = [{ instance: scene.instances[0].id, rig: 'tail.rig.json',
      skins: [{ mesh: meshPath, skin: 'tail.skin.json' }], clips: { reach: 'reach.clip.json' } }];
    function compile(mesh: Mesh): string {
      writeFileSync(join(projectRoot, meshPath), encodeMesh(mesh));
      const { resources: [asset] } = compilePoseAssets(projectRoot, inspectScene(projectRoot), bindings);
      const file = join(dir, asset.path);
      writeFileSync(file, asset.content, { flag: 'wx' });
      return file;
    }
    function sample(asset: string, time: number) {
      const run = Bun.spawnSync([poseBinary, '--asset', asset, '--clip', 'reach', '--time', String(time)]);
      if (run.exitCode !== 0) throw Error(run.stderr.toString() || String('error' in run ? run.error : undefined));
      return JSON.parse(run.stdout.toString()) as { sourceVertexIds: string[]; positions: number[][] };
    }
    const source = patch();
    const originalAsset = compile(source);
    const originalFrame = sample(originalAsset, 1);
    const weighted = applyMeshOp(source, { op: 'mesh.set_weights', rows: [{ vertex: 'b', weights: { root: 3, tip: 1 } }] });
    const edited = applyMeshOp(weighted, { op: 'mesh.set_morphs', rows: [{ vertex: 'b', morphs: { shift: [0, 0, 2] } }] });
    const editedAsset = compile(edited);
    const frame = sample(editedAsset, 1);
    const compiled = inspectScene(projectRoot).meshes[0];
    expect(compiled.vertices.filter(vertex => vertex.sourceVertexId === 'b').map(vertex => vertex.uv)).toEqual([[1, 0], [3, 0]]);
    const atSeam = (pose: typeof frame) => pose.positions.filter((_, i) => pose.sourceVertexIds[i] === 'b');
    expect(atSeam(originalFrame)).toEqual([[5.4, 2, 3], [5.4, 2, 3]]);
    expect(atSeam(frame)).toEqual([[3, 0, 2], [3, 0, 2]]);
    expect(sample(editedAsset, 0)).toEqual(sample(originalAsset, 0));
    expect(sample(originalAsset, 1)).toEqual(originalFrame);

    const smoothingSource = smoothingPatch();
    const oldAsset = compile(smoothingSource);
    const oldFrame = sample(oldAsset, 1);
    const file = join(projectRoot, meshPath);
    const saved = readFileSync(file);
    const op = { op: 'mesh.smooth_weights', vertices: ['b', 'c'], strength: 0.5 };
    function cook(operation: unknown, name: string, input = file) {
      const output = join(dir, name);
      const run = Bun.spawnSync([process.execPath, join(import.meta.dir, 'domiro.ts'), 'mesh', 'edit', input,
        '--op', JSON.stringify(operation), '--output', output]);
      return { output, run };
    }
    const first = cook(op, 'smoothed.mesh');
    const reverse = cook({ ...op, vertices: ['c', 'b'] }, 'reverse.mesh');
    for (const { run } of [first, reverse]) {
      if (run.exitCode !== 0) throw Error(run.stderr.toString() || String('error' in run ? run.error : undefined));
    }
    expect(readFileSync(reverse.output)).toEqual(readFileSync(first.output));
    const invalid = cook({ ...op, vertices: ['b', 'missing'] }, 'rejected.mesh');
    expect(invalid.run.exitCode).toBe(1);
    expect(existsSync(invalid.output)).toBe(false);
    expect(readFileSync(file)).toEqual(saved);
    const smoothedAsset = compile(decodeMesh(readFileSync(first.output)) as Mesh);
    const smoothedFrame = sample(smoothedAsset, 1);
    const variants = inspectScene(projectRoot).meshes[0].vertices.filter(vertex => vertex.sourceVertexId === 'b');
    expect(variants.map(vertex => vertex.uv)).toEqual([[1, 0], [3, 0]]);
    expect(variants[0].weights).toEqual(variants[1].weights!);
    const seam = atSeam(smoothedFrame);
    expect(seam[0]).toEqual(seam[1]);
    for (const [i, expected] of [5, 3.25, 3].entries()) expect(seam[0][i]).toBeCloseTo(expected, 12);

    const cut = cook({ op: 'mesh.split_edge', edge: ['b', 'c'], at: 0.5, newVertex: 'middle' }, 'cut.mesh', first.output);
    if (cut.run.exitCode !== 0) throw Error(cut.run.stderr.toString() || String('error' in cut.run ? cut.run.error : undefined));
    const cutAsset = compile(decodeMesh(readFileSync(cut.output)) as Mesh);
    const cutRows = inspectScene(projectRoot).meshes[0].vertices.filter(vertex => vertex.sourceVertexId === 'middle');
    expect(cutRows.map(vertex => vertex.uv)).toEqual([[0.5, 0.5], [2.5, 0.5]]);
    expect(cutRows[0].weights).toEqual(cutRows[1].weights!);
    const cutFrame = sample(cutAsset, 1);
    const posedCut = cutFrame.positions.filter((_, i) => cutFrame.sourceVertexIds[i] === 'middle');
    expect(posedCut[0]).toEqual(posedCut[1]);
    for (const [i, expected] of [17 / 6, 5.25, 1.5].entries()) expect(posedCut[0][i]).toBeCloseTo(expected, 12);
    expect(atSeam(oldFrame)).toEqual([[7, 2, 3], [7, 2, 3]]);
    expect(sample(oldAsset, 1)).toEqual(oldFrame);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
