import { crc32, deflateSync } from 'node:zlib';

type Fixture = { doc: FixtureDocument; binary: Buffer };
type FixtureDocument = {
  asset: { version: string };
  buffers: { byteLength: number; uri?: string }[];
  bufferViews: { buffer: number; byteOffset: number; byteLength: number; byteStride?: number; target: number }[];
  accessors: { bufferView: number; byteOffset: number; componentType: number; count: number; type: string; min?: number[]; max?: number[] }[];
  meshes: { primitives: { attributes: { POSITION: number; TEXCOORD_0: number }; indices: number }[] }[];
  nodes: { mesh: number }[];
  scenes: { nodes: number[] }[];
  scene: number;
};

function fixture(): Fixture {
  const rows = [[0, 0, 0, 0.25, 0.75], [1, 0, 0, 1, 0], [1, 1, 0, 1, 1], [0, 1, 0, 0, 1]];
  const binary = Buffer.alloc(92);
  rows.flat().forEach((value, i) => binary.writeFloatLE(value, i * 4));
  [0, 1, 2, 0, 2, 3].forEach((value, i) => binary.writeUInt16LE(value, 80 + i * 2));
  const doc: FixtureDocument = {
    asset: { version: '2.0' },
    buffers: [{ byteLength: binary.length }],
    bufferViews: [
      { buffer: 0, byteOffset: 0, byteLength: 80, byteStride: 20, target: 34962 },
      { buffer: 0, byteOffset: 80, byteLength: 12, target: 34963 },
    ],
    accessors: [
      { bufferView: 0, byteOffset: 0, componentType: 5126, count: 4, type: 'VEC3', min: [0, 0, 0], max: [1, 1, 0] },
      { bufferView: 0, byteOffset: 12, componentType: 5126, count: 4, type: 'VEC2' },
      { bufferView: 1, byteOffset: 0, componentType: 5123, count: 6, type: 'SCALAR' },
    ],
    meshes: [{ primitives: [{ attributes: { POSITION: 0, TEXCOORD_0: 1 }, indices: 2 }] }],
    nodes: [{ mesh: 0 }],
    scenes: [{ nodes: [0] }],
    scene: 0,
  };
  return { doc, binary };
}

function asGlb(doc: object, binary: Buffer) {
  const json = Buffer.from(JSON.stringify(doc), 'utf8');
  const jsonLength = Math.ceil(json.length / 4) * 4;
  const binLength = Math.ceil(binary.length / 4) * 4;
  const out = Buffer.alloc(28 + jsonLength + binLength);
  out.writeUInt32LE(0x46546c67, 0);
  out.writeUInt32LE(2, 4);
  out.writeUInt32LE(out.length, 8);
  out.writeUInt32LE(jsonLength, 12);
  out.writeUInt32LE(0x4e4f534a, 16);
  out.fill(0x20, 20, 20 + jsonLength);
  json.copy(out, 20);
  out.writeUInt32LE(binLength, 20 + jsonLength);
  out.writeUInt32LE(0x004e4942, 24 + jsonLength);
  binary.copy(out, 28 + jsonLength);
  return out;
}

