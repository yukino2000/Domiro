import { expect, test } from 'bun:test';
import { splitEdge, type Mesh } from './mesh-edit';

function tail(): Mesh {
  return {
    format: 'domiro.mesh/1',
    metadata: { label: 'tail' },
    vertices: [
      { id: 'a', position: [0, 0, 0], weights: { base: 1, mid: 0 }, morphs: { curl: [0, 2, 0], lift: [0, 0, 2] }, label: 'base' },
      { id: 'b', position: [4, 0, 0], weights: { base: 0.4, mid: 0.6 }, morphs: { curl: [2, 4, 0], bend: [0, -2, 0] } },
      { id: 'c', position: [0, 4, 0] },
      { id: 'd', position: [0, -4, 0] },
      { id: 'e', position: [4, -4, 0] },
    ],
    faces: [
      { id: 'top', material: 'fur', corners: [{ vertex: 'a', uv: [0, 0], label: 'seam' }, { vertex: 'b', uv: [1, 0] }, { vertex: 'c', uv: [0, 1] }] },
      { id: 'bottom', corners: [{ vertex: 'a', uv: [2, 1] }, { vertex: 'd', uv: [2, 0] }, { vertex: 'b', uv: [4, 1] }] },
      { id: 'end', corners: [{ vertex: 'b', uv: [4, 1] }, { vertex: 'd', uv: [2, 0] }, { vertex: 'e', uv: [4, 0] }] },
    ],
  };
}

test('splits both sides of a UV seam and migrates the blueprint’s exact 0.7/0.3 weights', () => {
  const mesh = tail();
  const before = structuredClone(mesh);
  const output = splitEdge(mesh, 'a', 'b', 0.5, 'middle');

  expect(output).toEqual({
    ...before,
    vertices: [...before.vertices, {
      id: 'middle', position: [2, 0, 0], weights: { base: 0.7, mid: 0.3 },
      morphs: { curl: [1, 3, 0], lift: [0, 0, 1], bend: [0, -1, 0] },
    }],
    faces: [
      { ...before.faces[0], corners: [before.faces[0].corners[0], { vertex: 'middle', uv: [0.5, 0] }, ...before.faces[0].corners.slice(1)] },
      { ...before.faces[1], corners: [...before.faces[1].corners, { vertex: 'middle', uv: [3, 1] }] },
      before.faces[2],
    ],
  });
  expect(mesh).toEqual(before);
});

test('the fraction follows argument order, not face traversal, including the closing edge', () => {
  const output = splitEdge(tail(), 'b', 'a', 0.25, 'cut');
  expect(output.vertices.at(-1)?.position).toEqual([3, 0, 0]);
  expect(output.faces[0].corners[1]).toEqual({ vertex: 'cut', uv: [0.75, 0] });
  expect(output.faces[1].corners.at(-1)).toEqual({ vertex: 'cut', uv: [3.5, 1] });
  const again = splitEdge(output, 'a', 'cut', 0.5, 'another');
  expect(again.vertices.at(-1)?.position).toEqual([1.5, 0, 0]);
  expect(again.faces[1].corners.map(corner => corner.vertex)).toEqual(['a', 'd', 'b', 'cut', 'another']);
});

test('splits a boundary edge and normalizes sparse positive weights without special-casing ID keys', () => {
  const mesh = tail();
  mesh.vertices[0].weights = { ['__proto__']: 2, keep: 6, zero: 0 };
  const output = splitEdge(mesh, 'a', 'c', 0.25, '__proto__');
  expect(output.vertices.at(-1)).toEqual({
    id: '__proto__', position: [0, 1, 0], weights: { ['__proto__']: 0.25, keep: 0.75 },
    morphs: { curl: [0, 1.5, 0], lift: [0, 0, 1.5] },
  });
  expect(output.faces[0].corners.at(-1)).toEqual({ vertex: '__proto__', uv: [0, 0.25] });
  expect(output.faces.slice(1)).toEqual(mesh.faces.slice(1));
});

test('does not edit the source when a third incident face makes the edge ambiguous', () => {
  const mesh = tail();
  mesh.faces.push({ id: 'third', corners: [{ vertex: 'a', uv: [0, 0] }, { vertex: 'b', uv: [1, 0] }, { vertex: 'e', uv: [1, 1] }] });
  const before = structuredClone(mesh);
  expect(() => splitEdge(mesh, 'a', 'b', 0.5, 'new')).toThrow(/ambiguous non-manifold edge/);
  expect(mesh).toEqual(before);
});

test('rejects nonexistent edges, conflicting IDs and invalid fractions', () => {
  const mesh = tail();
  expect(() => splitEdge(mesh, 'c', 'd', 0.5, 'new')).toThrow(/adjacent endpoints/);
  expect(() => splitEdge(mesh, 'a', 'ghost', 0.5, 'new')).toThrow(/unknown endpoint/);
  expect(() => splitEdge(mesh, 'a', 'a', 0.5, 'new')).toThrow(/distinct/);
  expect(() => splitEdge(mesh, 'a', 'b', 0.5, 'c')).toThrow(/duplicate vertex ID/);
  expect(() => splitEdge(mesh, 'a', 'b', 0.5, ' ')).toThrow(/non-empty ID/);
  for (const t of [0, 1, -0.5, 1.5, NaN, Infinity]) {
    expect(() => splitEdge(mesh, 'a', 'b', t, 'new')).toThrow(/split fraction/);
  }
});

