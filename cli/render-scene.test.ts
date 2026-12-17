import { expect, test } from 'bun:test';
import fs from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { encodeMesh } from './mesh-codec';
import { compileScenePackage, validatePlayerCapabilities } from './app-pack';
import { inspectScene } from './assets';
import { compileRenderScene, type RenderCamera } from './render-scene';
import { compilePreview } from './preview-store';

const camera: RenderCamera = {projection: 'orthographic', eye: [0, 0, 4], target: [0, 0, 0], verticalSize: 3, near: 0.1, far: 10};
const instances = [
  { id: 'still', model: 'shape.model.json', transform: {scale: [2, 1, 1]} },
  { id: 'animated', model: 'shape.model.json', transform: {translation: [3, 0, 0]} },
];
const scene = {format: 'domiro.scene/1', instances, lights: [{id: 'sun', type: 'directional', direction: [0, 0, 2]}]};
const corners = [
  {vertex: 'a', uv: [0, 1], uv2: [0, 1], normal: [1, 0, 1]},
  {vertex: 'b', uv: [1, 1], uv2: [1, 1], normal: [1, 0, 1]},
  {vertex: 'c', uv: [1, 0], uv2: [1, 0], normal: [1, 0, 1]},
];
const mesh = {
  format: 'domiro.mesh/1',
  vertices: [{id: 'a', position: [-1, -1, 0]}, {id: 'b', position: [0, -1, 0]},
    {id: 'c', position: [0, 1, 0]}, {id: 'd', position: [-1, 1, 0]}],
  faces: [
    {id: 'base', corners, material: 'lit.material.json'},
    {id: 'seam', corners: [{...corners[0], uv2: [0.25, 1], normal: [0, 0, 1]},
      {...corners[2], normal: [0, 0, 1]}, {vertex: 'd', uv: [0, 0], uv2: [0, 0], normal: [0, 0, 1]}]},
  ],
};

function withScene(run: (root: string, put: (path: string, doc: unknown) => void) => void): void {
  const root = fs.mkdtempSync(join(tmpdir(), 'domiro-render-assets-'));
  try {
    const put = (path: string, doc: unknown) =>
      fs.writeFileSync(join(root, path), path.endsWith('.mesh') ? encodeMesh(doc) : JSON.stringify(doc));
    put('domiro.project.json', {format: 'domiro.project/1', application: {id: 'render.fields', entryScene: 'view.scene.json'}});
    put('view.scene.json', scene);
    put('shape.model.json', {format: 'domiro.model/1', meshes: ['shape.mesh']});
    put('shape.mesh', mesh);
    put('lit.material.json', {format: 'domiro.material/1', baseTexture: 'albedo.tga', lightmap: 'baked.tga', baseColorFactor: [1, 0.5, 0.25, 1]});
    // Top-left BGRA: base and lightmap intentionally have different bytes.
    const image = Buffer.alloc(22);
    image[2] = 2;
    image.writeUInt16LE(1, 12);
    image.writeUInt16LE(1, 14);
    image[16] = 32; image[17] = 0x28;
    image.set([40, 80, 230, 255], 18);
    fs.writeFileSync(join(root, 'albedo.tga'), image);
    image.set([188, 240, 255, 255], 18);
    fs.writeFileSync(join(root, 'baked.tga'), image);
    run(root, put);
  } finally { fs.rmSync(root, { recursive: true, force: true }); }
}

test('TGA RLE preserves literal alpha and breaks runs at 128 and the next row', () => {
  withScene(root => {
    const path = join(root, 'albedo.tga');
    const header = fs.readFileSync(path).subarray(0, 18);
    header.writeUInt16LE(131, 12);
    header.writeUInt16LE(2, 14);
    const row = Buffer.alloc(131 * 4, 255);
    row[3] = 0;
    row[7] = 91;
    fs.writeFileSync(path, Buffer.concat([header, row, row]));
    const packed = compileRenderScene(root, inspectScene(root))!.resources[0];
    const packets = Buffer.from([1, ...row.subarray(0, 8), 255, 255,255,255,255, 0, 255,255,255,255]);
    header[2] = 10;
    const expected = Buffer.concat([header, packets, packets]);
    expect(Buffer.from(packed.content)).toEqual(expected);
    fs.writeFileSync(path, expected);
    expect(compileRenderScene(root, inspectScene(root))!.resources[0].path).toBe(packed.path);
    for (const bad of [expected.subarray(0, -1), expected.subarray(0, 18),
      Buffer.concat([header, packets.subarray(0, -5), Buffer.from([129, 0,0,0,0])])]) {
      fs.writeFileSync(path, bad);
      expect(() => compileRenderScene(root, inspectScene(root))).toThrow();
    }
  });
});

