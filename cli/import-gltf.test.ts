import { expect, spyOn, test } from 'bun:test';
import fs from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { decodeMesh, encodeMesh } from './mesh-codec';
import { fixture, asGlb, deformationFixture, testPng, materialFixture, texturedSkinFixture, type Fixture } from '../scripts/imported-gltf-fixture';
import { compileScenePackage, validatePlayerCapabilities } from './app-pack';
import { inspectScene } from './assets';
import { importGltf } from './import-gltf';
import { pngToTga } from './import-gltf-image';
import { splitEdge } from './mesh-edit';
import { compileRenderScene } from './render-scene';
import { compilePoseAssets } from './pose-assets';

function withDirectory(run: (root: string) => void): void {
  const root = fs.mkdtempSync(join(tmpdir(), 'domiro-gltf-test-'));
  try {
    run(root);
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
}

const readJson = (root: string, file: string) => file.endsWith('.mesh')
  ? decodeMesh(fs.readFileSync(join(root, file))) : JSON.parse(fs.readFileSync(join(root, file), 'utf8'));

function cartoonFixture() {
  const { doc, binary } = materialFixture();
  // Both surfaces use the same two-channel mesh and PNG; only their sampler
  // differs. Repeat lands on red, mirrored repeat lands on green.
  const uv1Offset = doc.bufferViews[doc.accessors[doc.meshes[0].primitives[0].attributes.TEXCOORD_1].bufferView].byteOffset;
  for (let i = 0; i < 4; ++i) {
    binary.writeFloatLE(1.25, uv1Offset + i*8);
    binary.writeFloatLE(.25, uv1Offset + i*8 + 4);
  }
  const primitive = doc.meshes[0].primitives[0];
  const unlit = 'KHR_materials_unlit';
  return { binary, doc: {
    ...doc, extensionsUsed: [unlit], extensionsRequired: [unlit],
    samplers: [{ magFilter: 9728, minFilter: 9984, wrapS: 33648, wrapT: 33071 }],
    textures: [{ source: 0 }, { source: 0, sampler: 0 }],
    materials: [0, 1].map(index => ({
      extensions: { [unlit]: {} }, doubleSided: true,
      pbrMetallicRoughness: { metallicFactor: 0, roughnessFactor: .5, baseColorTexture: { index, texCoord: 1 } },
    })),
    meshes: [0, 1].map(material => ({ primitives: [{ ...primitive, material }] })),
    nodes: [{ mesh: 0, translation: [-1.125, -.5, 0] }, { mesh: 1, translation: [.125, -.5, 0] }],
    scenes: [{ nodes: [0, 1] }],
  } };
}

test('imports a real multi-surface GLB as deterministic editable geometry with per-corner UVs', () => {
  withDirectory(root => {
    const { doc, binary } = fixture();
    const extraIndices = Buffer.from([0, 0, 1, 0, 3, 0]);
    const data = Buffer.concat([binary, extraIndices]);
    doc.buffers[0].byteLength = data.length;
    doc.bufferViews.push({ buffer: 0, byteOffset: binary.length, byteLength: extraIndices.length, target: 34963 });
    doc.accessors.push({ bufferView: 2, byteOffset: 0, componentType: 5123, count: 3, type: 'SCALAR' });
    doc.meshes[0].primitives.push({ attributes: { POSITION: 0, TEXCOORD_0: 1 }, indices: 3 });
    const input = join(root, 'Square.GLB');
    fs.writeFileSync(input, asGlb(doc, data));
    const output = join(root, 'out');
    const { source } = importGltf(input, output);
    const inspection = inspectScene(output);
    expect(inspection.counts).toEqual({ instances: 1, models: 1, meshes: 2, sourceVertices: 8, faces: 3, renderVertices: 7, triangles: 3 });
    expect(readJson(output, inspection.scene)).toEqual({
      format: 'domiro.scene/1', instances: [{ id: 'node-0', model: 'models/node-0.model.json' }],
    });
    const project = JSON.parse(fs.readFileSync(source, 'utf8'));
    expect(project).toEqual({ format: 'domiro.project/1', application: { id: 'domiro.square', entryScene: inspection.scene } });
    const path = inspection.meshes[0].path;
    const mesh = readJson(output, path);
    expect(mesh.vertices).toEqual([
      { id: 'v-0', position: [0, 0, 0] }, { id: 'v-1', position: [1, 0, 0] },
      { id: 'v-2', position: [1, 1, 0] }, { id: 'v-3', position: [0, 1, 0] },
    ]);
    expect(mesh.faces).toEqual([
      { id: 'f-0', corners: [{ vertex: 'v-0', uv: [0.25, 0.75] }, { vertex: 'v-1', uv: [1, 0] }, { vertex: 'v-2', uv: [1, 1] }] },
      { id: 'f-1', corners: [{ vertex: 'v-0', uv: [0.25, 0.75] }, { vertex: 'v-2', uv: [1, 1] }, { vertex: 'v-3', uv: [0, 1] }] },
    ]);
    expect(readJson(output, inspection.meshes[1].path).faces).toEqual([
      { id: 'f-0', corners: [{ vertex: 'v-0', uv: [0.25, 0.75] }, { vertex: 'v-1', uv: [1, 0] }, { vertex: 'v-3', uv: [0, 1] }] },
    ]);
    const again = join(root, 'again');
    importGltf(input, again);
    expect(fs.readFileSync(join(again, path), 'utf8')).toBe(fs.readFileSync(join(output, path), 'utf8'));
  });
});

test('bakes parent/child TRS and affine matrices into the selected scene, preserving mirrored winding and UV association', () => {
  withDirectory(root => {
    const { doc, binary } = fixture();
    const input = join(root, 'transforms.glb');
    const s = Math.SQRT1_2;
    fs.writeFileSync(input, asGlb({
      ...doc,
      scene: 1,
      scenes: [{ nodes: [3] }, { nodes: [0, 2] }],
      nodes: [
        { children: [1], translation: [10, 20, 30], rotation: [0, 0, s, s] },
        { mesh: 0, scale: [-2, 3, 1] },
        { mesh: 0, matrix: [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -5, 0, 7, 1] },
        { mesh: 0 },
      ],
    }, binary));
    const output = join(root, 'out');
    importGltf(input, output);
    const inspection = inspectScene(output);
    expect(inspection.instances.map(i => i.id)).toEqual(['node-1', 'node-2']);
    const mirrored = readJson(output, inspection.meshes[0].path);
    expect(mirrored.vertices[2].position[0]).toBeCloseTo(7);
    expect(mirrored.vertices[2].position[1]).toBeCloseTo(18);
    expect(mirrored.vertices[2].position[2]).toBeCloseTo(30);
    expect(mirrored.faces[0].corners).toEqual([
      { vertex: 'v-0', uv: [0.25, 0.75] }, { vertex: 'v-2', uv: [1, 1] }, { vertex: 'v-1', uv: [1, 0] },
    ]);
    expect(readJson(output, inspection.meshes[1].path).vertices[2].position).toEqual([-4, 1, 7]);
  });
});

test('reads a nested local glTF buffer and decodes normalized UVs', () => {
  withDirectory(root => {
    const { doc, binary } = fixture();
    doc.buffers[0].uri = 'data/vertices.bin';
    Object.assign(doc.accessors[1], { componentType: 5123, normalized: true });
    for (let i = 0; i < 4; ++i) {
      binary.writeUInt16LE(i === 0 ? 0 : 65535, i * 20 + 12);
      binary.writeUInt16LE(i === 0 ? 32768 : 65535, i * 20 + 14);
    }
    const input = join(root, 'square.gltf');
    fs.mkdirSync(join(root, 'data'));
    fs.writeFileSync(join(root, doc.buffers[0].uri), binary);
    fs.writeFileSync(input, JSON.stringify(doc));
    const output = join(root, 'out');
    importGltf(input, output);
    const [mesh] = inspectScene(output).meshes;
    expect(readJson(output, mesh.path).faces[0].corners[0]).toEqual({ vertex: 'v-0', uv: [0, 32768 / 65535] });
  });
});

test('full-width texture keeps its last pixel and is bounded before inflation', () => {
  const width = 8192;
  const scanline = Buffer.alloc(1 + 4*width);
  scanline.set([109, 10, 59, 223], scanline.length - 4);
  const wide = testPng(scanline, width, 1);
  const tga = pngToTga(wide, 'wide', width);
  expect(tga.readUInt16LE(12)).toBe(width);
  expect([...tga.subarray(-4)]).toEqual([59, 10, 109, 223]);
  expect(() => pngToTga(wide, 'wide', width - 1)).toThrow(/pixel budget/);
  expect(() => pngToTga(testPng(scanline, width + 1, 1), 'too wide')).toThrow(/PNG dimensions/);
});

function sparseSquare(componentType: 5121 | 5123 | 5125, withBase: boolean) {
  const { doc, binary } = fixture();
  const width = componentType === 5121 ? 1 : componentType === 5123 ? 2 : 4;
  const rows = withBase ? [1, 2] : [1, 2, 3];
  const data = Buffer.concat([binary, Buffer.alloc(56)]);
  rows.forEach((row, i) => {
    data.writeUIntLE(row, 96 + i * width, width);
    [row === 3 ? 0 : 2, row === 1 ? 0 : 1, 0].forEach((x, axis) =>
      data.writeFloatLE(x, 112 + 12 * i + 4 * axis));
  });
  const sparse = { count: rows.length, indices: { componentType, bufferView: 2, byteOffset: 4 },
    values: { bufferView: 3, byteOffset: 4 } };
  return { data, doc: { ...doc, buffers: [{ byteLength: data.length }],
    bufferViews: [...doc.bufferViews, { buffer: 0, byteOffset: 92, byteLength: 16 }, { buffer: 0, byteOffset: 108, byteLength: 40 }],
    accessors: [{ ...(withBase ? doc.accessors[0] : {}), type: 'VEC3', componentType: 5126, count: 4,
      min: [0,0,0], max: [2,1,0], sparse }, ...doc.accessors.slice(1)] } };
}

test('sparse positions match dense positions and preserve neighboring interleaved UVs', () => {
  withDirectory(root => {
    const input = join(root, 'square.glb');
    const dense = fixture();
    dense.binary.writeFloatLE(2, 20);
    dense.binary.writeFloatLE(2, 40);
    dense.doc.accessors[0].max = [2,1,0];
    fs.writeFileSync(input, asGlb(dense.doc, dense.binary));
    const path = 'meshes/node-0-primitive-0.mesh';
    const original = readJson(importGltf(input, join(root, 'dense')).projectRoot, path);
    for (const width of [5121, 5123, 5125] as const) for (const base of [true, false]) {
      const { doc, data } = sparseSquare(width, base);
      fs.writeFileSync(input, asGlb(doc, data));
      const result = importGltf(input, join(root, `${width}-${base}`));
      expect(readJson(result.projectRoot, path)).toEqual(original);
    }
  });
});

test('malformed sparse streams never publish a partial project', () => {
  withDirectory(root => {
    const input = join(root, 'bad.glb');
    for (const mode of ['duplicate', 'descending', 'past-end', 'short', 'stride', 'target', 'misaligned', 'offset']) {
      const { doc, data } = sparseSquare(5123, false);
      if (mode === 'duplicate') data.writeUInt16LE(1, 98);
      if (mode === 'descending') data.writeUInt16LE(0, 98);
      if (mode === 'past-end') data.writeUInt16LE(4, 100);
      if (mode === 'short') doc.bufferViews[3].byteLength--;
      if (mode === 'stride') Object.assign(doc.bufferViews[2], { byteStride: 4 });
      if (mode === 'target') Object.assign(doc.bufferViews[3], { target: 34962 });
      if (mode === 'misaligned') doc.bufferViews[2].byteOffset++;
      if (mode === 'offset') Object.assign(doc.accessors[0], { byteOffset: 4 });
      fs.writeFileSync(input, asGlb(doc, data));
      expect(() => importGltf(input, join(root, 'out'))).toThrow(/accessors\[0\].*(sparse|byteOffset)/);
      expect(fs.readdirSync(root)).toEqual(['bad.glb']);
    }
  });
});

test('skin sets share one normalization and cannot reuse a positive joint slot', () => {
  withDirectory(root => {
    const { doc, binary } = deformationFixture();
    const data = Buffer.concat([binary, Buffer.alloc(32)]);
    doc.buffers[0].byteLength = data.length;
    const next = doc.accessors.length;
    for (const offset of [0, 16]) {
      const bufferView = doc.bufferViews.length;
      doc.bufferViews.push({ buffer: 0, byteOffset: binary.length + offset, byteLength: 16, target: 34962 });
      doc.accessors.push({ bufferView, byteOffset: 0, count: 4, type: 'VEC4', componentType: 5121,
        normalized: offset === 16 });
    }
    const input = join(root, 'skin.glb'), out = join(root, 'out');
    const attrs = doc.meshes[0].primitives[0].attributes;
    data[109] = 0;
    data[binary.length] = 1;
    data[binary.length + 16] = 64;
    Object.assign(attrs, { JOINTS_1: next });
    fs.writeFileSync(input, asGlb(doc, data));
    expect(() => importGltf(input, out)).toThrow(/must be paired/);
    Object.assign(attrs, { WEIGHTS_1: next + 1 });
    data[109] = 63;
    fs.writeFileSync(input, asGlb(doc, data));
    expect(() => importGltf(input, out)).toThrow(/repeats a nonzero joint/);
    data[109] = 0;
    fs.writeFileSync(input, asGlb(doc, data));
    importGltf(input, out);
    const mesh = readJson(out, 'meshes/node-0-primitive-0.mesh');
    expect(mesh.vertices[0].weights).toEqual({ 'joint-3': 2/3, 'joint-1': 1/3 });
    expect(mesh.vertices[1].weights).toEqual({ 'joint-1': 1 });
  });
});

test('normalized glTF vertex colors preserve linear alpha without duplicating an exclusively colored material', () => {
  withDirectory(root => {
    for (const componentType of [5121, 5123]) {
      const { doc, binary } = fixture();
      const size = componentType === 5121 ? 1 : 2;
      const max = size === 1 ? 255 : 65535;
      const colors = Buffer.alloc(16 * size);
      [max, 12, 0, max - 1].forEach((c, i) => colors.writeUIntLE(c, i * size, size));
      const data = Buffer.concat([binary, colors]);
      const colored = { ...doc, buffers: [{byteLength: data.length}],
        bufferViews: [...doc.bufferViews, { buffer: 0, byteOffset: binary.length, byteLength: colors.length }],
        accessors: [...doc.accessors, {bufferView: 2, componentType, normalized: true, count: 4, type: 'VEC4'}],
        meshes: [{primitives: [{attributes: {POSITION: 0, COLOR_0: 3}, indices: 2, material: 0}]}],
        materials: [{alphaMode: 'BLEND'}],
      };
      const input = join(root, `${componentType}.glb`), out = join(root, `out-${componentType}`);
      fs.writeFileSync(input, asGlb(colored, data));
      importGltf(input, out);
      const mesh = readJson(out, 'meshes/node-0-primitive-0.mesh');
      expect(mesh.vertices[0].color).toEqual([1, 12/max, 0, (max-1)/max]);
      expect(fs.readdirSync(join(out, 'materials'))).toEqual([mesh.faces[0].material.split('/')[1]]);
      expect(readJson(out, mesh.faces[0].material)).toMatchObject({alphaMode:'blend', vertexColorAsAlbedo:true});
    }
  });
});

test('colored and plain surfaces sharing a base texture get distinct albedo behavior', () => {
  withDirectory(root => {
    const { doc, binary } = materialFixture();
    const p = doc.meshes[0].primitives[0];
    const colored = { ...p, attributes: { ...p.attributes, COLOR_0: 0 } };
    doc.meshes[0].primitives.push(colored);
    const input = join(root, 'shared.glb'), out = join(root, 'out');
    fs.writeFileSync(input, asGlb(doc, binary));
    importGltf(input, out);
    const [plain, painted] = [0, 1].map(i => readJson(out, `meshes/node-0-primitive-${i}.mesh`));
    expect(painted.vertices[2].color).toEqual([1,1,0,1]);
    const uncolored = readJson(out, plain.faces[0].material);
    expect(uncolored.vertexColorAsAlbedo).toBeUndefined();
    expect(readJson(out, painted.faces[0].material)).toEqual({ ...uncolored, vertexColorAsAlbedo: true });
    binary.writeFloatLE(1.5, 20);
    fs.writeFileSync(input, asGlb(doc, binary));
    expect(() => importGltf(input, join(root, 'invalid'))).toThrow(/COLOR_0.*linear color/);
  });
});

test('sparse normal-only shape retains base normal and transforms deltas with the same inverse transpose', () => {
  withDirectory(root => {
    const { doc: base, binary } = fixture();
    const data = Buffer.concat([binary, Buffer.alloc(64)]);
    for (let i = 0; i < 4; i++) data.writeFloatLE(1, 92 + i*12 + 8);
    data[140] = 2;
    data.writeFloatLE(1, 144);
    data.writeFloatLE(-1, 152);
    const doc = { ...base, buffers: [{byteLength: data.length}],
      nodes: [{mesh: 0, scale: [-2, 1, 4], translation: [4, 5, 6]}],
      bufferViews: [...base.bufferViews, {buffer: 0, byteOffset: 92, byteLength: 48},
        {buffer: 0, byteOffset: 140, byteLength: 1}, {buffer: 0, byteOffset: 144, byteLength: 12}],
      accessors: [...base.accessors, {bufferView: 2, componentType: 5126, count: 4, type: 'VEC3'},
        {componentType: 5126, count: 4, type: 'VEC3', sparse: {count: 1,
          indices: {bufferView: 3, componentType: 5121}, values: {bufferView: 4}}}],
      meshes: [{primitives: [{attributes: {POSITION: 0, NORMAL: 3}, indices: 2, targets: [{NORMAL: 4}]}]}],
    };
    const input = join(root, 'shape.glb'), out = join(root, 'out');
    fs.writeFileSync(input, asGlb(doc, data));
    importGltf(input, out);
    const mesh = readJson(out, 'meshes/node-0-primitive-0.mesh');
    expect(mesh.vertices[2].morphs).toEqual({'morph-0': [0,0,0]});
    // Unlike JSON, the binary source preserves the flipped axis' negative zero.
    expect(mesh.vertices[2].morphNormals).toEqual({'morph-0': [-2,-0,-1]});
    expect(mesh.vertices[0].morphNormals).toBeUndefined();
    expect(mesh.faces[0].corners[0].normal).toEqual([-0,-0,1]);
  });
});

const invalid: [string, (f: Fixture) => void, RegExp][] = [
  ['bufferView bounds', ({ doc }) => { Object.assign(doc.bufferViews[0], { byteOffset: 4, byteLength: 92 }); }, /bufferViews\[0\].*buffer bounds/],
  ['accessor bounds', ({ doc }) => { doc.accessors[0].count = 5; }, /accessors\[0\].*bufferView bounds/],
  ['accessor reference', ({ doc }) => { doc.accessors[0].bufferView = 2; }, /accessors\[0\].bufferView.*out of range/],
  ['node mesh reference', ({ doc }) => { doc.nodes[0].mesh = 1; }, /nodes\[0\].mesh.*out of range/],
  ['scene node reference', ({ doc }) => { doc.scenes[0].nodes[0] = 2; }, /scenes\[0\].nodes\[0\].*out of range/],
  ['index outside POSITION', ({ binary }) => { binary.writeUInt16LE(4, 82); }, /indices\[1\].*out of range/],
  ['index repeats inside triangle', ({ binary }) => { binary.writeUInt16LE(0, 82); }, /repeats a vertex index/],
  ['non-finite position', ({ binary }) => { binary.writeFloatLE(Infinity, 0); }, /POSITION: non-finite component/],
  ['animation missing samplers', ({ doc }) => { Object.assign(doc, { animations: [{}] }); }, /animations\[0\]\.samplers/],
  ['missing skin reference', ({ doc }) => { Object.assign(doc.nodes[0], { skin: 0 }); }, /nodes\[0\]\.skin.*out of range/],
  ['invalid material reference', ({ doc }) => { Object.assign(doc.meshes[0].primitives[0], { material: 0 }); }, /material.*out of range/],
  ['normal morph without base normals', ({ doc }) => { Object.assign(doc.meshes[0].primitives[0], { targets: [{ NORMAL: 0 }] }); }, /requires a base NORMAL/],
  ['projective transform', ({ doc }) => { Object.assign(doc.nodes[0], { matrix: [1, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1] }); }, /expected an affine/],
  ['cycle', ({ doc }) => { Object.assign(doc.nodes[0], { children: [0] }); }, /cycle in node hierarchy/],
];

for (const [name, corrupt, expected] of invalid) {
  test(`rejects ${name} before creating output`, () => {
    withDirectory(root => {
      const data = fixture();
      corrupt(data);
      const input = join(root, 'invalid.glb');
      fs.writeFileSync(input, asGlb(data.doc, data.binary));
      expect(() => importGltf(input, join(root, 'out'))).toThrow(expected);
      expect(fs.readdirSync(root)).toEqual(['invalid.glb']);
    });
  });
}

test('rejects a GLB chunk whose declared length would exceed the file', () => {
  withDirectory(root => {
    const { doc, binary } = fixture();
    const bytes = asGlb(doc, binary);
    bytes.writeUInt32LE(0x40000000, 12);
    const input = join(root, 'truncated.glb');
    fs.writeFileSync(input, bytes);
    expect(() => importGltf(input, join(root, 'out'))).toThrow(/GLB JSON chunk.*out-of-bounds/);
    expect(fs.readdirSync(root)).toEqual(['truncated.glb']);
  });
});

test('rejects traversal, absolute paths, URLs, encoded and special local paths without reading outside the source directory', () => {
  withDirectory(root => {
    const { doc, binary } = fixture();
    const folder = join(root, 'gltf');
    fs.mkdirSync(folder);
    const outside = join(root, 'outside.bin');
    fs.writeFileSync(outside, binary);
    const input = join(folder, 'unsafe.gltf');
    for (const uri of ['../outside.bin', '..\\outside.bin', outside, '/outside.bin', 'C:outside.bin', 'data:application/octet-stream;base64,AAAA',
      'https://example.invalid/file.bin', '//localhost/files/outside.bin', 'file:///outside.bin', '%2e%2e/outside.bin', 'data/outside.bin?query', 'NUL.bin']) {
      doc.buffers[0].uri = uri;
      fs.writeFileSync(input, JSON.stringify(doc));
      expect(() => importGltf(input, join(folder, 'out'))).toThrow(/confined local buffer URI/);
    }
    expect(fs.readdirSync(folder)).toEqual(['unsafe.gltf']);
    expect(fs.readFileSync(outside).equals(binary)).toBe(true);
  });
});

test('does not follow a local buffer directory symlink or junction', () => {
  withDirectory(root => {
    const { doc, binary } = fixture();
    const folder = join(root, 'gltf');
    const outside = join(root, 'other');
    fs.mkdirSync(folder);
    fs.mkdirSync(outside);
    fs.writeFileSync(join(outside, 'data.bin'), binary);
    fs.symlinkSync(outside, join(folder, 'link'), process.platform === 'win32' ? 'junction' : 'dir');
    const input = join(folder, 'unsafe.gltf');
    doc.buffers[0].uri = 'link/data.bin';
    fs.writeFileSync(input, JSON.stringify(doc));
    expect(() => importGltf(input, join(folder, 'out'))).toThrow(/without symlinks or junctions/);
    expect(fs.existsSync(join(folder, 'out'))).toBe(false);
  });
});

test('leaves an existing destination alone and cleans staging when publication fails', () => {
  withDirectory(root => {
    const { doc, binary } = fixture();
    const input = join(root, 'input.glb');
    fs.writeFileSync(input, asGlb(doc, binary));
    const existing = join(root, 'existing');
    fs.mkdirSync(existing);
    expect(() => importGltf(input, existing)).toThrow(/expected a new output directory/);
    const fresh = join(root, 'out');
    const rename = spyOn(fs, 'renameSync').mockImplementation(() => { throw Error('publication interrupted'); });
    try {
      expect(() => importGltf(input, fresh)).toThrow('publication interrupted');
    } finally {
      rename.mockRestore();
    }
    expect(fs.readdirSync(existing)).toEqual([]);
    expect(fs.readdirSync(root).sort()).toEqual(['existing', 'input.glb']);
  });
});

test('persists editable binding references with stable scene, mesh and clip IDs', () => {
  withDirectory(root => {
    const { doc, binary } = deformationFixture();
    const input = join(root, 'deform.glb');
    const output = join(root, 'project');
    fs.writeFileSync(input, asGlb(doc, binary));
    const { deformation } = importGltf(input, output);
    const [binding] = readJson(output, 'domiro.project.json').deformation;
    expect(binding).toEqual({
      instance: 'node-0',
      rig: 'rigs/skin-0.rig.json',
      skins: [0, 1].map(p => ({
        mesh: `meshes/node-0-primitive-${p}.mesh`,
        skin: `skins/node-0-primitive-${p}.skin.json`,
      })),
      clips: { rest: 'clips/node-0-rest.clip.json', 'animation-0': 'clips/node-0-animation-0.clip.json' },
      restClip: 'rest',
    });
    expect(deformation).toEqual([{ instance: binding.instance, rig: binding.rig, skins: binding.skins,
      clips: [binding.clips.rest, binding.clips['animation-0']] }]);
    const inspection = inspectScene(output);
    expect(inspection.instances[0].id).toBe(binding.instance);
    const rig = readJson(output, binding.rig);
    expect(rig.joints.map((j: { id: string; parent: string | null }) => [j.id, j.parent]))
      .toEqual([['joint-1', null], ['joint-2', 'joint-1'], ['joint-3', 'joint-2']]);
    for (const { mesh, skin } of binding.skins as { mesh: string; skin: string }[]) {
      const base = inspection.meshes.find(entry => entry.path === mesh)!.vertices.find(v => v.sourceVertexId === 'v-0')!;
      expect(base.position).toEqual([0, 0, 0]);
      expect(base.weights).toEqual({ 'joint-1': 127/255, 'joint-3': 128/255 });
      expect(base.morphs).toEqual({ 'morph-0': [0, 0, 2] });
      const matrices = readJson(output, skin);
      expect(matrices.inverseBind['joint-3']).toEqual([1, 0, 0, -10, 0, 1, 0, -5, 0, 0, 1, 0, 0, 0, 0, 1]);
    }
    const rest = readJson(output, binding.clips[binding.restClip]);
    const motion = readJson(output, binding.clips['animation-0']);
    expect(rest).toEqual({ format: 'domiro.clip/1', rig: rig.id, duration: 0, tracks: [],
      morphWeights: { 'morph-0': [{ time: 0, value: .25 }] } });
    expect(motion.tracks).toEqual([{ joint: 'joint-3', translation: [
      { time: 0, value: [0, 3, 0] }, { time: 1, value: [0, 7, 0] },
    ] }]);
    expect(motion.morphWeights['morph-0']).toEqual([{ time: 0, value: .25 }, { time: 1, value: .75 }]);
    const again = join(root, 'again');
    importGltf(input, again);
    expect(readJson(again, 'domiro.project.json')).toEqual(readJson(output, 'domiro.project.json'));
  });
});

test('morph-only geometry keeps node defaults and transforms deltas without translation', () => {
  withDirectory(root => {
    const { doc, binary } = deformationFixture();
    const input = join(root, 'morph.glb');
    const output = join(root, 'project');
    const primitives = doc.meshes[0].primitives.map(primitive => ({
      ...primitive, attributes: { POSITION: 0, TEXCOORD_0: 1 },
    }));
    fs.writeFileSync(input, asGlb({
      ...doc, skins: [], animations: [],
      nodes: [{ mesh: 0, translation: [5, 6, 7], scale: [1, 2, 3] }],
      scenes: [{ nodes: [0] }], meshes: [{ primitives, weights: [.5] }],
    }, binary));
    importGltf(input, output);
    const [binding] = readJson(output, 'domiro.project.json').deformation;
    const [mesh] = inspectScene(output).meshes;
    const vertex = mesh.vertices.find(v => v.sourceVertexId === 'v-0')!;
    expect(vertex.position).toEqual([5, 6, 7]);
    expect(vertex.weights).toBeUndefined();
    expect(vertex.morphs).toEqual({ 'morph-0': [0, 0, 6] });
    expect(binding.clips).toEqual({ rest: 'clips/node-0-rest.clip.json' });
    expect(readJson(output, binding.clips[binding.restClip]).morphWeights).toEqual({ 'morph-0': [{ time: 0, value: .5 }] });
  });
});

const poseTool = process.env.DOMIRO_POSE_TEST_BIN;
const renderTool = process.env.DOMIRO_RENDER_TEST_BIN;
test('compiles fresh pose resources from the authored project without the GLB or import stdout', () => {
  withDirectory(root => {
    const { doc, binary } = deformationFixture();
    const input = join(root, 'deform.glb');
    const output = join(root, 'project');
    fs.writeFileSync(input, asGlb(doc, binary));
    const command = (argv: string[]) => {
      const result = Bun.spawnSync(argv, { stdout: 'pipe', stderr: 'pipe' });
      if (result.exitCode !== 0) throw Error(result.stderr.toString());
      return result.stdout;
    };
    const cli = join(import.meta.dir, 'domiro.ts');
    command([process.execPath, cli, 'import', 'gltf', input, output]);
    fs.rmSync(input);
    const project = readJson(output, 'domiro.project.json');
    const { resources, bindings } = compilePoseAssets(output, inspectScene(output), project.deformation);
    expect(bindings.map(({ instance, mesh, clips }) => ({ instance, mesh, clips }))).toEqual([0, 1].map(p => ({
      instance: 'node-0', mesh: `meshes/node-0-primitive-${p}.mesh`, clips: ['animation-0', 'rest'],
    })));
    expect(resources.map(({ path }) => path).sort()).toEqual(bindings.map(({ resource }) => resource).sort());
    for (const { path, content } of resources) {
      const asset = JSON.parse(content);
      expect(path).toMatch(/^pose-[a-f0-9]{64}\.json$/);
      expect(asset.format).toBe('domiro.pose/1');
      expect(asset.restClip).toBe('rest');
      expect(asset.clips.rest.morphWeights['morph-0']).toEqual([{ time: 0, value: .25 }]);
    }
    const packageRoot = process.env.DOMIRO_PACK_POSE_TEST ? join(root, 'built') : undefined;
    if (packageRoot) {
      if (!poseTool) throw Error('DOMIRO_PACK_POSE_TEST requires DOMIRO_POSE_TEST_BIN');
      command([process.execPath, cli, 'build', '--project', output, '--output', packageRoot]);
      fs.rmSync(output, { recursive: true });
    }
    const poseRoot = packageRoot ?? root;
    if (!packageRoot) for (const { path, content } of resources) fs.writeFileSync(join(poseRoot, path), content);
    if (!poseTool) return;
    const restRows: string[] = [];
    const posedRows: string[] = [];
    for (const { resource } of bindings) {
      const restArgs = [poseTool, '--asset', join(poseRoot, resource)];
      const poseArgs = [...restArgs, '--clip', 'animation-0', '--time', '0.5'];
      const rest = JSON.parse(command(restArgs).toString());
      const sample = JSON.parse(command(poseArgs).toString());
      expect(rest.positions[rest.sourceVertexIds.indexOf('v-0')]).toEqual([0, 0, .5]);
      const [x, y, z] = sample.positions[sample.sourceVertexIds.indexOf('v-0')];
      expect(x).toBeCloseTo(0, 9);
      expect(y).toBeCloseTo(256/255, 9);
      expect(z).toBeCloseTo(1, 9);
      if (renderTool) {
        restRows.push(command([...restArgs, '--format', 'tri']).toString().trim().split(/\r?\n/).slice(1).join('\n'));
        posedRows.push(command([...poseArgs, '--format', 'tri']).toString().trim().split(/\r?\n/).slice(1).join('\n'));
      }
    }
    if (renderTool) {
      const frames = [restRows, posedRows].map((rows, i) => {
        const triangles = join(root, `sample-${i}.tri`);
        const tga = join(root, `sample-${i}.tga`);
        fs.writeFileSync(triangles, `DOMIRO_TRIANGLES 1\n${rows.join('\n')}\n`);
        command([renderTool, triangles, tga, '64', '64']);
        const frame = fs.readFileSync(tga);
        expect(frame.readUInt16LE(12)).toBe(64);
        expect(frame.readUInt16LE(14)).toBe(64);
        expect(frame.subarray(18).some((value, p) => p % 4 === 3 && value === 255)).toBe(true);
        return frame;
      });
      expect(frames[0].equals(frames[1])).toBe(false);
    }
  });
});

test('preserves disjoint STEP/LINEAR/CUBICSPLINE joint keys through packing and pose sampling', () => {
  withDirectory(root => {
    const { doc, binary } = deformationFixture();
    const data = [binary];
    const add = (type: string, count: number, values: number[], range?: [number, number]) => {
      const bytes = Buffer.alloc(values.length * 4);
      values.forEach((value, i) => bytes.writeFloatLE(value, i*4));
      const bufferView = doc.bufferViews.length;
      doc.bufferViews.push({ buffer: 0, byteOffset: doc.buffers[0].byteLength, byteLength: bytes.length, target: undefined });
      doc.buffers[0].byteLength += bytes.length;
      data.push(bytes);
      return doc.accessors.push({ bufferView, byteOffset: 0, type, componentType: 5126, count,
        ...(range && { min: [range[0]], max: [range[1]] }) }) - 1;
    };
    doc.nodes[0].weights = [0];
    const anim = doc.animations[0];
    const scaleInput = add('SCALAR', 2, [.5, 2.5], [.5, 2.5]);
    const scaleOutput = add('VEC3', 2, [1, 1, 1, 3, 1, 1]);
    const rotationInput = add('SCALAR', 2, [.25, 2.25], [.25, 2.25]);
    const rotationOutput = add('VEC4', 6, [
      0, 0, 0, 0,  0, 0, 0, 1,  2, 0, 0, 0,
      -2, 0, 0, 0,  0, 0, 0, 1,  0, 0, 0, 0,
    ]);
    const step = anim.samplers[0];
    anim.samplers = [{ ...step, interpolation: 'STEP' },
      { input: scaleInput, output: scaleOutput, interpolation: 'LINEAR' },
      { input: rotationInput, output: rotationOutput, interpolation: 'CUBICSPLINE' }];
    anim.channels = ['translation', 'scale', 'rotation'].map((path, sampler) => ({ sampler, target: { node: 3, path } }));
    const input = join(root, 'mixed.glb');
    const output = join(root, 'project');
    fs.writeFileSync(input, asGlb(doc, Buffer.concat(data)));
    importGltf(input, output);
    const { deformation } = readJson(output, 'domiro.project.json');
    expect(readJson(output, deformation[0].clips.rest).format).toBe('domiro.clip/1');
    const motion = readJson(output, deformation[0].clips['animation-0']);
    expect(motion).toMatchObject({ format: 'domiro.clip/2', duration: 2.5, tracks: [{
      joint: 'joint-3', interpolation: { translation: 'STEP', rotation: 'CUBICSPLINE' },
      translation: [{ time: 0, value: [0, 3, 0] }, { time: 1, value: [0, 7, 0] }],
      scale: [{ time: .5, value: [1, 1, 1] }, { time: 2.5, value: [3, 1, 1] }],
      rotation: [
        { time: .25, inTangent: [0, 0, 0, 0], value: [0, 0, 0, 1], outTangent: [2, 0, 0, 0] },
        { time: 2.25, inTangent: [-2, 0, 0, 0], value: [0, 0, 0, 1], outTangent: [0, 0, 0, 0] },
      ],
    }] });
    const { manifest, files } = compileScenePackage(output);
    const capabilities = { format: 'domiro.player-check/1', poseAssets: 1 };
    expect(() => validatePlayerCapabilities(JSON.stringify(capabilities), manifest, 'stale.exe')).toThrow(/packaged joint interpolation/);
    validatePlayerCapabilities(JSON.stringify({ ...capabilities, jointInterpolation: 1 }), manifest, 'current.exe');
    if (!poseTool) return;
    const pose = join(root, 'compiled.pose.json');
    const resource = manifest.deformation![0].resource;
    fs.writeFileSync(pose, files.get(resource)!);
    // At 1.25s: child global y = 2 + 7, scale x = 1.75 and rotation = +90° X.
    // Its inverse-bind point (-10,-5,0) contributes through weight 128/255.
    for (const [time, expected] of [[.125, [0, 0, 0]], [1.25, [-7.5, 9, -5].map(v => v*128/255)]] as const) {
      const result = Bun.spawnSync([poseTool, '--asset', pose, '--clip', 'animation-0', '--time', String(time)]);
      if (result.exitCode !== 0) throw Error(result.stderr.toString());
      const frame = JSON.parse(result.stdout.toString());
      const actual = frame.positions[frame.sourceVertexIds.indexOf('v-0')];
      for (let i = 0; i < 3; i++) expect(actual[i]).toBeCloseTo(expected[i], 9);
    }
    const bundle = JSON.parse(String(files.get(resource)));
    const clip = bundle.clips['animation-0'];
    for (const [broken, diagnostic] of [
      [{ ...clip, format: 'domiro.clip/1' }, /unknown field interpolation/],
      [{ ...clip, tracks: [{ ...clip.tracks[0], rotation: clip.tracks[0].rotation.map(({ time, value }: { time: number; value: number[] }) =>
        ({ time, value })) }] }, /cubic keys require inTangent and outTangent/],
    ] as const) {
      bundle.clips['animation-0'] = broken;
      fs.writeFileSync(pose, JSON.stringify(bundle));
      const result = Bun.spawnSync([poseTool, '--asset', pose]);
      expect(result.exitCode).not.toBe(0);
      expect(result.stderr.toString()).toMatch(diagnostic);
    }
  });
});

test('rejects unsupported or malformed deformation without publishing any project files', () => {
  withDirectory(root => {
    const { doc, binary } = deformationFixture();
    const input = join(root, 'deform.glb');
    const output = join(root, 'project');
    doc.animations[0].samplers[0].interpolation = 'CUBICSPLINE';
    fs.writeFileSync(input, asGlb(doc, binary));
    expect(() => importGltf(input, output)).toThrow(/expected 6 VEC3 output elements/);
    doc.animations[0].samplers[0].interpolation = 'CATMULLROMSPLINE';
    fs.writeFileSync(input, asGlb(doc, binary));
    expect(() => importGltf(input, output)).toThrow(/expected LINEAR, STEP or CUBICSPLINE/);
    doc.animations[0].samplers[0].interpolation = 'LINEAR';
    doc.animations[0].samplers[1].interpolation = 'STEP';
    fs.writeFileSync(input, asGlb(doc, binary));
    expect(() => importGltf(input, output)).toThrow(/morph weights only support LINEAR/);
    doc.animations[0].samplers[1].interpolation = 'LINEAR';
    binary[92] = 2;
    fs.writeFileSync(input, asGlb(doc, binary));
    expect(() => importGltf(input, output)).toThrow(/joint slot 2 is out of range/);
    expect(fs.readdirSync(root)).toEqual(['deform.glb']);
  });
});

test('imports an embedded PNG, mirrored normals, and two independent per-corner UV channels through mesh edit and render compilation', () => {
  withDirectory(root => {
    const { doc, binary } = materialFixture();
    const input = join(root, 'colors.glb');
    const output = join(root, 'project');
    fs.writeFileSync(input, asGlb({ ...doc, nodes: [{ mesh: 0, scale: [-2, 3, 1] }] }, binary));
    importGltf(input, output);
    const scene = inspectScene(output);
    const meshPath = scene.meshes[0].path;
    const mesh = readJson(output, meshPath);
    expect(mesh.faces[0].corners.map(({ vertex }: { vertex: string }) => vertex)).toEqual(['v-0', 'v-2', 'v-1']);
    const original = mesh.faces[0].corners[0];
    expect(original.uv).toEqual([0, 1]);
    expect(original.uv2).toEqual([.75, .25]);
    expect(original.normal[0]).toBeCloseTo(-1 / Math.sqrt(5), 10);
    expect(original.normal[2]).toBeCloseTo(2 / Math.sqrt(5), 10);
    const edited = splitEdge(mesh, 'v-0', 'v-2', .5, 'mid');
    fs.writeFileSync(join(output, meshPath), encodeMesh(edited));
    const compiled = inspectScene(output);
    const middle = compiled.meshes[0].vertices.find(vertex => vertex.sourceVertexId === 'mid')!;
    expect(middle.uv).toEqual([.5, .5]);
    expect(middle.uv2).toEqual([.5, .5]);
    expect(middle.normal?.[0]).toBeCloseTo(original.normal[0], 10);
    expect(edited.faces.every(face => face.material === mesh.faces[0].material)).toBe(true);
    const material = readJson(output, mesh.faces[0].material);
    expect(material).toEqual({ format: 'domiro.material/1', baseColorFactor: [.8, 1, 1, 1],
      alphaMode: 'opaque', baseTexture: 'textures/image-0.tga',
      baseSampler: { wrapS: 'clampToEdge', wrapT: 'clampToEdge', minFilter: 'nearest', magFilter: 'nearest' } });
    const render = compileRenderScene(output, compiled)!;
    expect(render.content).toContain('material opaque 0.8 1 1 1 0 -1');
    expect(render.content).toContain('0 1 0.75 0.25');
    const [texture] = render.resources;
    expect([...texture.content.slice(16)]).toEqual([32, 0x28,
      0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 0, 255, 255, 255]);
  });
});

test('preserves glTF MASK cutoff defaults, zero, and fully discarded values with the base sampler', () => {
  withDirectory(root => {
    const { doc, binary } = materialFixture();
    const input = join(root, 'masked.glb');
    const cutoffs = [[undefined, .5], [0, 0], [.75, .75], [2, 2], [1 + Number.EPSILON, 2], [1e100, 2]] as const;
    for (const [i, [alphaCutoff, cutoff]] of cutoffs.entries()) {
      const output = join(root, `mask-${i}`);
      fs.writeFileSync(input, asGlb({ ...doc, materials: [{ ...doc.materials[0], alphaMode: 'MASK', alphaCutoff }] }, binary));
      importGltf(input, output);
      const inspected = inspectScene(output);
      expect(inspected.materials![0]).toMatchObject({alphaMode: 'mask', alphaCutoff: cutoff,
        baseColorFactor: [.8, 1, 1, 1], baseTexture: 'textures/image-0.tga'});
      const render = compileRenderScene(output, inspected)!;
      expect(render.content).toStartWith('DOMIRO_SCENE 6\n');
      expect(render.content).toContain(`BASE_SAMPLER clampToEdge clampToEdge nearest nearest MASK ${cutoff}\n`);
    }
  });
});

test('reads only bounded local or embedded PNG images and rejects unsupported source semantics before publishing', () => {
  withDirectory(root => {
    const { doc, binary, png, geometrySize } = materialFixture();
    const input = join(root, 'colors.gltf');
    const external = { ...doc, buffers: [{ uri: 'mesh.bin', byteLength: geometrySize }], bufferViews: doc.bufferViews.slice(0, 4) };
    fs.writeFileSync(join(root, 'mesh.bin'), binary.subarray(0, geometrySize));
    fs.mkdirSync(join(root, 'images'));
    fs.writeFileSync(join(root, 'images', 'basis.png'), png);
    for (const [n, uri] of ['images/basis.png', `data:image/png;base64,${png.toString('base64')}`].entries()) {
      const output = join(root, `valid-${n}`);
      fs.writeFileSync(input, JSON.stringify({ ...external, images: [{ uri }] }));
      importGltf(input, output);
      const [material] = inspectScene(output).materials!;
      expect(material.baseTexture).toBe('textures/image-0.tga');
    }
    const invalidOutput = join(root, 'out');
    const reject = (patch: object, expected: RegExp) => {
      fs.writeFileSync(input, JSON.stringify({ ...external, images: [{ uri: 'images/basis.png' }], ...patch }));
      expect(() => importGltf(input, invalidOutput)).toThrow(expected);
      expect(fs.existsSync(invalidOutput)).toBe(false);
    };
    for (const uri of ['../outside.png', '%2e%2e/outside.png', '//host/images/unsafe.png', 'https://example.invalid/texture.png']) {
      reject({ images: [{ uri }] }, /confined local image URI/);
    }
    reject({ images: [{ uri: 'images/process.exe' }] }, /only local \.png image/);
    reject({ images: [{ uri: 'images/basis.png', mimeType: 'image/jpeg' }] }, /only image\/png/);
    reject({ textures: [{ source: 0, sampler: 1 }] }, /textures\[0\]\.sampler: reference out of range/);
    reject({ samplers: [{ ...doc.samplers[0], magFilter: 9987 }] }, /samplers\[0\]\.magFilter: unsupported glTF sampler enum/);
    reject({ samplers: [{ ...doc.samplers[0], wrapT: 0 }] }, /samplers\[0\]\.wrapT: unsupported glTF sampler enum/);
    reject({ materials: [{ alphaMode: 'UNKNOWN' }] }, /only OPAQUE, BLEND, and MASK/);
    reject({ materials: [{ alphaMode: 'MASK', alphaCutoff: -1 }] }, /alphaCutoff: expected a nonnegative/);
    reject({ materials: [{ pbrMetallicRoughness: { baseColorTexture: { index: 0, texCoord: 2 } } }] }, /support TEXCOORD_0 or TEXCOORD_1 only/);
    reject({ materials: [{ ...doc.materials[0], pbrMetallicRoughness: { metallicFactor: 1.5 } }] }, /metallicFactor: expected a number within/);
    reject({ materials: [{ doubleSided: true }] }, /double-sided lighting is unsupported/);
    reject({ materials: [{ alphaCutoff: .5 }] }, /alphaCutoff: expected .* explicit alphaMode/);
    reject({ materials: [{ normalTexture: { index: 0 } }] }, /unsupported field "normalTexture"/);
    const bomb = testPng(Buffer.alloc(300_000));
    reject({ images: [{ uri: `data:image/png;base64,${bomb.toString('base64')}` }] }, /oversize PNG deflate stream/);
    expect(fs.readdirSync(root).some(name => name.startsWith('.domiro-import-'))).toBe(false);
  });
});

test('compiles unlit cartoon surfaces with independent sampler bindings and preserves source UV0 when base uses UV1', () => {
  withDirectory(root => {
    const { doc, binary } = cartoonFixture();
    const input = join(root, 'cartoon.glb'), output = join(root, 'source');
    fs.writeFileSync(input, asGlb(doc, binary));
    const result = importGltf(input, output);
    expect(result.warnings).toEqual([
      expect.stringMatching(/meshes\[0\].*TEXCOORD_1.*Domiro uv.*TEXCOORD_0.*uv2/),
      expect.stringMatching(/meshes\[1\].*TEXCOORD_1.*Domiro uv.*TEXCOORD_0.*uv2/),
    ]);
    const scene = inspectScene(output);
    expect(scene.materials!.map(({ fragment, baseSampler }) => ({ fragment, baseSampler }))).toEqual([
      { fragment: [['baseColor']], baseSampler: { wrapS: 'repeat', wrapT: 'repeat', minFilter: 'linearMipmapLinear', magFilter: 'linear' } },
      { fragment: [['baseColor']], baseSampler: { wrapS: 'mirroredRepeat', wrapT: 'clampToEdge', minFilter: 'nearestMipmapNearest', magFilter: 'nearest' } },
    ]);
    const render = compileRenderScene(output, scene)!;
    expect(render.resources).toHaveLength(1); // Two samplers must not duplicate/unshare the PNG bytes.
    expect(render.content).toContain('1.25 0.25 0 1'); // base UV was remapped; the original first corner UV remains editable.
    for (const { vertices } of scene.meshes) {
      expect(vertices[0].uv).toEqual([1.25, .25]);
      expect(vertices[0].uv2).toEqual([0, 1]);
    }
    const { manifest, files } = compileScenePackage(output);
    const packed = String(files.get(manifest.renderScene!));
    expect(packed).toContain('frag 1 baseColor BASE_SAMPLER repeat repeat linearMipmapLinear linear');
    expect(packed).toContain('frag 1 baseColor BASE_SAMPLER mirroredRepeat clampToEdge nearestMipmapNearest nearest');
  });
});

test('keeps explicit OPAQUE/BLEND semantics and warns about approximated core glTF shading', () => {
  withDirectory(root => {
    const { doc, binary } = materialFixture();
    const input = join(root, 'alpha.glb'), output = join(root, 'source');
    const pbr = doc.materials[0].pbrMetallicRoughness;
    fs.writeFileSync(input, asGlb({ ...doc, materials: [{
      alphaMode: 'BLEND', alphaCutoff: 2,
      pbrMetallicRoughness: { ...pbr, metallicFactor: 0, roughnessFactor: .5, baseColorFactor: [.2, .4, .8, .25] },
    }] }, binary));
    const result = importGltf(input, output);
    const w = result.warnings?.join('\n');
    expect(w).toContain('metallicFactor (0) or roughnessFactor (0.5)');
    expect(w).toContain('even with default PBR factors');
    expect(w).toContain('without back-face culling');
    const scene = inspectScene(output);
    expect(compileRenderScene(output, scene)?.content).toContain('material blend 0.2 0.4 0.8 0.25 0 -1');
  });
});

test('rejects undeclared/unsupported visual extensions and missing selected UV before staging', () => {
  withDirectory(root => {
    const { doc, binary } = cartoonFixture();
    const input = join(root, 'cartoon.glb'), output = join(root, 'source');
    const reject = (patch: object, expected: RegExp) => {
      fs.writeFileSync(input, asGlb({ ...doc, ...patch }, binary));
      expect(() => importGltf(input, output)).toThrow(expected);
      expect(fs.readdirSync(root)).toEqual(['cartoon.glb']);
    };
    reject({ extensionsRequired: undefined, extensionsUsed: undefined }, /KHR_materials_unlit: must be declared in extensionsUsed/);
    reject({ extensionsUsed: ['KHR_texture_transform'] }, /extensionsUsed: unsupported extension "KHR_texture_transform"/);
    const primitive = doc.meshes[0].primitives[0];
    reject({ meshes: [{ primitives: [
      { ...primitive, attributes: { POSITION: 0, TEXCOORD_0: 1 } },
    ] }] }, /base texture requires a TEXCOORD_1 accessor/);
    reject({ meshes: [{ primitives: [
      { ...primitive, attributes: { POSITION: 0, TEXCOORD_1: 4 } },
    ] }] }, /indexed UV sets must start with TEXCOORD_0/);
  });
});

const blenderCartoon = `
import bpy
from pathlib import Path

root = Path(__file__).parent
bpy.ops.wm.read_factory_settings(use_empty=True)
image = bpy.data.images.new('OwnedCartoonPixels', width=2, height=2, alpha=False)
image.pixels[:] = (0,0,1,1, 1,1,0,1, 1,0,0,1, 0,1,0,1)
image.file_format = 'PNG'
image.filepath_raw = str(root / 'cartoon.png')
image.save()
image.pack()
for index, (wrap, filtering) in enumerate((('REPEAT', 'Linear'), ('MIRROR', 'Closest'))):
    mesh = bpy.data.meshes.new(f'Cartoon{index}')
    mesh.from_pydata(((-.5,0,-.5),(.5,0,-.5),(.5,0,.5),(-.5,0,.5)), [], [(0,1,2,3)])
    mesh.update()
    mesh.polygons[0].use_smooth = True
    original = mesh.uv_layers.new(name='Edit')
    for i, uv in enumerate(((0,0),(1,0),(1,1),(0,1))):
        original.data[i].uv = uv
    paint = mesh.uv_layers.new(name='Paint')
    for loop in paint.data:
        loop.uv = (1.25,.75)
    mesh.uv_layers.active = original
    obj = bpy.data.objects.new(mesh.name, mesh)
    bpy.context.scene.collection.objects.link(obj)
    obj.location.x = -.625 if index == 0 else .625
    material = bpy.data.materials.new(mesh.name)
    material.use_nodes = True
    material.use_backface_culling = False
    tree = material.node_tree
    tree.nodes.clear()
    uv = tree.nodes.new('ShaderNodeUVMap')
    uv.uv_map = paint.name
    tex = tree.nodes.new('ShaderNodeTexImage')
    tex.image = image
    tex.extension = wrap
    tex.interpolation = filtering
    out = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(uv.outputs['UV'], tex.inputs['Vector'])
    tree.links.new(tex.outputs['Color'], out.inputs['Surface'])
    mesh.materials.append(material)
bpy.ops.export_scene.gltf(filepath=str(root / 'cartoon.glb'), export_format='GLB', export_image_format='AUTO',
    export_animations=False, export_texcoords=True, export_normals=True, export_yup=True)
`;

const packCli = () => process.env.DOMIRO_GLTF_PACK_TEST_CLI
  ? [process.env.DOMIRO_GLTF_PACK_TEST_CLI] : [process.execPath, join(import.meta.dir, 'domiro.ts')];

test.if(process.env.DOMIRO_GLTF_CARTOON_PACK_TEST === '1')('public CLI packages unlit repeat/mirror pixels from glTF on the native GPU', () => {
  withDirectory(root => {
    const input = join(root, 'cartoon.glb'), project = join(root, 'source'), bundle = join(root, 'bundle');
    const cli = packCli();
    function run(...argv: string[]) {
      const { exitCode, stdout, stderr } = Bun.spawnSync(argv, { stdout: 'pipe', stderr: 'pipe', timeout: 30_000 });
      if (exitCode !== 0) throw Error(`${argv[0]} (${exitCode}): ${stderr.toString()}`);
      return stdout.toString();
    }
    const blender = process.env.DOMIRO_GLTF_BLENDER_TEST_BIN;
    if (blender) {
      const author = join(root, 'cartoon.py');
      fs.writeFileSync(author, blenderCartoon);
      run(blender, '--background', '--factory-startup', '--python-exit-code', '7', '--python', author);
    } else {
      const { doc, binary } = cartoonFixture();
      fs.writeFileSync(input, asGlb(doc, binary));
    }
    const imported = JSON.parse(run(...cli, 'import', 'gltf', input, project));
    expect(imported.warnings[0]).toContain('TEXCOORD_1 is stored as Domiro uv');
    const importedScene = inspectScene(project);
    for (const { vertices } of importedScene.meshes) {
      expect(vertices[0].uv).toEqual([1.25, .25]);
      expect(vertices[0].uv2).toBeDefined();
      expect(vertices[0].normal?.[2]).toBeGreaterThan(.5);
    }
    const { application } = readJson(project, 'domiro.project.json');
    const scene = join(project, application.entryScene);
    fs.writeFileSync(scene, JSON.stringify({ ...readJson(project, application.entryScene), lights: [] }));
    fs.rmSync(input);
    run(...cli, 'build', '--project', project, '--output', bundle);
    fs.rmSync(project, { recursive: true });
    const framePath = join(root, 'frame.tga');
    const player = join(bundle, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    run(player, '--render-manifest', join(bundle, 'app.manifest.json'), '--output', framePath, '--backend', 'gpu');
    const frame = fs.readFileSync(framePath);
    const width = frame.readUInt16LE(12), height = frame.readUInt16LE(14);
    const stride = frame[16] / 8, start = 18 + frame[0];
    let leftRed = 0, rightGreen = 0, wrongSide = 0;
    for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) {
      const i = start + (y*width + x)*stride;
      if (stride === 4 && frame[i + 3] < 250) continue;
      const red = frame[i + 2] > 245 && frame[i + 1] < 10 && frame[i] < 10;
      const green = frame[i + 1] > 245 && frame[i + 2] < 10 && frame[i] < 10;
      if (red && x < width/2) leftRed++;
      else if (green && x > width/2) rightGreen++;
      else if (red || green) wrongSide++;
    }
    expect(leftRed).toBeGreaterThan(100);
    expect(rightGreen).toBeGreaterThan(100);
    expect(wrongSide).toBe(0);
  });
}, 60_000);

test.if(process.env.DOMIRO_GLTF_CARTOON_PACK_TEST === '1')('unlit glTF multiplies linear vertex color on painted surfaces only', () => {
  withDirectory(root => {
    const { doc, binary } = cartoonFixture();
    const offset = Math.ceil(binary.length / 4) * 4;
    const data = Buffer.concat([binary, Buffer.alloc(offset - binary.length), Buffer.alloc(16, 64)]);
    doc.buffers[0].byteLength = data.length;
    const view = doc.bufferViews.length;
    const color = doc.accessors.length;
    const painted = {
      ...doc, bufferViews: [...doc.bufferViews, {buffer: 0, byteOffset: offset, byteLength: 16}],
      accessors: [...doc.accessors, {bufferView: view, type: 'VEC4', count: 4, componentType: 5121, normalized: true}],
    };
    const first = painted.meshes[0].primitives[0];
    Object.assign(first, { attributes: { ...first.attributes, COLOR_0: color } });
    const file = join(root, 'painted.glb'), project = join(root, 'project'), frame = join(root, 'frame.tga');
    fs.writeFileSync(file, asGlb(painted, data));
    const cli = packCli();
    for (const args of [['import','gltf',file,project], ['scene','render','--project',project,'--output',frame]]) {
      const result = Bun.spawnSync([...cli, ...args], { timeout: 30_000 });
      if (result.exitCode !== 0) throw Error(result.stderr.toString());
    }
    const pixels = fs.readFileSync(frame);
    const width = pixels.readUInt16LE(12), height = pixels.readUInt16LE(14);
    const sample = (x: number) => {
      const start = 18 + pixels[0] + (width * Math.floor(height / 2) + Math.floor(x * width)) * 4;
      return [...pixels.subarray(start, start + 4)];
    };
    // OPAQUE ignores vertex alpha. Linear 64/255 maps to sRGB 137, not 64 or 255.
    expect(sample(.25)).toEqual([0, 0, 137, 255]);
    expect(sample(.75)).toEqual([0, 255, 0, 255]);
  });
}, 60_000);

test.if(process.env.DOMIRO_MATERIAL_PACK_TEST === '1')('independent build packages a GLB texture sampled by the native player without flipping V', () => {
  withDirectory(root => {
    const { doc, binary } = materialFixture();
    const input = join(root, 'colors.glb'), output = join(root, 'project'), bundle = join(root, 'bundle');
    fs.writeFileSync(input, asGlb({ ...doc, nodes: [{ mesh: 0, translation: [-.5, -.5, 0] }] }, binary));
    const run = (...argv: string[]) => {
      const { exitCode, stderr } = Bun.spawnSync(argv, { stdout: 'pipe', stderr: 'pipe' });
      if (exitCode !== 0) throw Error(stderr.toString());
    };
    const cli = packCli();
    run(...cli, 'import', 'gltf', input, output);
    fs.rmSync(input);
    run(...cli, 'build', '--project', output, '--output', bundle);
    const lightBundle = join(root, 'light-bundle');
    const materialPath = 'materials/material-0.material.json';
    const { baseTexture: lightmap } = readJson(output, materialPath);
    fs.writeFileSync(join(output, materialPath), JSON.stringify({ format: 'domiro.material/1', lightmap }));
    const { entryScene } = readJson(output, 'domiro.project.json').application;
    fs.writeFileSync(join(output, entryScene), JSON.stringify({ ...readJson(output, entryScene), lights: [] }));
    run(...cli, 'build', '--project', output, '--output', lightBundle);
    fs.rmSync(output, { recursive: true });
    function render(packageRoot: string, name: string) {
      const framePath = join(root, name);
      const player = join(packageRoot, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
      run(player, '--render-manifest', join(packageRoot, 'app.manifest.json'), '--output', framePath, '--backend', 'gpu');
      return fs.readFileSync(framePath);
    }
    const frame = render(bundle, 'base.tga');
    const bakedFrame = render(lightBundle, 'baked.tga');
    const width = frame.readUInt16LE(12), height = frame.readUInt16LE(14);
    expect([bakedFrame.readUInt16LE(12), bakedFrame.readUInt16LE(14)]).toEqual([width, height]);
    let loX = width, loY = height, hiX = -1, hiY = -1;
    for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) {
      if (frame[18 + (y*width + x)*4 + 3] !== 255) continue;
      loX = Math.min(loX, x); hiX = Math.max(hiX, x);
      loY = Math.min(loY, y); hiY = Math.max(hiY, y);
    }
    expect(hiX - loX).toBeGreaterThan(8);
    expect(hiY - loY).toBeGreaterThan(8);
    const pixel = (image: Buffer, u: number, v: number) => {
      const x = Math.round(loX + u * (hiX - loX)), y = Math.round(loY + v * (hiY - loY));
      const start = 18 + (y * width + x) * 4;
      return [...image.subarray(start, start + 4)];
    };
    const [topB, topG, topR, topA] = pixel(frame, .25, .25);
    const [bottomB, bottomG, bottomR, bottomA] = pixel(frame, .25, .75);
    expect(topR).toBeGreaterThan(Math.max(topB, topG) + 20);
    expect(bottomB).toBeGreaterThan(Math.max(bottomR, bottomG) + 20);
    expect([topA, bottomA]).toEqual([255, 255]);
    const [lightB, lightG, lightR, lightA] = pixel(bakedFrame, .25, .75);
    expect(lightG).toBeGreaterThan(Math.max(lightB, lightR) + 20);
    expect(lightA).toBe(255);
  });
}, 60_000);

test('keeps skinned surface UVs and materials in the correct rich pose ranges without adding the mesh-node transform', () => {
  withDirectory(root => {
    const { doc, binary } = texturedSkinFixture();
    const input = join(root, 'textured-skin.glb'), project = join(root, 'source');
    fs.writeFileSync(input, asGlb(doc, binary));
    importGltf(input, project);
    const inspected = inspectScene(project);
    const { files, manifest } = compileScenePackage(project);
    expect(manifest.deformation?.map(binding => [binding.instance, binding.triangleOffset, binding.triangleCount]))
      .toEqual([['node-0', 1, 1], ['node-0', 2, 1]]);
    const rows = String(files.get(manifest.renderScene!)).split('\n').filter(line => line.startsWith('triangle '));
    const corners = rows.map(row => row.split(' ').slice(1, 12).map(Number));
    expect(corners.map(row => row[0])).toEqual([0, 1, 2]);
    for (const [i, binding] of manifest.deformation!.entries()) {
      expect(binding.skinnedNormals).toBe(true);
      const first = corners[binding.triangleOffset];
      expect(first[1]).toBeCloseTo(-.9);
      expect(first[2]).toBeCloseTo(-.4);
      expect(first.slice(3)).toEqual([0, 0, 0, 0, i === 0 ? .25 : .75, .25, .25, .75]);
      const mesh = inspected.meshes.find(mesh => mesh.path === binding.mesh)!;
      const vertex = mesh.vertices.find(v => v.sourceVertexId === 'v-0')!;
      expect(vertex.normal).toEqual([1, 0, 0]);
      const pose = JSON.parse(String(files.get(binding.resource)));
      expect(pose.mesh.path).toBe(binding.mesh);
      expect(pose.mesh.vertices.find((v: {sourceVertexId: string}) => v.sourceVertexId === 'v-0')?.normal).toEqual([1, 0, 0]);
      expect(pose.restClip).toBe('rest');
    }
  });
});

test.if(process.env.DOMIRO_TEXTURED_SKIN_PACK_TEST === '1')('poses both textured surfaces from the independent deployed package', () => {
  withDirectory(root => {
    const { doc, binary } = texturedSkinFixture();
    const input = join(root, 'textured-skin.glb'), project = join(root, 'source'), bundle = join(root, 'bundle');
    fs.writeFileSync(input, asGlb(doc, binary));
    const run = (...argv: string[]) => {
      const { exitCode, stdout, stderr } = Bun.spawnSync(argv, { stdout: 'pipe', stderr: 'pipe', timeout: 30_000 });
      if (exitCode !== 0) throw Error(stderr.toString());
      return stdout.toString();
    };
    const cli = packCli();
    run(...cli, 'import', 'gltf', input, project);
    fs.rmSync(input);
    run(...cli, 'build', '--project', project, '--output', bundle);
    fs.rmSync(project, { recursive: true });
    const manifest = readJson(bundle, 'app.manifest.json');
    const poseTool = process.env.DOMIRO_POSE_TEST_BIN ?? join(import.meta.dir, '..', 'dist',
      process.platform === 'win32' ? 'domiro-pose.exe' : 'domiro-pose');
    for (const { resource } of manifest.deformation) {
      const args = [poseTool, '--asset', join(bundle, resource)];
      const cases = [
        { at: undefined, x: -.9, z: .1 },
        { at: '0.5', x: -.4, z: .2 },
        { at: '1', x: .1, z: .3 },
      ];
      for (const { at, x, z } of cases) {
        const sample = JSON.parse(run(...args, ...(at ? ['--clip', 'animation-0', '--time', at] : [])));
        const position = sample.positions[sample.sourceVertexIds.indexOf('v-0')];
        expect(position[0]).toBeCloseTo(x, 6);
        expect(position[1]).toBeCloseTo(-.4, 6);
        expect(position[2]).toBeCloseTo(z, 6);
      }
    }
  });
}, 40_000);