test('rejects broken topology, degenerate geometry and unsupported precomputed edges', () => {
  const cases: [mutate: (mesh: Mesh) => void, reason: RegExp][] = [
    [mesh => { mesh.vertices[4].id = 'a'; }, /duplicate vertex ID/],
    [mesh => { mesh.faces[2].id = 'top'; }, /duplicate face ID/],
    [mesh => { mesh.faces[2].corners[1].vertex = 'ghost'; }, /unknown vertex/],
    [mesh => { mesh.faces[2].corners[1].vertex = 'b'; }, /repeated vertex/],
    [mesh => { mesh.vertices[1].position = [0, 0, 0]; }, /mesh\.faces\[0\]/],
    [mesh => { mesh.vertices[2].position = [2, 0, 0]; }, /mesh\.faces\[0\]/],
    [mesh => { mesh.edges = [{ vertices: ['a', 'b'] }]; }, /explicit edges are not supported/],
  ];
  for (const [mutate, reason] of cases) {
    const mesh = tail();
    mutate(mesh);
    expect(() => splitEdge(mesh, 'a', 'b', 0.5, 'new')).toThrow(reason);
  }
});

test('rejects nonfinite or unsafe numeric input and unsupported metadata without invoking it', () => {
  const cases: [mutate: (mesh: Mesh) => void, reason: RegExp][] = [
    [mesh => { mesh.vertices[0].position[0] = Number.MAX_SAFE_INTEGER + 1; }, /position.*safe numeric/],
    [mesh => { mesh.faces[0].corners[0].uv[0] = NaN; }, /uv.*safe numeric/],
    [mesh => { mesh.vertices[0].weights!.base = -1; }, /nonnegative weight/],
    [mesh => { mesh.vertices[0].morphs!.curl[2] = Infinity; }, /morphs.*safe numeric/],
    [mesh => { mesh.metadata = { get label() { throw new Error('getter was executed'); } }; }, /enumerable data property/],
  ];
  for (const [mutate, reason] of cases) {
    const mesh = tail();
    mutate(mesh);
    expect(() => splitEdge(mesh, 'a', 'b', 0.5, 'new')).toThrow(reason);
  }
});

test('rejects a positive fraction that rounds to an endpoint of an otherwise valid edge', () => {
  const mesh = tail();
  mesh.vertices[0].position = [1, 0, 0];
  expect(() => splitEdge(mesh, 'a', 'b', Number.MIN_VALUE, 'new')).toThrow(/rounds to an endpoint/);
});

test('interpolates UV2 independently and keeps neighboring hard normals and material assignments', () => {
  const mesh = tail();
  mesh.faces[0].corners = mesh.faces[0].corners.map((corner, i) => ({
    ...corner, uv2: [2 + i * 4, 3], normal: i === 0 ? [4, 0, 0] : [0, 2, 0],
  }));
  mesh.faces[1].material = 'materials/back.material.json';
  mesh.faces[1].corners = mesh.faces[1].corners.map((corner, i) => ({
    ...corner, uv2: [0, 4 + i * 4], normal: [0, 0, 5],
  }));
  const output = splitEdge(mesh, 'a', 'b', 0.25, 'cut');
  const [top, bottom] = output.faces;
  expect(top.material).toBe(mesh.faces[0].material!);
  expect(bottom.material).toBe(mesh.faces[1].material!);
  const topCut = top.corners[1];
  expect(topCut.uv).toEqual([0.25, 0]);
  expect(topCut.uv2).toEqual([3, 3]);
  expect(topCut.normal![0]).toBeCloseTo(3 / Math.sqrt(10));
  expect(topCut.normal![1]).toBeCloseTo(1 / Math.sqrt(10));
  expect(bottom.corners.at(-1)).toEqual({ vertex: 'cut', uv: [2.5, 1], uv2: [0, 6], normal: [0, 0, 1] });
});

test('rejects malformed corner channels and an antipodal normal blend atomically', () => {
  const mesh = tail();
  const face = mesh.faces[0];
  face.corners[0].uv2 = [1, 2];
  expect(() => splitEdge(mesh, 'a', 'b', 0.5, 'cut')).toThrow(/uv2/);
  delete face.corners[0].uv2;
  face.corners[0].normal = [0, 0, 0];
  expect(() => splitEdge(mesh, 'a', 'b', 0.5, 'cut')).toThrow(/normal/);
  face.corners[0].normal = [1, 0, 0];
  expect(() => splitEdge(mesh, 'a', 'b', 0.5, 'cut')).toThrow(/normal/);
  face.corners[1].normal = [-1, 0, 0];
  face.corners[2].normal = [0, 1, 0];
  const before = structuredClone(mesh);
  expect(() => splitEdge(mesh, 'a', 'b', 0.5, 'cut')).toThrow(/split corner.normal/);
  expect(mesh).toEqual(before);
});