test('retains UV2 and normal seams and preserves triangle offsets across static and deformed occurrences', () => {
  withScene(root => {
    const inspection = inspectScene(root);
    const [compiled] = inspection.meshes;
    const a = compiled.vertices.filter(v => v.sourceVertexId === 'a');
    expect(a.map(v => v.uv2)).toEqual([[0, 1], [0.25, 1]]);
    expect(a[0].normal?.[0]).toBeCloseTo(Math.SQRT1_2, 12);
    expect(a[1].normal).toEqual([0, 0, 1]);
    const result = compileRenderScene(root, inspection, [{instance: 'animated', mesh: compiled.path}], camera)!;
    const lines = result.content.split('\n');
    const rows = lines.filter(line => line.startsWith('triangle ')).map(line => line.split(' ').slice(1).map(Number));
    expect(rows.map(row => row[0])).toEqual([1, 0, 1, 0]);
    expect(rows.map(row => row.slice(1, 4))).toEqual([[-2, -1, 0], [-2, -1, 0], [2, -1, 0], [2, -1, 0]]);
    expect(rows[0][4]).toBeCloseTo(1 / Math.sqrt(5), 9);
    expect(rows[0][6]).toBeCloseTo(2 / Math.sqrt(5), 9);
    expect(rows[1].slice(9, 11)).toEqual([0.25, 1]);
    for (const row of rows.slice(2)) for (const i of [4, 14, 24]) expect(row.slice(i, i+3)).toEqual([0, 0, 0]);
    expect(lines.filter(line => line.startsWith('texture '))).toEqual(result.resources.map(resource => `texture ${resource.path}`));
    expect(lines).toContain('material opaque 1 0.5 0.25 1 0 1');
  });
});

test('rejects incomplete lightmap UVs, mixed normals, invalid light direction and unsupported texture encodings', () => {
  withScene((root, put) => {
    put('shape.mesh', {...mesh, faces: [{...mesh.faces[0], corners: corners.map(({uv2, ...corner}) => corner)}]});
    expect(() => inspectScene(root)).toThrow(/lightmapped face requires uv2/);
    put('shape.mesh', {...mesh, faces: [{...mesh.faces[0], corners: [{...corners[0], normal: undefined}, ...corners.slice(1)]}]});
    expect(() => inspectScene(root)).toThrow(/normal must be authored on all corners/);
    put('shape.mesh', mesh);
    put('view.scene.json', {...scene, lights: [{...scene.lights[0], direction: [0, 0, 0]}]});
    expect(() => inspectScene(root)).toThrow(/nonzero finite direction/);
    put('view.scene.json', scene);
    const malformed = fs.readFileSync(join(root, 'baked.tga'));
    malformed[17] = 0x24;
    fs.writeFileSync(join(root, 'baked.tga'), malformed);
    expect(() => compileRenderScene(root, inspectScene(root))).toThrow();
  });
});

test('uses scene v2 only for multiple lights and rejects duplicate IDs or a ninth light', () => {
  withScene((root, put) => {
    const lights = Array.from({length: 8}, (_, i) => ({
      id: `light-${i}`, type: 'directional', direction: [0, 0, i + 1], intensity: i,
    }));
    for (const count of [undefined, 0, 1, 2, 8]) {
      put('view.scene.json', {...scene, lights: count === undefined ? undefined : lights.slice(0, count)});
      const inspected = inspectScene(root);
      if (count !== undefined) expect(inspected.lights?.map(light => light.id)).toEqual(lights.slice(0, count).map(light => light.id));
      const [header, ...records] = compileRenderScene(root, inspected)!.content.split('\n');
      expect(header).toBe(`DOMIRO_SCENE ${(count ?? 0) > 1 ? 2 : 1}`);
      expect(records.filter(line => line.startsWith('light '))).toEqual(
        count === undefined ? [] : count === 0 ? ['light 0 1 0 1 1 1 0'] :
          lights.slice(0, count).map(light => `light 0 0 1 1 1 1 ${light.intensity}`),
      );
    }
    put('view.scene.json', {...scene, lights: [lights[0], {...lights[1], id: lights[0].id}]});
    expect(() => inspectScene(root)).toThrow(/lights\[1\]\.id: duplicate light ID/);
    put('view.scene.json', {...scene, lights: [...lights, {...lights[0], id: 'ninth'}]});
    expect(() => inspectScene(root)).toThrow();
  });
});