function deformationFixture() {
  const { doc: base, binary: mesh } = fixture();
  const binary = Buffer.alloc(316);
  mesh.copy(binary);
  // glTF slot 0 is the child and slot 1 the root; this is not node/rig order.
  for (let i = 0; i < 4; ++i) {
    binary.set([0, 1, 0, 0], 92 + i * 4);
    binary.set(i === 0 ? [128, 127, 0, 0] : [0, 255, 0, 0], 108 + i * 4);
  }
  const float = (start: number, values: number[]) => values.forEach((n, i) => binary.writeFloatLE(n, start + 4*i));
  const translation = (x: number, y: number) => [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, 0, 1];
  float(124, [...translation(-10, -5), ...translation(-10, 0)]);
  float(252, [0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
  float(300, [0, 1, .25, .75]);
  const extended = Buffer.concat([binary, Buffer.alloc(24)]);
  [0, 3, 0, 0, 7, 0].forEach((n, i) => extended.writeFloatLE(n, 316 + 4*i));
  const view = (byteOffset: number, byteLength: number, target?: number) => ({ buffer: 0, byteOffset, byteLength, target });
  const attr = (bufferView: number, type: string, componentType: number, count: number) =>
    ({ bufferView, byteOffset: 0, type, componentType, count });
  const primitive = { attributes: { POSITION: 0, TEXCOORD_0: 1, JOINTS_0: 4, WEIGHTS_0: 5 }, indices: 2, targets: [{ POSITION: 7 }] };
  const doc = {
    ...base,
    buffers: [{ byteLength: extended.length }],
    bufferViews: [...base.bufferViews.slice(0, 1), view(80, 6, 34963), view(86, 6, 34963),
      view(92, 16, 34962), view(108, 16, 34962), view(124, 128), view(252, 48, 34962), view(300, 8), view(308, 8), view(316, 24)],
    accessors: [...base.accessors.slice(0, 2), attr(1, 'SCALAR', 5123, 3), attr(2, 'SCALAR', 5123, 3),
      attr(3, 'VEC4', 5121, 4), { ...attr(4, 'VEC4', 5121, 4), normalized: true },
      attr(5, 'MAT4', 5126, 2), { ...attr(6, 'VEC3', 5126, 4), min: [0, 0, 0], max: [0, 0, 2] },
      { ...attr(7, 'SCALAR', 5126, 2), min: [0], max: [1] }, attr(8, 'SCALAR', 5126, 2), attr(9, 'VEC3', 5126, 2)],
    nodes: [
      { mesh: 0, skin: 0, translation: [99, 100, 101], weights: [.25] },
      { children: [2], matrix: translation(10, 0) },
      { children: [3], translation: [0, 2, 0] },
      { translation: [0, 3, 0] },
    ],
    scenes: [{ nodes: [0, 1] }],
    meshes: [{ primitives: [primitive, { ...primitive, indices: 3 }], weights: [.5] }],
    skins: [{ joints: [3, 1], skeleton: 1, inverseBindMatrices: 6 }],
    animations: [{
      name: 'rest', // Source names do not collide with the generated rest clip.
      samplers: [{ input: 8, output: 10, interpolation: 'LINEAR' }, { input: 8, output: 9, interpolation: 'LINEAR' }],
      channels: [{ sampler: 0, target: { node: 3, path: 'translation' } }, { sampler: 1, target: { node: 0, path: 'weights' } }],
    }],
  };
  return { doc, binary: extended };
}

function testPng(scanlines: Buffer, width = 2, height = 2) {
  const chunk = (tag: string, body: Buffer) => {
    const out = Buffer.alloc(body.length + 12);
    out.writeUInt32BE(body.length);
    out.write(tag, 4);
    body.copy(out, 8);
    out.writeUInt32BE(crc32(out.subarray(4, 8 + body.length)), 8 + body.length);
    return out;
  };
  const header = Buffer.alloc(13);
  header.writeUInt32BE(width, 0);
  header.writeUInt32BE(height, 4);
  header[8] = 8;
  header[9] = 6;
  return Buffer.concat([
    Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', header),
    chunk('IDAT', deflateSync(scanlines)), chunk('IEND', Buffer.alloc(0)),
  ]);
}

function materialFixture() {
  const { doc: base, binary: geometry } = fixture();
  const pixels = Buffer.from([
    1, 255, 0, 0, 255, 1, 255, 0, 0, // Sub: red and green
    2, 1, 0, 255, 0, 255, 0, 0, 0,   // Up: blue and yellow
  ]);
  const png = testPng(pixels);
  const geometrySize = geometry.length + 4 * (12 + 8);
  const binary = Buffer.alloc(geometrySize + png.length);
  geometry.copy(binary);
  png.copy(binary, geometrySize);
  const tex0 = [[0, 1], [1, 1], [1, 0], [0, 0]];
  const tex1 = [[.75, .25], [.75, .75], [.25, .75], [.25, .25]];
  for (let i = 0; i < 4; ++i) {
    tex0[i].forEach((value, n) => binary.writeFloatLE(value, i*20 + 12 + n*4));
    [Math.SQRT1_2, 0, Math.SQRT1_2].forEach((value, n) => binary.writeFloatLE(value, 92 + i*12 + n*4));
    tex1[i].forEach((value, n) => binary.writeFloatLE(value, 140 + i*8 + n*4));
  }
  const doc = {
    ...base,
    buffers: [{ byteLength: binary.length }],
    bufferViews: [...base.bufferViews,
      { buffer: 0, byteOffset: 92, byteLength: 48, target: 34962 },
      { buffer: 0, byteOffset: 140, byteLength: 32, target: 34962 },
      { buffer: 0, byteOffset: geometrySize, byteLength: png.length },
    ],
    accessors: [...base.accessors,
      { bufferView: 2, componentType: 5126, count: 4, type: 'VEC3' },
      { bufferView: 3, componentType: 5126, count: 4, type: 'VEC2' },
    ],
    meshes: [{ primitives: [{ attributes: { POSITION: 0, TEXCOORD_0: 1, NORMAL: 3, TEXCOORD_1: 4 }, indices: 2, material: 0 }] }],
    samplers: [{ minFilter: 9728, magFilter: 9728, wrapS: 33071, wrapT: 33071 }],
    textures: [{ sampler: 0, source: 0 }],
    images: [{ bufferView: 4, mimeType: 'image/png' }],
    materials: [{ pbrMetallicRoughness: { baseColorFactor: [.8, 1, 1, 1], baseColorTexture: { index: 0, texCoord: 0 } } }],
  };
  return { doc, binary, png, geometrySize };
}

function texturedSkinFixture() {
  const { doc, binary } = deformationFixture();
  const { png, doc: material } = materialFixture();
  // Two diagonal surfaces use different solid texels from the same PNG.
  const geometry = Buffer.concat([binary, Buffer.alloc(112)]);
  const xyz = [[-.9, -.4, 0], [-.1, -.4, 0], [-.1, .4, 0], [-.9, .4, 0]];
  for (let n = 0; n < 4; ++n) {
    xyz[n].forEach((v, j) => geometry.writeFloatLE(v, n * 20 + j * 4));
    geometry.writeFloatLE(.25, n * 20 + 12);
    geometry.writeFloatLE(.25, n * 20 + 16);
    geometry.set([0, 0, 0, 0], 92 + n * 4);
    geometry.set([255, 0, 0, 0], 108 + n * 4);
    geometry.writeFloatLE(.75, 340 + n * 8);
    geometry.writeFloatLE(.25, 344 + n * 8);
    geometry.writeFloatLE(.25 + .5 * (n % 2), 372 + n * 8);
    geometry.writeFloatLE(.75, 376 + n * 8);
    geometry.writeFloatLE(1, 404 + n * 12);
  }
  geometry.writeFloatLE(.4, 260); // Morph adds z to v-0; joint animation moves all vertices along x.
  geometry.writeFloatLE(1, 328);
  geometry.writeFloatLE(3, 332);
  const data = Buffer.concat([geometry, png]);
  const views = [
    { buffer: 0, byteOffset: 340, byteLength: 32, target: 34962 },
    { buffer: 0, byteOffset: 372, byteLength: 32, target: 34962 },
    { buffer: 0, byteOffset: 404, byteLength: 48, target: 34962 },
    { buffer: 0, byteOffset: 452, byteLength: png.length },
  ];
  const accessor = (bufferView: number, type: string) => ({ bufferView, type, componentType: 5126, count: 4 });
  return {
    binary: data,
    doc: {
      ...doc,
      buffers: [{ byteLength: data.length }],
      bufferViews: [...doc.bufferViews, ...views],
      accessors: [{ ...doc.accessors[0], min: [-.9, -.4, 0], max: [-.1, .4, 0] }, ...doc.accessors.slice(1),
        accessor(10, 'VEC2'), accessor(11, 'VEC2'), accessor(12, 'VEC3')],
      meshes: [
        { ...doc.meshes[0], primitives: doc.meshes[0].primitives.map((p, i) => ({
          ...p, material: i, attributes: { ...p.attributes, TEXCOORD_0: i === 0 ? 1 : 11, TEXCOORD_1: 12, NORMAL: 13 },
        })) },
        { primitives: [{ attributes: { POSITION: 0 }, indices: 2 }] },
      ],
      nodes: [...doc.nodes, { mesh: 1, translation: [.7, .85, 0] }],
      scenes: [{ nodes: [4, ...doc.scenes[0].nodes] }],
      samplers: material.samplers, textures: material.textures,
      images: [{ bufferView: 13, mimeType: 'image/png' }],
      materials: [material.materials[0], { pbrMetallicRoughness: {
        baseColorTexture: { index: 0, texCoord: 0 }, baseColorFactor: [1, .85, 1, 1],
      } }],
    },
  };
}

export { fixture, asGlb, deformationFixture, testPng, materialFixture, texturedSkinFixture, type Fixture };
