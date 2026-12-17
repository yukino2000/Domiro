// SPDX-License-Identifier: MIT
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { constants, zstdCompressSync, zstdDecompressSync } from 'node:zlib';
import { encodeMesh, decodeMesh } from './mesh-codec.ts';

const channels = {
  color: [0.1, 1, 0.25, 1], custom0: [0, 1, 2, 3], custom1: [-4, 5, 6, 7],
  custom2: [8, 9, -10, 11], custom3: [12, 13, 14, 1 + Number.EPSILON],
};
const vertices = [
  { id: '左:手', position: [0, -0, Number.MIN_VALUE], ...channels,
    weights: { ['__proto__']: 2, constructor: 0, 'a:b': 1/3 } as Record<string, number>,
    morphs: { ['__proto__']: [0, 0, 0], 'a:b': [1/7, -0, 2] }, morphNormals: { 'a:b': [-1, 2, 0] } },
  { id: '__proto__', position: [1, 0, 0], morphNormals: {}, morphs: {}, weights: {} },
  { id: '2', position: [1, 1, 0] }, { id: 'end\ud800', position: [0, 1, 0] },
];
const corners = vertices.map(({id}, i) => ({ vertex: id, uv: [i, 0], uv2: [i / 3, 1], normal: [0, 0, 2], ...channels }));
const mesh = { format: 'domiro.mesh/1', primitive: 'triangles', vertices, faces: [
  { id: 'quad', material: '材质/test.material.json', corners },
  { id: 'seam', corners: [corners[0], { ...corners[1], uv: [1, -0] }, { ...corners[2], custom3: [0, 1, 2, 3] }] },
] };

test('indexed author rows retain IDs, polygons, optional channels, exact numbers and seams', () => {
  const before = structuredClone(mesh);
  const packed = encodeMesh(mesh);
  const raw = zstdDecompressSync(packed);
  const start = 16 + raw.readUInt32LE(8);
  assert.equal(raw.readUInt32LE(start + 16), 6); // 7 corners, one shared, two seams
  const result = decodeMesh(packed) as typeof mesh;
  assert.deepStrictEqual(result, before);
  assert.deepStrictEqual(encodeMesh(result), packed);
  result.faces[1].corners[0].uv[0] = 42;
  assert.equal(result.faces[0].corners[0].uv[0], 0);
  assert.deepStrictEqual(mesh, before);
});

test('implicit triangles, empty editable meshes and point meshes with absent vs retained faces', () => {
  const points = { format: mesh.format, primitive: 'points', vertices: vertices.slice(1), material: 'points.material.json' };
  for (const source of [{ format: mesh.format, vertices: [], faces: [] }, points, { ...points, faces: [] },
    { ...points, faces: [{ id: 'saved', corners: corners.slice(1) }] }]) {
    assert.deepStrictEqual(decodeMesh(encodeMesh(source)), source);
  }
});

test('rejects unsupported inputs, ambiguous identities, unknown references and non-finite values', () => {
  assert.throws(() => encodeMesh({ ...mesh, extra: true }), /unsupported field/);
  assert.throws(() => encodeMesh({ ...mesh, vertices: [...vertices, vertices[0]] }), /duplicate ID/);
  assert.throws(() => encodeMesh({ ...mesh, vertices: vertices.slice(0, 3) }), /unknown vertex ID/);
  assert.throws(() => encodeMesh({ ...mesh, vertices: [{ id: 'x', position: [0, NaN, 0] }] }), /finite/);
});

test('rejects JSON, checksum damage, truncated or concatenated frames and excessive output declarations', () => {
  const b = encodeMesh(mesh);
  assert.throws(() => decodeMesh(Buffer.from(JSON.stringify(mesh))), /Zstd/);
  assert.throws(() => decodeMesh(b.subarray(0, -1)), /truncated/);
  assert.throws(() => decodeMesh(Buffer.concat([b, b])), /trailing/);
  const damaged = Buffer.from(b);
  damaged[damaged.length - 1] ^= 1;
  assert.throws(() => decodeMesh(damaged), /Zstd/);
  const huge = Buffer.from(b);
  huge[4] = 0xa4; // single segment with checksum and uint32 content size
  huge.writeUInt32LE(0xffffffff, 5);
  assert.throws(() => decodeMesh(huge), /size limit/);
});

test('rejects invalid mesh arrays even inside a valid checksummed frame', () => {
  const raw = zstdDecompressSync(encodeMesh(mesh));
  const start = 16 + raw.readUInt32LE(8), values = start + raw.readUInt32LE(12);
  function corrupt(offset: number, reason: RegExp) {
    const modified = Buffer.from(raw);
    modified.writeUInt32LE(0xfffffffe, offset);
    const frame = zstdCompressSync(modified, { params: { [constants.ZSTD_c_checksumFlag]: 1 } });
    assert.throws(() => decodeMesh(frame), reason);
  }
  corrupt(0, /header/);
  corrupt(12, /array lengths/);
  corrupt(start + 8, /limit/);
  corrupt(start + 20, /string index/);
  // 5 mesh words + 5 per vertex + 6 sparse keys, then unique corner rows.
  corrupt(start + 31 * 4, /vertex index/);
  corrupt(values - 4, /corner index/);
});