test('directional angular diameter is optional, bounded, and extends only authored light rows', () => {
  withScene((root, put) => {
    const light = {id: 'sun', type: 'directional', direction: [0, 0, -1]};
    const legacy = {...light, id: 'legacy'};
    for (const diameter of [0, 0.5, 90]) {
      put('view.scene.json', {...scene, lights: [{...light, angularDiameterDegrees: diameter}, legacy]});
      const inspected = inspectScene(root);
      expect(inspected.lights?.map(row => 'angularDiameterDegrees' in row ? row.angularDiameterDegrees : undefined)).toEqual([diameter, undefined]);
      const [header, ...records] = compileRenderScene(root, inspected)!.content.split('\n');
      expect(header).toBe('DOMIRO_SCENE 9');
      expect(records.filter(line => line.startsWith('light '))).toEqual([
        `light 0 0 -1 1 1 1 1 SIZE ${diameter}`, 'light 0 0 -1 1 1 1 1',
      ]);
    }
    for (const invalid of [-0.01, 90.000001, '20', null]) {
      put('view.scene.json', {...scene, lights: [{...light, angularDiameterDegrees: invalid}]});
      expect(() => inspectScene(root)).toThrow(/lights\[0\]\.angularDiameterDegrees: expected a finite angular diameter in \[0,90\]/);
    }
  });
});

test('rejects fields outside the light kind and nonzero values lost by float transport', () => {
  withScene((root, put) => {
    for (const [light, diagnostic] of [
      [{id:'omni',type:'omni',position:[0,0,0],direction:[0,0,1]},/unsupported omni field "direction"/],
      [{id:'sun',type:'directional',direction:[0,0,1],position:[0,0,0]},/unsupported directional field "position"/],
      [{id:'omni',type:'omni',position:[1e-100,0,0]},/position\[0\].*binary32/],
      [{id:'omni',type:'omni',position:[0,0,0],intensity:1e-100},/intensity.*binary32/],
      [{id:'spot',type:'spot',position:[0,0,0],direction:[0,0,1],spotAttenuation:1e-40},/finite reciprocal/],
    ] as const) {
      put('view.scene.json', {...scene, lights:[light]});
      expect(()=>compileRenderScene(root,inspectScene(root))).toThrow(diagnostic);
    }
  });
});

test('baseSampler selects scene v5 without duplicating texels and composes with other material extensions', () => {
  withScene((root, put) => {
    const plain = {format: 'domiro.material/1', baseTexture: 'albedo.tga', lightmap: 'baked.tga'};
    const baseSampler = {wrapS: 'repeat', wrapT: 'mirroredRepeat', minFilter: 'nearestMipmapNearest', magFilter: 'linear'};
    put('lit.material.json', plain);
    const legacy = compileRenderScene(root, inspectScene(root))!;
    put('shape.mesh', {...mesh, faces: [mesh.faces[0], {...mesh.faces[1], material: 'alternate.material.json'}]});
    // The two materials refer to the same bytes, but filtering and wrapping are not properties of the asset.
    put('alternate.material.json', {...plain, baseSampler: {...baseSampler, wrapS: 'clampToEdge', magFilter: 'nearest'}});
    put('lit.material.json', {...plain, baseSampler, toonRamp: [{threshold: -1, color: [1, 1, 1]}],
      fragment: {nodes: [{id: 'rgb', op: 'baseColor'}], output: 'rgb'}, toonOutline: {thickness: .125, color: [0, 0, 0]}});
    const compiled = compileRenderScene(root, inspectScene(root))!;
    const lines = compiled.content.split('\n');
    expect(lines[0]).toBe('DOMIRO_SCENE 5');
    expect(lines).toContain('material opaque 1 1 1 1 -1 -1');
    expect(lines).toContain('material opaque 1 1 1 1 0 1 BASE_SAMPLER clampToEdge mirroredRepeat nearestMipmapNearest nearest');
    expect(lines).toContain('material opaque 1 1 1 1 0 1 toon 1 -1 1 1 1 frag 1 baseColor outline 0.125 0 0 0 BASE_SAMPLER repeat mirroredRepeat nearestMipmapNearest linear');
    expect(compiled.resources).toEqual(legacy.resources);
    put('shape.mesh', mesh);
    put('lit.material.json', plain);
    expect(compileRenderScene(root, inspectScene(root))!.content).toBe(legacy.content);
  });
});

test('baseSampler requires a base texture and a complete, known sampler tuple', () => {
  withScene((root, put) => {
    const plain = {format: 'domiro.material/1', baseTexture: 'albedo.tga'};
    const baseSampler = {wrapS: 'repeat', wrapT: 'mirroredRepeat', minFilter: 'nearestMipmapNearest', magFilter: 'linear'};
    for (const [invalid, field] of [
      [null, 'baseSampler'], [[], 'baseSampler'], [false, 'baseSampler'],
      [{...baseSampler, wrapS: 'mirror'}, 'wrapS'],
      [{...baseSampler, wrapT: 33071}, 'wrapT'],
      [{...baseSampler, minFilter: undefined}, 'minFilter'],
      [{...baseSampler, magFilter: 'linearMipmapLinear'}, 'magFilter'],
      [{...baseSampler, wrapR: 'repeat'}, 'wrapR'],
    ] as const) {
      put('lit.material.json', {...plain, baseSampler: invalid});
      expect(() => inspectScene(root)).toThrow(new RegExp(`baseSampler.*${field === 'baseSampler' ? 'object' : field}`));
    }
    put('lit.material.json', {...plain, baseTexture: undefined, baseSampler});
    expect(() => inspectScene(root)).toThrow(/baseSampler: requires a baseTexture/);
  });
});

