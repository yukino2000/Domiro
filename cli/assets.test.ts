import { expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { decodeMesh, encodeMesh } from './mesh-codec';
import { inspectScene, transformPosition } from './assets';
import { initProject } from './init';
import { splitEdge, type Corner, type Mesh } from './mesh-edit';

const marker = 'domiro.project.json';
const scene = 'scenes/entry.scene.json';
const model = 'models/desk.model.json';
const mesh = 'meshes/desk.mesh';
const project = {format: 'domiro.project/1', application: {id: 'test.desk', entryScene: scene}};
const sceneDoc = {format: 'domiro.scene/1', instances: [{id: 'desk-01', model}]};
const modelDoc = {format: 'domiro.model/1', meshes: [mesh]};
const triangle: Mesh = {
  format: 'domiro.mesh/1',
  vertices: [
    {id: 'a', position: [0, 0, 0]}, {id: 'b', position: [1, 0, 0]}, {id: 'c', position: [0, 1, 0]},
  ],
  faces: [{id: 'front', corners: [
    {vertex: 'a', uv: [0, 0]}, {vertex: 'b', uv: [1, 0]}, {vertex: 'c', uv: [0, 1]},
  ]}],
};

type Fixture = {base: string; root: string; put: (path: string, value: unknown) => void};
function withProject(run: (fixture: Fixture) => void): void {
  const base = mkdtempSync(join(tmpdir(), 'domiro-assets-'));
  const root = join(base, 'project');
  function put(path: string, value: unknown): void {
    const file = join(root, path);
    mkdirSync(dirname(file), {recursive: true});
    writeFileSync(file, path.endsWith('.mesh') ? encodeMesh(value) : JSON.stringify(value));
  }
  try {
    put(marker, project);
    put(scene, sceneDoc);
    put(model, modelDoc);
    put(mesh, triangle);
    run({base, root, put});
  } finally {
    rmSync(base, {recursive: true, force: true});
  }
}

test('hierarchy composes child-first local TRS without changing shared mesh or authored order', () => {
  withProject(({root, put}) => {
    const q = Math.SQRT1_2;
    put(scene, {...sceneDoc, instances: [
      {id:'leaf', model, parent:'mid', transform:{translation:[0, 1, 0]}},
      {id:'other', model},
      {id:'mid', model, parent:'root', transform:{translation:[1, 0, 0]}},
      {id:'root', model, transform:{rotation:[0, 0, q, q], scale:[2, 3, 1], translation:[4, 5, 6]}},
    ]});
    const result = inspectScene(root);
    expect(result.instances.map(({id, parent}) => [id, parent])).toEqual([
      ['leaf','mid'], ['other',undefined], ['mid','root'], ['root',undefined],
    ]);
    const leaf = result.instances[0]!;
    const closePosition = (actual: number[], expected: number[]) =>
      expected.forEach((value, i) => expect(actual[i]).toBeCloseTo(value, 10));
    closePosition(transformPosition(leaf.transform, [0, 0, 0]), [1, 7, 6]);
    closePosition(transformPosition(leaf.transform, [1, 0, 0]), [1, 9, 6]);
    expect(transformPosition(leaf.localTransform!, [0, 0, 0])).toEqual([0, 1, 0]);
    expect(result.meshes.map(m => m.vertices.map(v => v.position))).toEqual([triangle.vertices.map(v => v.position)]);
  });
});

test('hierarchy rejects invalid references, cycles, depth and overflowing composed transforms', () => {
  withProject(({root, put}) => {
    const row = (id: string, parent?: string, scale?: number[]) =>
      ({id, model, ...(parent === undefined ? {} : {parent}), ...(scale ? {transform:{scale}} : {})});
    for (const [instances, diagnostic] of [
      [[row('a','missing')], /instances\[0\]\.parent: unknown parent instance/],
      [[row('a','a')], /cannot parent itself/],
      [[row('a','b'),row('b','a')], /parent cycle/],
      [[row('a','b',[1e200,1,1]),row('b',undefined,[1e200,1,1])], /composed world transform exceeds/],
      [Array.from({length:129}, (_, i) => row(`i${i}`, i ? `i${i-1}` : undefined)), /exceeds 128/],
      [Array.from({length:4097}, (_, i) => row(`i${i}`, i ? 'i0' : undefined)), /at most 4096/],
    ] as const) {
      put(scene, {...sceneDoc, instances});
      expect(() => inspectScene(root)).toThrow(diagnostic);
    }
  });
});

test('compiles a tilted concave polygon, shares assets and splits UV seams deterministically', () => {
  withProject(({root, put}) => {
    const variant = 'models/variant.model.json';
    put(scene, {...sceneDoc, instances: [
      sceneDoc.instances[0], {id: 'desk-02', model: './models/desk.model.json'}, {id: 'desk-03', model: variant},
    ]});
    put(variant, {...modelDoc, meshes: ['meshes\\desk.mesh']});
    // A U shape; a fan around its first corner would cross the notch.
    const xy = [[0, 0], [4, 0], [4, 4], [3, 4], [3, 1], [1, 1], [1, 4], [0, 4], [2, -1]];
    const points = xy.map(([x, y], i) => ({id: `pt${i}`, position: [x, y, x + 2 * y]}));
    const main = xy.slice(0, 8).map<Corner>(([x, y], i) => ({vertex: `pt${i}`, uv: [x / 4, y / 4]}));
    const seam: Corner[] = [{vertex: 'pt0', uv: [0.5, 1]}, main[1], {vertex: 'pt8', uv: [0.5, -0.25]}];
    for (const [corners, sign] of [[main, 1], [[...main].reverse(), -1]] as const) {
      const doc = {format: 'domiro.mesh/1', vertices: points,
        faces: [{id: 'top', corners}, {id: 'seam', corners: seam}]};
      put(mesh, doc);
      const result = inspectScene(root);
      expect(result.projectId).toBe('test.desk');
      expect(result.scene).toBe(scene);
      expect(result.instances.map(instance => instance.model)).toEqual([model, model, variant]);
      expect(result.models).toEqual([{path: model, meshes: [mesh]}, {path: variant, meshes: [mesh]}]);
      expect(result.counts).toEqual({instances: 3, models: 2, meshes: 1, sourceVertices: 9, faces: 2,
        renderVertices: 10, triangles: 7});
      const compiled = result.meshes[0];
      let doubledArea = 0;
      for (const {faceId, indices} of compiled.triangles) {
        const [a, b, c] = indices.map(index => compiled.vertices[index]);
        const expectedCorners = faceId === 'top' ? corners : seam;
        for (const vertex of [a, b, c]) {
          expect(expectedCorners.find(corner => corner.vertex === vertex.sourceVertexId)?.uv).toEqual(vertex.uv);
        }
        if (faceId !== 'top') continue;
        const area = (b.position[0] - a.position[0]) * (c.position[1] - a.position[1]) -
          (b.position[1] - a.position[1]) * (c.position[0] - a.position[0]);
        expect(sign * area).toBeGreaterThan(0);
        doubledArea += area;
      }
      expect(doubledArea).toBe(sign * 20);
      expect(compiled.vertices.filter(vertex => vertex.sourceVertexId === 'pt0').map(vertex => vertex.uv))
        .toEqual([[0, 0], [0.5, 1]]);
      put(mesh, {...doc, vertices: [...points].reverse()});
      expect(inspectScene(root)).toEqual(result);
    }
  });
});

test('accepts an empty scene without loading unreferenced files or project hooks', () => {
  withProject(({root, put}) => {
    put(scene, {...sceneDoc, instances: []});
    put(marker, {...project, build: {preload: './project.js'}});
    writeFileSync(join(root, 'project.js'), 'throw Error("project code ran");');
    writeFileSync(join(root, 'bunfig.toml'), 'preload = ["./project.js"]\n');
    writeFileSync(join(root, mesh), '{');
    expect(inspectScene(root)).toEqual({projectId: 'test.desk', scene, coordinateSystem: 'right-handed-y-up',
      pose: 'rest', counts: {instances: 0, models: 0,
      meshes: 0, sourceVertices: 0, faces: 0, renderVertices: 0, triangles: 0}, instances: [], models: [], meshes: []});
    expect(() => inspectScene(join(root, 'scenes'))).toThrow(/domiro\.project\.json/);
  });
});

test('preserves the UV at a collinear boundary corner', () => {
  withProject(({root, put}) => {
    const positions = [[0, 0, 0], [1, 0, 0], [2, 0, 0], [2, 2, 0], [0, 2, 0]];
    put(mesh, {...triangle, vertices: positions.map((position, i) => ({id: `p${i}`, position})),
      faces: [{id: 'run', corners: positions.map((_, i) => ({vertex: `p${i}`, uv: [i, -i]}))}]});
    const compiled = inspectScene(root).meshes[0];
    expect(compiled.triangles).toHaveLength(3);
    const used = new Set(compiled.triangles.flatMap(face => face.indices));
    expect([...used].map(index => compiled.vertices[index].sourceVertexId).sort()).toEqual(['p0', 'p1', 'p2', 'p3', 'p4']);
    expect(compiled.vertices.find(vertex => vertex.sourceVertexId === 'p1')?.uv).toEqual([1, -1]);
  });
});

test('round-trips a split UV seam from initialized binary mesh to rest vertices with deformation data', () => {
  const base = mkdtempSync(join(tmpdir(), 'domiro-asset-roundtrip-'));
  try {
    const {projectRoot} = initProject(join(base, 'desk'));
    const file = join(projectRoot, inspectScene(projectRoot).meshes[0].path);
    const edit = decodeMesh(readFileSync(file)) as Mesh;
    const a = edit.vertices.find(vertex => vertex.id === 'a')!;
    const b = edit.vertices.find(vertex => vertex.id === 'b')!;
    a.weights = {base: 1, mid: 0, ['__proto__']: 0};
    b.weights = {base: 0.4, mid: 0.6};
    a.morphs = {curl: [0, 2, 0], lift: [0, 0, 2]};
    b.morphs = {curl: [2, 4, 0], bend: [0, -2, 0]};
    const split = splitEdge(edit, 'a', 'b', 0.5, 'middle');
    writeFileSync(file, encodeMesh(split));

    const inspected = inspectScene(projectRoot);
    expect(inspected.pose).toBe('rest');
    expect(inspected.counts).toMatchObject({sourceVertices: 9, faces: 6, triangles: 14});
    const compiled = inspected.meshes[0];
    const middle = compiled.vertices.filter(vertex => vertex.sourceVertexId === 'middle');
    expect(middle.map(vertex => vertex.uv)).toEqual([[0.5, 0], [0.5, 1]]);
    for (const vertex of middle) {
      expect(vertex.position).toEqual([0, -0.34, 0.44]);
      expect(vertex.weights).toEqual({base: 0.7, mid: 0.3});
      expect(vertex.morphs).toEqual({curl: [1, 3, 0], lift: [0, 0, 1], bend: [0, -1, 0]});
    }
    for (const [side, variant] of [['front', middle[0]], ['bottom', middle[1]]] as const) {
      const indices = compiled.triangles.filter(triangle => triangle.faceId === side).flatMap(triangle => triangle.indices);
      const used = new Set(indices.map(index => compiled.vertices[index]).filter(vertex => vertex.sourceVertexId === 'middle'));
      expect([...used]).toEqual([variant]);
    }
    expect(compiled.vertices.find(vertex => vertex.sourceVertexId === 'a')?.weights)
      .toEqual({base: 1, mid: 0, ['__proto__']: 0});
    writeFileSync(file, encodeMesh({...split, vertices: [...split.vertices].reverse()}));
    expect(inspectScene(projectRoot)).toEqual(inspected);
  } finally {
    rmSync(base, {recursive: true, force: true});
  }
});

test('right-handed Y-up instance transforms apply scale, rotation and translation without baking shared geometry', () => {
  withProject(({root, put}) => {
    put(scene, {...sceneDoc, instances: [
      sceneDoc.instances[0],
      {id: 'desk-02', model, transform: {translation: [10, 14, 20], rotation: [0, 2, 0, 2], scale: [2, 3, 9]}},
    ]});
    const inspected = inspectScene(root);
    expect(inspected.coordinateSystem).toBe('right-handed-y-up');
    expect(inspected.counts.meshes).toBe(1);
    const local = inspected.meshes[0].vertices.find(vertex => vertex.sourceVertexId === 'b')!.position;
    expect(transformPosition(inspected.instances[0].transform, local)).toEqual([1, 0, 0]);
    const [x, y, z] = transformPosition(inspected.instances[1].transform, [4, 2, 1]);
    expect(x).toBeCloseTo(19, 10);
    expect(y).toBeCloseTo(20, 10);
    expect(z).toBeCloseTo(12, 10);
  });
});

test('rejects malformed deformation data, invalid transforms and non-rest-pose inputs', () => {
  withProject(({root, put}) => {
    const invalidAttributes: [object, RegExp][] = [
      [{weights: null}, /weights.*expected an object/],
      [{weights: {bone: -1}}, /weights.*nonnegative weight/],
      [{weights: {bone: 1e20}}, /weights.*safe numeric range/],
      [{weights: {' bone': 1}}, /weights bone.*non-empty ID/],
      [{morphs: {curl: [0, 1]}}, /morphs.*3 finite numbers/],
      [{morphs: {curl: [1e20, 0, 0]}}, /morphs.*safe numeric range/],
      [{morphs: {['bad\u0000key']: [0, 0, 0]}}, /morphs key.*control characters/],
    ];
    for (const [attrs, diagnostic] of invalidAttributes) {
      // Structural errors fail at encode time, semantic ones during scene inspection.
      expect(() => {
        put(mesh, {...triangle, vertices: [...triangle.vertices, {id: 'unreferenced', position: [0, 0, 0], ...attrs}]});
        inspectScene(root);
      }).toThrow(diagnostic);
    }
    put(mesh, triangle);
    const invalidInstances: [object, RegExp][] = [
      [{transform: {rotation: [0, 0, 0, 0]}}, /transform\.rotation.*nonzero quaternion/],
      [{transform: {translation: [1, 2]}}, /transform\.translation.*3 finite numbers/],
      [{transform: {scale: [1, 1, 0]}}, /transform\.scale.*positive/],
      [{transform: {scale: [-1, 1, 1]}}, /transform\.scale.*positive/],
      [{pose: {curl: 1}}, /unsupported field "pose"/],
    ];
    for (const [attrs, diagnostic] of invalidInstances) {
      put(scene, {...sceneDoc, instances: [{...sceneDoc.instances[0], ...attrs}]});
      expect(() => inspectScene(root)).toThrow(diagnostic);
    }
  });
});

test('rejects invalid project manifests, node IDs, vertex references and corner attributes', () => {
  withProject(({root, put}) => {
    const face = triangle.faces[0];
    const cases: [string, unknown, RegExp][] = [
      [marker, {...project, format: 'domiro.project/2'}, /domiro\.project\/1/],
      [marker, {...project, application: {id: 'test.desk'}}, /application\.entryScene/],
      [scene, {...sceneDoc, format: 'domiro.scene/2'}, /domiro\.scene\/1/],
      [scene, {...sceneDoc, instances: [...sceneDoc.instances, ...sceneDoc.instances]}, /instances\[1\]\.id.*duplicate ID/],
      [model, {...modelDoc, format: 'domiro.model/2'}, /domiro\.model\/1/],
      [mesh, {...triangle, format: 'domiro.mesh/2'}, /domiro\.mesh\/1/],
      [mesh, {...triangle, vertices: [...triangle.vertices, triangle.vertices[0]]}, /vertices\[3\]\.id.*duplicate ID/],
      [mesh, {...triangle, faces: [face, face]}, /faces\[1\]\.id.*duplicate ID/],
      [mesh, {...triangle, faces: [{...face, corners: [{...face.corners[0], vertex: 'missing'}, ...face.corners.slice(1)]}]},
        /corners\[0\]\.vertex.*unknown vertex ID/],
      [mesh, {...triangle, faces: [{...face, corners: [{vertex: 'a', uv: [0]}, ...face.corners.slice(1)]}]},
        /corners\[0\]\.uv.*2 finite numbers/],
      [mesh, {...triangle, faces: [{...face, corners: face.corners.slice(0, 2)}]}, /at least 3 corners/],
      [mesh, {...triangle, faces: [{...face, holes: []}]}, /unsupported field "holes"/],
    ];
    const originals = {[marker]: project, [scene]: sceneDoc, [model]: modelDoc, [mesh]: triangle};
    for (const [path, doc, diagnostic] of cases) {
      expect(() => {
        put(path, doc);
        inspectScene(root);
      }).toThrow(diagnostic);
      put(path, originals[path as keyof typeof originals]);
    }
    const overflow = structuredClone(triangle);
    overflow.vertices[1].position[0] = Infinity;
    expect(() => put(mesh, overflow)).toThrow(/vertices\[1\]\.position.*3 finite numbers/);
    writeFileSync(join(root, mesh), '{');
    expect(() => inspectScene(root)).toThrow(/desk\.mesh.*Zstd/);
  });
});

test('rejects non-planar, crossing, coincident and degenerate faces', () => {
  withProject(({root, put}) => {
    const cases: [number[][], RegExp][] = [
      [[[0, 0, 0], [1, 0, 0], [1, 1, 1], [0, 1, 0]], /not planar/],
      [[[0, 0, 0], [1, 1, 0], [1, 0, 0], [0, 1, 0]], /intersecting edges/],
      [[[0, 0, 0], [0, 0, 0], [1, 1, 0], [0, 1, 0]], /coincident corners/],
      [[[0, 0, 0], [1, 0, 0], [2, 0, 0]], /degenerate/],
    ];
    for (const [positions, diagnostic] of cases) {
      put(mesh, {...triangle, vertices: positions.map((position, i) => ({id: `p${i}`, position})),
        faces: [{id: 'bad', corners: positions.map((_, i) => ({vertex: `p${i}`, uv: [0, 0]}))}]});
      expect(() => inspectScene(root)).toThrow(diagnostic);
    }
  });
});

test('rejects missing paths, absolute paths, parent traversal and links out of the root', () => {
  withProject(({base, root, put}) => {
    put(marker, {...project, application: {...project.application, entryScene: '../outside.json'}});
    expect(() => inspectScene(root)).toThrow(/application\.entryScene.*project-root-relative/);
    put(marker, project);
    put(scene, {...sceneDoc, instances: [{id: 'one', model: join(root, model)}]});
    expect(() => inspectScene(root)).toThrow(/instances\[0\]\.model.*project-root-relative/);
    put(scene, sceneDoc);
    put(model, {...modelDoc, meshes: ['models/desk.mesh']});
    expect(() => inspectScene(root)).toThrow(/meshes\[0\].*cannot resolve/);

    // Use a junction on Windows so the check doesn't require symlink privilege.
    const external = join(base, 'project-other');
    mkdirSync(external);
    writeFileSync(join(external, 'desk.mesh'), encodeMesh(triangle));
    symlinkSync(external, join(root, 'escape'), process.platform === 'win32' ? 'junction' : 'dir');
    put(model, {...modelDoc, meshes: ['escape/desk.mesh']});
    expect(() => inspectScene(root)).toThrow(/meshes\[0\].*outside the project root/);

    symlinkSync(join(root, 'meshes'), join(root, 'alias'), process.platform === 'win32' ? 'junction' : 'dir');
    put(model, {...modelDoc, meshes: ['alias/desk.mesh']});
    expect(inspectScene(root).models[0].meshes).toEqual([mesh]);
  });
});