test('publishes static normal maps at the matching texture slot and preserves v9 camera exposure in v10', () => {
  withScene((root, put) => {
    const plain = {format: 'domiro.material/1', baseTexture: 'albedo.tga'};
    put('view.scene.json', {...scene, lights: undefined});
    const view = {...camera, exposure: 1.25};
    put('lit.material.json', plain);
    const legacy = compileRenderScene(root, inspectScene(root), [], view)!;
    expect(legacy.content).toStartWith('DOMIRO_SCENE 9\n');
    put('lit.material.json', {...plain, normalTexture: 'baked.tga', normalScale: .5,
      anisotropy: -.75, anisotropyFlow: [0, -2], roughness: .25, clearcoat: .75, clearcoatRoughness: .125});
    const packed = compileRenderScene(root, inspectScene(root), [], view)!;
    const lines = packed.content.split('\n');
    expect(lines[0]).toBe('DOMIRO_SCENE 10');
    expect(lines).toContain('camera_exposure 1.25');
    expect(lines).toContain('material opaque 1 1 1 1 0 -1 SURFACE 1 0.5 -0.75 0 -2 0.25 0.75 0.125');
    const normal = lines.filter(line => line.startsWith('texture '))[1].slice('texture '.length);
    expect(packed.resources.find(asset => asset.path === normal)?.content).toEqual(fs.readFileSync(join(root, 'baked.tga')));
    put('lit.material.json', plain);
    expect(compileRenderScene(root, inspectScene(root), [], view)).toEqual(legacy);
  });
});

test('validates surface authoring before compiling shaders and rejects invalid TGA normal maps', () => {
  withScene((root, put) => {
    const plain = {format: 'domiro.material/1'};
    for (const fields of [
      {normalScale: 1}, {normalTexture: 'baked.tga', normalScale: -1}, {anisotropy: 2},
      {anisotropyFlow: [0, 0]}, {anisotropyFlow: [1e40, 0]}, {roughness: -1},
      {clearcoat: 2}, {clearcoatRoughness: -1},
    ]) {
      put('lit.material.json', {...plain, ...fields});
      expect(() => inspectScene(root)).toThrow(/normalScale|anisotropy|roughness|clearcoat/);
    }
    put('lit.material.json', {...plain, shader: 'missing.gdshader', clearcoat: 0});
    expect(() => inspectScene(root)).toThrow(/clearcoat cannot be combined with a Godot shader/);
    put('lit.material.json', {...plain, normalTexture: 'baked.tga'});
    fs.writeFileSync(join(root, 'baked.tga'), Buffer.alloc(22));
    expect(() => compileRenderScene(root, inspectScene(root))).toThrow();
  });
});

test('bounds toon band data and keeps uncustomized material records byte-identical in v1 and v2', () => {
  withScene((root, put) => {
    const material = {format: 'domiro.material/1'};
    const band = {threshold: -1, color: [0, 0.5, 1]};
    for (const toonRamp of [
      [], Array.from({length: 9}, (_, i) => ({...band, threshold: -1 + i / 4})),
      [{...band, threshold: 0}], [band, {...band, threshold: -1 + 1e-12}],
      [band, {...band, threshold: 0.5}, {...band, threshold: 0.4}],
      [band, {...band, threshold: 1.1}], [{...band, color: [0, 1, 2]}], [{...band, color: [0, 1]}],
      [{...band, threshold: '-1'}], [{...band, shader: 'discard'}],
    ]) {
      put('lit.material.json', {...material, toonRamp});
      expect(() => inspectScene(root)).toThrow(/toonRamp/);
    }
    put('lit.material.json', material);
    for (const count of [1, 2]) {
      const lights = Array.from({length: count}, (_, i) => ({...scene.lights[0], id: `light-${i}`}));
      put('view.scene.json', {...scene, lights});
      const legacy = compileRenderScene(root, inspectScene(root))!.content;
      expect(legacy.split('\n').filter(line => line.startsWith('material '))).toEqual([
        'material opaque 1 1 1 1 -1 -1', 'material opaque 1 1 1 1 -1 -1',
      ]);
      expect(legacy.startsWith(`DOMIRO_SCENE ${count}\n`)).toBe(true);
      put('lit.material.json', {...material, toonRamp: [band, {...band, threshold: 1}]});
      const custom = compileRenderScene(root, inspectScene(root))!.content;
      expect(custom).toBe(legacy.replace(`DOMIRO_SCENE ${count}\n`, 'DOMIRO_SCENE 3\n')
        .replace('-1 -1\nmaterial opaque 1 1 1 1 -1 -1\n', '-1 -1\nmaterial opaque 1 1 1 1 -1 -1 toon 2 -1 0 0.5 1 1 0 0.5 1\n'));
      put('lit.material.json', material);
      expect(compileRenderScene(root, inspectScene(root))!.content).toBe(legacy);
    }
  });
});

test('lowers typed fragment operands and an explicit non-last output without changing the v1–v3 scene records', () => {
  withScene((root, put) => {
    const nodes = [
      {id: 'unused', op: 'normal'},
      {id: 'base', op: 'baseColor'},
      {id: 'direct', op: 'directLight'},
      {id: 'baked', op: 'bakedLight'},
      {id: 'sum', op: 'add', a: 'direct', b: 'baked'},
      {id: 'lit', op: 'mul', a: 'base', b: 'sum'},
      {id: 'factor', op: 'constant', value: [0, 0.5, 1]},
      {id: 'mixed', op: 'mix', a: 'base', b: 'lit', t: 'factor'},
      {id: 'rgb', op: 'clamp', a: 'mixed'},
      {id: 'ignored', op: 'normal'},
    ];
    for (const version of [1, 2, 3]) {
      const lights = [...scene.lights, ...(version >= 2 ? [{...scene.lights[0], id: 'other'}] : [])];
      put('view.scene.json', {...scene, lights});
      const material = {format: 'domiro.material/1', ...(version === 3 && {toonRamp: [{threshold: -1, color: [1, 1, 1]}]})};
      put('lit.material.json', material);
      const plain = compileRenderScene(root, inspectScene(root))!.content;
      expect(plain).toStartWith(`DOMIRO_SCENE ${version}\n`);
      put('lit.material.json', {...material, fragment: {nodes, output: 'rgb'}});
      const custom = compileRenderScene(root, inspectScene(root))!.content;
      const suffix = ' frag 8 baseColor directLight bakedLight add 1 2 mul 0 3 constant 0.00000000 0.500000000 1.00000000 mix 0 4 5 clamp 6';
      expect(custom.replace('DOMIRO_SCENE 4\n', `DOMIRO_SCENE ${version}\n`).replace(suffix, '')).toBe(plain);
      expect(custom).toContain(`${suffix}\n`);
    }
  });
});

test('rejects invalid fragment authoring with material, node and operand diagnostics', () => {
  withScene((root, put) => {
    const base = {id: 'base', op: 'baseColor'};
    const cases: [unknown, RegExp][] = [
      ['void main(){}', /fragment: expected an object/],
      [{nodes: [], output: 'base'}, /fragment\.nodes: expected 1–16/],
      [{nodes: Array.from({length: 17}, () => base), output: 'base'}, /fragment\.nodes: expected 1–16/],
      [{nodes: [base, base], output: 'base'}, /nodes\[1\]\.id: duplicate/],
      [{nodes: [base, {id: 'x', op: 'load'}], output: 'base'}, /nodes\[1\] \(x\)\.op/],
      [{nodes: [base, {id: 'x', op: 'normal', source: './raw.glsl'}], output: 'base'}, /nodes\[1\] \(x\)\.source/],
      [{nodes: [{id: 'first', op: 'mul', a: 'base', b: 'base'}, base], output: 'first'}, /nodes\[0\] \(first\)\.a: expected an earlier/],
      [{nodes: [base, {id: 'x', op: 'mix', a: 'base', b: 'base', t: 0.5}], output: 'x'}, /nodes\[1\] \(x\)\.t/],
      [{nodes: [{id: 'x', op: 'constant', value: [0, 0, 2]}], output: 'x'}, /nodes\[0\] \(x\)\.value/],
      [{nodes: [base], output: 'missing'}, /fragment\.output/],
    ];
    for (const [fragment, diagnostic] of cases) {
      put('lit.material.json', {format: 'domiro.material/1', fragment});
      const message = new RegExp(`lit\\.material\\.json: ${diagnostic.source.startsWith('fragment') ? '' : 'fragment\\.'}${diagnostic.source}`);
      expect(() => inspectScene(root)).toThrow(message);
    }
  });
});

const gpu = process.env.DOMIRO_GPU_TEST_BIN;

function readFrame(root: string, name: string): (x?: number, y?: number) => [number, number, number, number] {
  const output = compileRenderScene(root, inspectScene(root), [], camera)!;
  fs.writeFileSync(join(root, output.path), output.content);
  for (const resource of output.resources) fs.writeFileSync(join(root, resource.path), resource.content);
  const file = join(root, `${name}.tga`);
  const command = Bun.spawnSync([gpu!, '--gpu', '--allow-software-gl', '--scene', join(root, output.path), file, '64', '64']);
  if (command.exitCode !== 0) throw Error(command.stderr.toString());
  const frame = fs.readFileSync(file);
  expect(frame.readUInt16LE(12)).toBe(64);
  expect(frame.readUInt16LE(14)).toBe(64);
  return (x = 21, y = 42) => {
    const row = frame[17] & 0x20 ? y : 63 - y;
    const pixel = 18 + (row * 64 + x) * 4;
    return [frame[pixel + 2], frame[pixel + 1], frame[pixel], frame[pixel + 3]];
  };
}

test.if(Boolean(gpu))('native GPU reads zero, one, two differently directed lights, and the eighth light', () => {
  withScene((root, put) => {
    put('shape.mesh', {...mesh, faces: [{id: 'base', corners: corners.map(corner => ({...corner, normal: [0, 0, 1]}))}]});
    const red = {id: 'red', type: 'directional', direction: [0, 0, 1], color: [1, 0, 0], intensity: 0.5};
    const blue = {...red, id: 'blue', direction: [0, 0, -1], color: [0, 0, 1]};
    const green = {...red, id: 'green', color: [0, 1, 0]};
    const disabled = Array.from({length: 5}, (_, i) => ({...green, id: `off-${i}`, intensity: 0}));
    const samples = [[], [red], [red, blue], [red, blue, ...disabled, green],
      [{...red, direction: blue.direction}, {...blue, direction: red.direction}]];
    const [dark, single, pair, eight, reversed] = samples.map((lights, i) => {
      put('view.scene.json', {...scene, lights});
      return readFrame(root, `lights-${i}`)();
    });
    expect(dark).toEqual([0, 0, 0, 255]);
    expect(single).toEqual([pair[0], 0, 0, 255]);
    expect(pair[0]).toBeGreaterThan(pair[2] + 20);
    expect(pair[2]).toBeGreaterThan(20);
    expect(reversed).toEqual([pair[2], 0, pair[0], 255]);
    expect(eight).toEqual([pair[0], pair[0], pair[2], 255]);
  });
});

test.if(Boolean(gpu))('native GPU samples distinct baked light by the independent UV2 channel', () => {
  withScene((root, put) => {
    const baked = Buffer.concat([fs.readFileSync(join(root, 'baked.tga')), Buffer.from([0, 0, 0, 255])]);
    baked.writeUInt16LE(2, 12);
    fs.writeFileSync(join(root, 'baked.tga'), baked);
    put('view.scene.json', {...scene, lights: []});
    function render(u: number): number {
      put('shape.mesh', {...mesh, faces: [{...mesh.faces[0], corners: corners.map(corner => ({...corner, uv2: [u, 0.5]}))}]});
      const [red, , , alpha] = readFrame(root, `frame-${u}`)();
      expect(alpha).toBe(255);
      return red;
    }
    expect(render(0.25)).toBeGreaterThan(render(0.75) + 50);
  });
});

test.if(Boolean(gpu))('editing one authored toon threshold changes only its face material in native GPU readback', () => {
  withScene((root, put) => {
    put('view.scene.json', {...scene, instances: [{id: 'model', model: 'shape.model.json'}],
      lights: [{...scene.lights[0], direction: [0.8, 0, 0.6]}]});
    const positions = [[-1.25, -0.75, 0], [-0.25, -0.75, 0], [-0.75, 0.75, 0]];
    const sides = ['left', 'right'];
    put('shape.mesh', {format: 'domiro.mesh/1',
      vertices: sides.flatMap((side, i) => positions.map(([x, y, z], j) => ({id: `${side}-${j}`, position: [x + 1.5*i, y, z]}))),
      faces: sides.map(side => ({id: side, material: `${side}.material.json`,
        corners: corners.map((corner, j) => ({...corner, vertex: `${side}-${j}`, normal: [0, 0, 1]}))})),
    });
    const shadow = {threshold: -1, color: [0.05, 0.05, 0.6]};
    const highlight = {threshold: 0.5, color: [0.9, 0.1, 0.1]};
    const material = {format: 'domiro.material/1', toonRamp: [shadow, highlight]};
    put('left.material.json', material);
    put('right.material.json', material);
    const before = readFrame(root, 'toon-before');
    put('left.material.json', {...material, toonRamp: [shadow, {...highlight, threshold: 0.75}]});
    const after = readFrame(root, 'toon-after');
    expect(before(16, 32)).toEqual(before(48, 32));
    expect(after(48, 32)).toEqual(before(48, 32));
    const [beforeR, , beforeB, beforeA] = before(16, 32);
    const [afterR, , afterB, afterA] = after(16, 32);
    expect(beforeR - beforeB).toBeGreaterThan(40);
    expect(afterB - afterR).toBeGreaterThan(40);
    expect([beforeA, afterA]).toEqual([255, 255]);
  });
});

test.if(Boolean(gpu))('renders staged, source-free emissive and lit fragment packages with the same alpha', () => {
  withScene((root, put) => {
    const stage = fs.mkdtempSync(join(tmpdir(), 'domiro-fragment-stage-'));
    try {
      const marker = JSON.parse(fs.readFileSync(join(root, 'domiro.project.json'), 'utf8'));
      put('domiro.project.json', {...marker, camera: {...camera, up: [0, 1, 0]}});
      put('view.scene.json', {...scene, lights: []});
      put('shape.mesh', {...mesh, faces: [mesh.faces[0]]});
      const variants = [
        {nodes: [{id: 'glow', op: 'constant', value: [1, 0.25, 0]}], output: 'glow'},
        {nodes: [{id: 'base', op: 'baseColor'}, {id: 'direct', op: 'directLight'},
          {id: 'lit', op: 'mul', a: 'base', b: 'direct'}], output: 'lit'},
      ];
      const staged = variants.map(fragment => {
        put('lit.material.json', {format: 'domiro.material/1', alphaMode: 'blend', baseColorFactor: [1, 1, 1, 0.5], fragment});
        const compiled = compileScenePackage(root);
        return compilePreview(root, stage, undefined, compiled);
      });
      fs.rmSync(root, {recursive: true});
      expect(staged[0].revision).not.toBe(staged[1].revision);
      const pixels = staged.map(({directory}, i) => {
        const out = join(stage, `variant-${i}.tga`);
        const result = Bun.spawnSync([gpu!, '--gpu', '--scene', join(directory, 'scene.render'), out, '64', '64']);
        if (result.exitCode !== 0) throw Error(result.stderr.toString());
        const frame = fs.readFileSync(out);
        const row = frame[17] & 0x20 ? 42 : 21;
        const pixel = 18 + (row * 64 + 21) * 4;
        return [...frame.subarray(pixel, pixel + 4)];
      });
      const [[blue, green, red, alpha], lit] = pixels;
      expect(red).toBeGreaterThan(green + 20);
      expect(green).toBeGreaterThan(blue + 20);
      expect(alpha).toBeGreaterThanOrEqual(127);
      expect(alpha).toBeLessThanOrEqual(128);
      expect(lit).toEqual([0, 0, 0, alpha]);
    } finally {
      fs.rmSync(stage, {recursive: true, force: true});
    }
  });
});

test('toon outline is opt-in, opaque-only, and raises the wire/capability without changing triangle records', () => {
  withScene((root, put) => {
    const material = {format: 'domiro.material/1',
      fragment: {nodes: [{id: 'c', op: 'constant', value: [0, 1, 0]}], output: 'c'}};
    const outline = {thickness: 0.125, color: [0, 0.5, 1]};
    put('lit.material.json', material);
    const before = compileScenePackage(root);
    expect(before.manifest).not.toHaveProperty('materialOutline');
    put('lit.material.json', {...material, toonOutline: outline});
    const after = compileScenePackage(root);
    expect(after.manifest.materialOutline).toBe(true);
    expect(after.files.get('scene.tri')).toEqual(before.files.get('scene.tri'));
    const plain = before.files.get('scene.render') as string;
    expect(after.files.get('scene.render')).toBe(plain.replace('DOMIRO_SCENE 4', 'DOMIRO_SCENE 5')
      .replace('frag 1 constant 0.00000000 1.00000000 0.00000000\n',
        'frag 1 constant 0.00000000 1.00000000 0.00000000 outline 0.125 0 0.5 1\n'));
    const legacy = {format: 'domiro.player-check/1', renderScene: 1};
    expect(() => validatePlayerCapabilities(JSON.stringify(legacy), after.manifest, 'test player')).toThrow(/packaged toon outlines/);
    validatePlayerCapabilities(JSON.stringify({...legacy, materialOutline: 1}), after.manifest, 'test player');
    for (const toonOutline of [
      null, true, {}, {...outline, thickness: 0}, {...outline, thickness: 1e-50},
      {...outline, thickness: 1.01}, {...outline, thickness: '0.125'}, {...outline, color: [1, 0, 2]},
      {...outline, color: [1, 0]}, {...outline, alpha: 0.5},
    ]) {
      put('lit.material.json', {...material, toonOutline});
      expect(() => inspectScene(root)).toThrow(/toonOutline/);
    }
    put('lit.material.json', {...material, alphaMode: 'blend', toonOutline: outline});
    expect(() => inspectScene(root)).toThrow(/toonOutline: requires an opaque material/);
  });
});

test('only MASK raises the scene version and stale-player gate; cutoff never changes scene topology', () => {
  withScene((root, put) => {
    const material = {format: 'domiro.material/1', baseTexture: 'albedo.tga', baseColorFactor: [1, 1, 1, .5]};
    put('lit.material.json', material);
    const plain = compileScenePackage(root);
    put('lit.material.json', {...material, alphaMode: 'mask'});
    const masked = compileScenePackage(root);
    expect(masked.files.get('scene.tri')).toEqual(plain.files.get('scene.tri'));
    expect(masked.files.get('scene.render')).toBe((plain.files.get('scene.render') as string)
      .replace('DOMIRO_SCENE 1', 'DOMIRO_SCENE 6')
      .replace('material opaque 1 1 1 0.5 0 -1', 'material mask 1 1 1 0.5 0 -1 MASK 0.5'));
    const legacy = {format: 'domiro.player-check/1', renderScene: 1};
    validatePlayerCapabilities(JSON.stringify(legacy), plain.manifest, 'stale.exe');
    for (const materialMask of [undefined, true, 2]) {
      expect(() => validatePlayerCapabilities(JSON.stringify({...legacy, materialMask}), masked.manifest, 'stale.exe'))
        .toThrow(/packaged MASK cutouts/);
    }
    validatePlayerCapabilities(JSON.stringify({...legacy, materialMask: 1}), masked.manifest, 'current.exe');
    for (const invalid of [
      {alphaCutoff: .5}, {alphaMode: 'opaque', alphaCutoff: .5}, {alphaMode: 'blend', alphaCutoff: .5},
      ...[-.01, '0.5', null, 1e100].map(alphaCutoff => ({alphaMode: 'mask', alphaCutoff})),
    ]) {
      put('lit.material.json', {...material, ...invalid});
      expect(() => inspectScene(root)).toThrow(/alphaCutoff/);
    }
    put('lit.material.json', {...material, alphaMode: 'mask', toonOutline: {thickness: .125, color: [0, 0, 0]}});
    expect(() => inspectScene(root)).toThrow(/toonOutline: requires an opaque material/);
  });
});

test('interior ink selects authored seams and creases on opaque materials only', () => {
  withScene((root, put) => {
    const material = {format: 'domiro.material/1', toonOutline: {thickness: .125, color: [0, 0, 0]}};
    const style = {widthPx: 4, color: [1, 0, .25], materialBoundary: true};
    put('lit.material.json', material);
    const plain = compileScenePackage(root);
    expect(plain.manifest).not.toHaveProperty('materialInteriorInk');
    put('lit.material.json', {...material, toonInteriorInk: style});
    const compiled = compileScenePackage(root);
    expect(compiled.files.get('scene.render')).toBe((plain.files.get('scene.render') as string)
      .replace('DOMIRO_SCENE 5', 'DOMIRO_SCENE 6').replace('outline 0.125 0 0 0\n', 'outline 0.125 0 0 0 INK 4 1 0 0.25 0 1\n'));
    expect(compiled.files.get('scene.tri')).toEqual(plain.files.get('scene.tri'));
    const legacy = {format: 'domiro.player-check/1', renderScene: 1, materialOutline: 1};
    expect(() => validatePlayerCapabilities(JSON.stringify(legacy), compiled.manifest, 'old.exe')).toThrow(/packaged toon interior ink/);
    validatePlayerCapabilities(JSON.stringify({...legacy, materialInteriorInk: 1}), compiled.manifest, 'current.exe');
    put('lit.material.json', {...material, toonInteriorInk: {widthPx: 4, color: [1, 0, .25], creaseDegrees: 35}});
    expect(compileScenePackage(root).files.get('scene.render')).toContain(' INK 4 1 0 0.25 35 0\n');
    for (const toonInteriorInk of [
      null, {}, {...style, widthPx: 0}, {...style, widthPx: 16.01}, {...style, creaseDegrees: 0},
      {...style, creaseDegrees: 180}, {...style, materialBoundary: 'yes'}, {...style, materialBoundary: false},
      {...style, color: [1, 0, 2]}, {...style, thickness: 1},
    ]) {
      put('lit.material.json', {...material, toonInteriorInk});
      expect(() => inspectScene(root)).toThrow(/toonInteriorInk/);
    }
    for (const alphaMode of ['mask', 'blend']) {
      put('lit.material.json', {format: material.format, alphaMode, toonInteriorInk: style});
      expect(() => inspectScene(root)).toThrow(/toonInteriorInk: requires an opaque material/);
    }
  });
});
