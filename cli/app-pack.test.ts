import { expect, test } from 'bun:test';
import fs from 'node:fs';
import { createHash, randomUUID } from 'node:crypto';
import { createConnection } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { dlopen, ptr, type Pointer } from 'bun:ffi';
import { buildApp, compileScenePackage, sceneTriangles, validatePlayerCapabilities, validatePlayerManifest, type CompiledScenePackage } from './app-pack';
import { importGltf } from './import-gltf';
import { initProject } from './init';
import { nativeFrameFormat, readNativeFrameDescriptor } from './native-frame-release';
import { behaviorComponentFile } from './release-behavior';
import { makeCardProject } from '../scripts/card-project';

type Manifest = CompiledScenePackage['manifest'];
type Binding = NonNullable<Manifest['presentation']>['bindings'][number];
type PublicEvent = NonNullable<Manifest['events']>[number];
type JointChain = NonNullable<Manifest['jointChains']>[number];

const schema = { type: 'object', properties: {}, additionalProperties: false };
const publicTool = { name: 'rest', action: 'desk.wait', inputSchema: schema, description: 'Wait a moment.' };
const actionPath = 'actions/wait.action.json';
const waitAction = { format: 'domiro.action/1', id: 'desk.wait', op: 'wait', durationMs: 120 };
const writeJson = (path: string, value: unknown) => fs.writeFileSync(path, JSON.stringify(value));

async function fixture(work: (root: string, project: string, output: string) => void | Promise<void>) {
  const root = fs.mkdtempSync(join(tmpdir(), 'domiro-app-test-'));
  try {
    const project = join(root, 'source');
    initProject(project);
    await work(root, project, join(root, 'release & desktop'));
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
}

function configure(project: string, options: Record<string, unknown>) {
  const path = join(project, 'domiro.project.json');
  writeJson(path, { ...JSON.parse(fs.readFileSync(path, 'utf8')), ...options });
}

function installAction(project: string, action: unknown = waitAction) {
  fs.mkdirSync(join(project, 'actions'), { recursive: true });
  writeJson(join(project, actionPath), action);
  configure(project, { actions: { sources: [actionPath] }, mcp: { tools: [publicTool] } });
}

test('rigid socket resolves a static mesh occurrence to the exact compiled hand and inverts its initial placement', async () => {
  await fixture((root) => {
    const project = join(root, 'accessory-project');
    makeCardProject(project, 'result', 'motion-only');
    configure(project, { actions: undefined, mcp: undefined, events: undefined, presentation: undefined, propertyClips: undefined, ui: undefined });
    const scenePath = join(project, 'arm.scene.json');
    const scene = JSON.parse(fs.readFileSync(scenePath, 'utf8'));
    scene.instances.push({ id: 'lamp', model: 'lamp.model.json', transform: { scale:[2,4,1], translation:[4,8,1] } });
    writeJson(scenePath, scene);
    writeJson(join(project,'lamp.model.json'), { format:'domiro.model/1', meshes:['lamp.mesh.json'] });
    writeJson(join(project,'lamp.mesh.json'), { format:'domiro.mesh/1',
      vertices:[[0,0,0],[.25,0,0],[0,.25,0]].map((position,i)=>({id:`p${i}`,position})),
      faces:[{id:'glass',corners:[0,1,2].map(i=>({vertex:`p${i}`,uv:[0,0]}))}] });
    const row = { instance:'lamp',mesh:'lamp.mesh.json',source:{instance:'courier',mesh:'arm.mesh.json',joint:'hand'},
      jointFromModel:[1,0,0,.1,0,1,0,0,0,0,1,0] };
    configure(project, {attachments:[row]});
    const compiled = compileScenePackage(project);
    expect(compiled.manifest.attachments?.[0]).toEqual({...row,ranges:[{offset:4,count:1}],
      modelFromWorld:[.5,0,0,-2,0,.25,0,-2,0,0,1,-1]});
    configure(project, {attachments:[{...row,source:{...row.source,joint:'absent'}}]});
    expect(() => compileScenePackage(project)).toThrow(/unknown source joint/);
    configure(project, {attachments:[{...row,jointFromModel:[1,2,3,4,2,4,6,5,0,0,1,6]}]});
    expect(() => compileScenePackage(project)).toThrow(/jointFromModel: singular attachment affine/);
    configure(project, {
      attachments: [row], propertyClips: [{ id: 'attached', duration: 1, tracks: [{
        target: { model: 'lamp', property: 'transform.rotation' }, keys: [{ time: 0, value: [0, 0, 0, 1] }],
      }] }],
    });
    expect(() => compileScenePackage(project)).toThrow(/competing transform writer.*lamp/);
    configure(project, {propertyClips:undefined});
    configure(project, {attachments:[row],interaction:{grabs:[{mode:'static',instance:'lamp',mesh:'lamp.mesh.json',face:'glass'}]}});
    expect(() => compileScenePackage(project)).toThrow(/static grab/);
  });
});

function installHierarchy(project: string) {
  const path = join(project, 'scenes/desk.scene.json');
  const scene = JSON.parse(fs.readFileSync(path, 'utf8'));
  const {model} = scene.instances[0];
  const instances = [
    {id:'child',model,parent:'parent',transform:{translation:[1,0,0]}},
    {id:'unrelated',model,transform:{translation:[-3,0,0]}},
    {id:'parent',model,transform:{translation:[2,0,0]}},
  ];
  writeJson(path,{...scene,instances});
  return {path,scene,instances};
}

test('model retirement reserves only the selected leaf, never another occurrence or its parent', async () => {
  await fixture((_root,project) => {
    installHierarchy(project);
    installAction(project,{format:'domiro.action/1',id:'desk.wait',plan:{lane:'foreground',channels:[],root:{op:'emit',marker:'retire'}}});
    const select=(instance:string)=>configure(project,{presentation:{bindings:[{action:'rest',marker:'retire',op:'model.unmount',instance}]}});
    select('unrelated');
    expect(compileScenePackage(project).manifest.lifecycleModels).toEqual([{id:'unrelated',triangleOffset:12,triangleCount:12}]);
    for(const id of ['parent','absent']){select(id);expect(()=>compileScenePackage(project)).toThrow(/declared leaf/);}
  });
});

test('hierarchy rejects unsupported transform writers and only rejects shear at the feature boundary', async () => {
  await fixture((_root, project) => {
    const original = sceneTriangles(project).trim().split('\n')[1]!.split(' ').map(Number);
    const {path,scene,instances} = installHierarchy(project);
    const rotate = (id: string) => [{id:'rotate',duration:1,tracks:[
      {target:{model:id,property:'transform.rotation'},keys:[{time:0,value:[0,0,0,1]}]},
    ]}];
    configure(project,{propertyClips:rotate('parent')});
    expect(() => compileScenePackage(project)).toThrow(/model transform track cannot target a parent instance/);
    configure(project,{propertyClips:undefined,interaction:{grabs:[
      {mode:'static',instance:'parent',mesh:'meshes/desk.mesh.json',face:'front'},
    ]}});
    expect(() => compileScenePackage(project)).toThrow(/static grab cannot move parent instance/);
    const [child,other,parent] = instances;
    const a = Math.PI / 8;
    writeJson(path,{...scene,instances:[
      {...child,transform:{rotation:[0,0,Math.sin(a),Math.cos(a)]}},
      other,{...parent,transform:{scale:[2,1,1]}},
    ]});
    configure(project,{interaction:undefined,propertyClips:rotate('child')});
    const packed = compileScenePackage(project).manifest.propertyClips![0]!.tracks[0]!.target;
    if (packed.kind !== 'model.rotation') throw Error('missing rotation target');
    expect(packed.parentBasis).toEqual([2, 0, 0, 0, 1, 0, 0, 0, 1]);
    expect(packed.basis[1]).toBeCloseTo(-2 * Math.SQRT1_2, 10);
    expect(packed.basis[3]).toBeCloseTo(Math.SQRT1_2, 10);
    configure(project,{propertyClips:undefined});
    const transformed = sceneTriangles(project).trim().split('\n')[1]!.split(' ').map(Number);
    expect(transformed[0]).toBeCloseTo(2 * Math.SQRT1_2 * (original[0]! - original[1]!), 6);
    expect(transformed[1]).toBeCloseTo(Math.SQRT1_2 * (original[0]! + original[1]!), 6);
    const meshPath = join(project,'meshes/desk.mesh.json');
    const mesh = JSON.parse(fs.readFileSync(meshPath,'utf8'));
    for (const corner of mesh.faces[0].corners) corner.normal = [0,0,1];
    writeJson(meshPath,mesh);
    expect(() => compileScenePackage(project)).toThrow(/authored normals.*sheared world transform/);
  });
});

test('source-free hierarchy keeps authored world ranges and native preflight rejects cycles', async () => {
  await fixture((root, project, output) => {
    const baseline = sceneTriangles(project).trim().split('\n').slice(1).map(line => line.split(' ').map(Number));
    installHierarchy(project);
    const manifest = buildApp(project, output);
    expect(manifest.hierarchy).toEqual([
      {id:'child',parent:'parent',triangleOffset:0,triangleCount:12},
      {id:'unrelated',parent:null,triangleOffset:12,triangleCount:12},
      {id:'parent',parent:null,triangleOffset:24,triangleCount:12},
    ]);
    fs.rmSync(project,{recursive:true});
    const rows = fs.readFileSync(join(output, 'scene.tri'),'utf8').trim().split('\n').slice(1);
    for (const [instance, dx] of [3,-3,2].entries()) {
      const positions = rows.slice(instance * 12,(instance + 1) * 12).map(line => line.split(' ').map(Number));
      expect(positions).toHaveLength(baseline.length);
      // The renderer rounds once, after world composition.
      const largestError = Math.max(...positions.flatMap((row, r) => row.map((number, i) =>
        Math.abs(number - (baseline[r]![i]! + (i % 3 === 0 ? dx : 0))))));
      expect(largestError).toBeLessThan(5e-7);
    }
    const player = join(output,process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const path = join(output,'app.manifest.json');
    const check = () => Bun.spawnSync([player,'--check-manifest',path],{cwd:root,timeout:8_000});
    const accepted = check();
    if (accepted.exitCode !== 0) throw Error(accepted.stderr.toString());
    const capability = JSON.parse(accepted.stdout.toString());
    expect(capability.hierarchy).toBe(1);
    delete capability.hierarchy;
    expect(() => validatePlayerCapabilities(JSON.stringify(capability),manifest,player)).toThrow(/does not validate packaged scene hierarchy/);
    const hierarchy = manifest.hierarchy!.map(row => row.id === 'parent' ? {...row,parent:'child'} : row);
    writeJson(path,{...manifest,hierarchy});
    const rejected = check();
    expect(rejected.exitCode).not.toBe(0);
    expect(rejected.stderr.toString()).toMatch(/cyclic scene hierarchy/);
  });
},30_000);

test('build expands each instance, publishes only compiled assets and allowlisted tools, and is reproducible', async () => {
  await fixture((root, project, output) => {
    installAction(project);
    const hidden = 'actions/internal.action.json';
    writeJson(join(project, hidden), { ...waitAction, id: 'desk.internal' });
    configure(project, {
      actions: { sources: [actionPath, hidden] },
      camera: { projection: 'orthographic' }, rendering: { style: 'toon' },
    });
    const sourceFile = join(project, 'scenes/desk.scene.json');
    const scene = JSON.parse(fs.readFileSync(sourceFile, 'utf8'));
    const single = sceneTriangles(project);
    writeJson(sourceFile, { ...scene, instances: [...scene.instances, {
      ...scene.instances[0], id: 'second-desk', transform: { translation: [2, 1, -1], scale: [2, 1, 1] },
    }] });
    const sentinel = join(project, 'ran');
    fs.writeFileSync(join(project, 'bunfig.toml'), 'preload = ["./project.js"]\n');
    fs.writeFileSync(join(project, 'project.js'), `require('node:fs').writeFileSync(${JSON.stringify(sentinel)}, 'ran')`);
    const manifest = buildApp(project, output);
    expect(JSON.parse(fs.readFileSync(join(output, 'app.manifest.json'), 'utf8'))).toEqual({
      format: 'domiro.app/1', projectId: 'domiro.source', revision: manifest.revision, scene: 'scene.tri', pose: 'rest',
      tools: [{ name: 'rest', description: 'Wait a moment.', inputSchema: schema, durationMs: 120 }],
    });
    expect(manifest.revision).toMatch(/^[a-f0-9]{64}$/);
    const triangles = fs.readFileSync(join(output, 'scene.tri'), 'utf8');
    const header = 'DOMIRO_TRIANGLES 1\n';
    const stream = single.slice(header.length);
    expect(stream.trimEnd().split('\n')).toHaveLength(12);
    const [magic, ...rows] = triangles.trimEnd().split('\n');
    expect(magic).toBe(header.trim());
    expect(rows).toHaveLength(24);
    expect(`${rows.slice(0, 12).join('\n')}\n`).toBe(stream);
    rows.slice(12).forEach((row, index) => {
      const local = rows[index]!.split(' ').map(Number);
      row.split(' ').map(Number).forEach((value, axis) => {
        const offset = [2, 1, -1][axis % 3]!;
        expect(value).toBeCloseTo(local[axis]! * (axis % 3 === 0 ? 2 : 1) + offset, 6);
      });
    });
    expect(triangles).toBe(sceneTriangles(project));
    expect(fs.existsSync(sentinel)).toBe(false);
    for (const name of ['domiro.project.json', 'actions', 'scenes', 'models', 'meshes', 'project.js', 'bunfig.toml']) {
      expect(fs.existsSync(join(output, name))).toBe(false);
    }
    expect(fs.existsSync(join(output, behaviorComponentFile))).toBe(false);
    expect(manifest.behavior).toBeUndefined();
    if (process.platform === 'win32') {
      const image = fs.readFileSync(join(output, 'domiro-player.exe'));
      const optionalHeader = image.readUInt32LE(0x3c) + 24;
      expect(image.readUInt16LE(optionalHeader + 68)).toBe(2); // IMAGE_SUBSYSTEM_WINDOWS_GUI
    } else {
      expect(fs.statSync(join(output, 'launch.sh')).mode & 0o111).not.toBe(0);
    }
    expect(buildApp(project, join(root, 'same')).revision).toBe(manifest.revision);
    writeJson(join(project, actionPath), { ...waitAction, durationMs: 0 });
    const changed = buildApp(project, join(root, 'different'));
    expect(changed.tools[0]).toMatchObject({ durationMs: 0 });
    expect(changed.revision).not.toBe(manifest.revision);
  });
}, 30_000);

test('build rejects every existing destination, including an empty directory', async () => {
  await fixture((root, project, output) => {
    expect(() => buildApp(project, project)).toThrow(/already exists/);
    const existingFile = join(root, 'existing.txt');
    fs.writeFileSync(existingFile, 'do not replace');
    expect(() => buildApp(project, existingFile)).toThrow(/already exists/);
    expect(fs.readFileSync(existingFile, 'utf8')).toBe('do not replace');
    fs.mkdirSync(output);
    expect(() => buildApp(project, output)).toThrow(/already exists/);
    expect(fs.readdirSync(output)).toEqual([]);
    expect(fs.readdirSync(root).some(name => name.startsWith('.domiro-app-'))).toBe(false);
  });
});

test('shared scene compiler rejects fields not interpreted by the native renderer', async () => {
  await fixture((root, project, output) => {
    const path = join(project, 'scenes/desk.scene.json');
    const scene = JSON.parse(fs.readFileSync(path, 'utf8'));
    writeJson(path, { ...scene, instances: [{ ...scene.instances[0], materialOverride: 'another' }] });
    expect(() => sceneTriangles(project)).toThrow(/unsupported field "materialOverride"/);
    expect(() => buildApp(project, output)).toThrow(/unsupported field "materialOverride"/);
    expect(fs.existsSync(output)).toBe(false);
    writeJson(path, { ...scene, instances: [{ ...scene.instances[0], transform: { translation: [1e100, 0, 0] } }] });
    expect(() => sceneTriangles(project)).toThrow(/instance "desk-01".*native renderer float range/);
    writeJson(path, scene);
    configure(project, { camera: { projection: 'orthographic', verticalSize: -1 } });
    expect(() => buildApp(project, output)).toThrow(/camera\.orthoHeight/);
    configure(project, { camera: { projection: 'perspective', fovYDegrees: 180 } });
    expect(() => buildApp(project, output)).toThrow(/camera\.fovYDegrees/);
    configure(project, { camera: { projection: 'orthographic' }, rendering: { style: 'pbr' } });
    expect(() => buildApp(project, output)).toThrow(/rendering\.style: native rendering supports only toon/);
    configure(project, { rendering: { style: 'toon' } });
    configure(project, { hooks: { build: 'project.js' } });
    expect(() => buildApp(project, output)).toThrow(/unsupported field "hooks"/);
    expect(fs.readdirSync(root)).toEqual(['source']);
  });
});

test('public bindings reject unresolved, duplicate and incompatible actions and tools', async () => {
  const cases: [Record<string, unknown>, unknown, RegExp][] = [
    [{ mcp: { tools: [{ ...publicTool, action: 'unknown' }] } }, waitAction, /unresolved action/],
    [{ mcp: { tools: [publicTool, publicTool] } }, waitAction, /duplicate tool name/],
    [{ actions: { sources: [actionPath, `./${actionPath}`] } }, waitAction, /duplicate action ID/],
    [{}, { ...waitAction, format: 'domiro.action/2' }, /expected format/],
    [{}, { ...waitAction, op: 'script' }, /requires op: wait/],
    [{}, { ...waitAction, durationMs: 0.5 }, /durationMs/],
    [{}, { ...waitAction, durationMs: 3_600_001 }, /durationMs/],
    [{}, { ...waitAction, hook: './script.js' }, /unsupported field "hook"/],
    [{ mcp: { tools: [{ ...publicTool, inputSchema: { type: 'object', unevaluatedProperties: false } }] } }, waitAction, /unsupported inputSchema/],
    [{ mcp: { tools: [{ ...publicTool, inputSchema: { type: 'string' } }] } }, waitAction, /type: object/],
    [{ mcp: { tools: [{ ...publicTool, name: '字'.repeat(43) }] } }, waitAction, /128 UTF-8 bytes/],
    [{ mcp: { tools: [{ ...publicTool, description: '\ud800' }] } }, waitAction, /Unicode text/],
    [{ mcp: { tools: Array.from({ length: 65 }, (_, i) => ({ ...publicTool, name: `tool-${i}` })) } }, waitAction, /at most 64 tools/],
  ];
  for (const [options, action, error] of cases) {
    await fixture((root, project, output) => {
      installAction(project, action);
      configure(project, options);
      expect(() => buildApp(project, output)).toThrow(error);
      expect(fs.readdirSync(root)).toEqual(['source']);
    });
  }
});

test('action sources cannot traverse or resolve through a link outside the project', async () => {
  await fixture((root, project, output) => {
    const external = join(root, 'external');
    fs.mkdirSync(external);
    const action = join(external, 'wait.action.json');
    writeJson(action, waitAction);
    fs.symlinkSync(external, join(project, 'linked'), process.platform === 'win32' ? 'junction' : 'dir');
    for (const source of [action, '../external/wait.action.json', '..\\external\\wait.action.json']) {
      configure(project, { actions: { sources: [source] } });
      expect(() => buildApp(project, output)).toThrow(/project-root-relative/);
    }
    configure(project, { actions: { sources: ['linked/wait.action.json'] } });
    expect(() => buildApp(project, output)).toThrow(/inside the project root/);
    expect(fs.existsSync(output)).toBe(false);
  });
});

const publicEvent = {
  type: 'demo.done.v1', description: 'The demo reached its final marker.',
  visibility: 'public', scope: 'current-user',
  publisher: { action: 'rest', marker: 'done' },
  payloadSchema: {
    type: 'object', properties: { result: { enum: ['complete'] } },
    required: ['result'], additionalProperties: false,
  },
  payload: { result: 'complete' },
} satisfies PublicEvent;
const channel = { target: 'desk-01', name: 'demo' };
const compound = {
  format: 'domiro.action/1', id: waitAction.id,
  plan: {
    lane: 'foreground', channels: [channel],
    root: { op: 'sequence', children: [
      { op: 'emit', marker: 'begin' },
      { op: 'parallel', children: [
        { op: 'sequence', children: [{ op: 'wait', durationMs: 30 }, { op: 'emit', marker: 'slow' }] },
        { op: 'sequence', children: [{ op: 'wait', durationMs: 10 }, { op: 'emit', marker: 'fast' }] },
      ] },
      { op: 'wait', durationMs: 5 },
      { op: 'emit', marker: 'done' },
    ] },
  },
};

function installPropertyFixture(project: string) {
  installAction(project, compound);
  const scenePath = join(project, 'scenes/desk.scene.json');
  const scene = JSON.parse(fs.readFileSync(scenePath, 'utf8'));
  const q = Math.SQRT1_2;
  scene.instances.push({ ...scene.instances[0], id: 'second', transform: {
    translation: [2, 1, -1], rotation: [0, 0, q, q], scale: [2, 3, 4],
  } });
  writeJson(scenePath, scene);
  const meshPath = join(project, 'meshes/desk.mesh.json');
  const mesh = JSON.parse(fs.readFileSync(meshPath, 'utf8'));
  mesh.faces[0].material = 'static.material.json';
  mesh.faces[1].material = 'fade.material.json';
  writeJson(meshPath, mesh);
  writeJson(join(project, 'static.material.json'), { format: 'domiro.material/1' });
  writeJson(join(project, 'fade.material.json'), { format: 'domiro.material/1', alphaMode: 'blend' });
  const panel = JSON.parse(fs.readFileSync(resolve(import.meta.dir, '../ui-panel/example.panel.json'), 'utf8'));
  writeJson(join(project, 'editor.panel.json'), panel);
  const rotation = { target: { model: 'second', property: 'transform.rotation' },
    keys: [{ time: 0, value: [0, 0, 0, 1] }, { time: 0.75, value: [q, 0, 0, q] }] };
  const fade = { target: { material: 'fade.material.json', property: 'opacity' }, interpolation: 'step',
    keys: [{ time: 0, value: 1 }, { time: 0.25, value: 0.4 }] };
  const move = { target: { panel: panel.id, property: 'transform.position' },
    keys: [{ time: 0, value: [0, 0] }, { time: 0.75, value: [120.5, -30] }] };
  const clip = { id: 'arrival', duration: 1, tracks: [rotation, fade, ...(process.platform === 'win32' ? [move] : [])] };
  const binding = { action: 'rest', marker: 'done', op: 'property.play', clip: clip.id, loop: true } satisfies Binding;
  configure(project, { ui: { panels: [{ id: panel.id, source: 'editor.panel.json',
    ...(process.platform === 'win32' ? { size: [240, 160] } : {}) }] },
    propertyClips: [clip], presentation: { bindings: [binding] } });
  return { clip, rotation, fade, move, binding };
}

function installTintFixture(project: string) {
  const { clip, fade } = installPropertyFixture(project);
  const scenePath = join(project, 'scenes/desk.scene.json');
  const scene = JSON.parse(fs.readFileSync(scenePath, 'utf8'));
  const modelPath = join(project, scene.instances[0].model);
  const model = JSON.parse(fs.readFileSync(modelPath, 'utf8'));
  const mesh = JSON.parse(fs.readFileSync(join(project, model.meshes[0]), 'utf8'));
  const sibling = 'meshes/sibling.mesh.json';
  writeJson(join(project, sibling), { ...mesh, faces: [mesh.faces[0]] });
  writeJson(modelPath, { ...model, meshes: [...model.meshes, sibling] });
  const otherMesh = 'meshes/other.mesh.json';
  writeJson(join(project, otherMesh), { ...mesh, faces: [mesh.faces[0]] });
  writeJson(join(project, 'other.model.json'), { ...model, meshes: [otherMesh] });
  scene.instances.push({ id: 'other', model: 'other.model.json' });
  writeJson(scenePath, scene);
  const target = { action: 'rest', op: 'material.tint', instance: 'second', material: fade.target.material } as const;
  const tint = { ...target, marker: 'begin', rgb: [0, 0.25, 1] satisfies [number, number, number] };
  const clear = { ...target, marker: 'done', clear: true } as const;
  configure(project, { ui: undefined, propertyClips: undefined, presentation: { bindings: [tint, clear] } });
  return { tint, clear, clip, fade };
}

test('material tint rejects unqualified targets, nonliteral values and competing writers', async () => {
  await fixture((_root, project) => {
    const { tint, clear, clip, fade } = installTintFixture(project);
    writeJson(join(project, 'unused.material.json'), { format: 'domiro.material/1' });
    for (const [row, diagnostic] of [
      [{ ...tint, marker: 'unknown' }, /exact marker emitted/],
      [{ ...tint, instance: 'unknown' }, /declared model occurrence/],
      [{ ...tint, instance: 'other' }, /no rendered triangle uses this material/],
      [{ ...tint, material: 'unused.material.json' }, /unknown rendered material/],
      [{ ...tint, material: '../outside.material.json' }, /without parent traversal/],
      [{ ...tint, rgb: [1, 0] }, /\.rgb:/],
      [{ ...tint, rgb: [1, '0.25', 0] }, /\.rgb:/],
      [{ ...tint, rgb: [0, -0.01, 1] }, /components in \[0, 1\]/],
      [{ ...tint, rgb: [0, 0.5, 1.01] }, /components in \[0, 1\]/],
      [{ ...tint, clear: true }, /either rgb or clear/],
      [{ ...clear, clear: false }, /either rgb or clear/],
      [{ ...clear, slot: 2 }, /unsupported field "slot"/],
    ] as const) {
      configure(project, { presentation: { bindings: [row] } });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    configure(project, { propertyClips: [{ ...clip, tracks: [fade] }], presentation: { bindings: [clear] } });
    expect(() => compileScenePackage(project)).toThrow(/conflicts with material.opacity/);
    configure(project, { propertyClips: undefined, presentation: { bindings: [
      tint, { action: 'rest', marker: 'done', op: 'model.unmount', instance: tint.instance },
    ] } });
    expect(() => compileScenePackage(project)).toThrow(/conflicts with model lifecycle/);
  });
});

test('source-free material tint binds the exact occurrence range and actual draw slot', async () => {
  await fixture((root, project, output) => {
    const { tint, clear } = installTintFixture(project);
    const manifest = buildApp(project, output);
    const { material, rgb, ...setFields } = tint;
    const { material: _source, clear: clearValue, ...clearFields } = clear;
    const geometry = { slot: 2, triangleOffset: 14, triangleCount: 14 };
    const packed = { ...setFields, ...geometry, rgb };
    expect(manifest.presentation?.bindings).toEqual([packed, { ...clearFields, ...geometry, clear: clearValue }]);
    expect(manifest.hierarchy).toEqual([
      { id: 'desk-01', parent: null, triangleOffset: 0, triangleCount: 14 },
      { id: 'second', parent: null, triangleOffset: 14, triangleCount: 14 },
      { id: 'other', parent: null, triangleOffset: 28, triangleCount: 2 },
    ]);
    expect(JSON.stringify(manifest)).not.toContain(material);
    fs.rmSync(project, { recursive: true });
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const path = join(output, 'app.manifest.json');
    const check = () => Bun.spawnSync([player, '--check-manifest', path], { cwd: root, timeout: 8_000 });
    const accepted = check();
    if (accepted.exitCode !== 0) throw Error(accepted.stderr.toString());
    const capabilities = JSON.parse(accepted.stdout.toString());
    expect(capabilities.instanceMaterial).toBe(1);
    delete capabilities.instanceMaterial;
    expect(() => validatePlayerCapabilities(JSON.stringify(capabilities), manifest, player)).toThrow(/packaged instance materials/);
    for (const patch of [
      { instance: 'desk-01' },
      { triangleCount: 12 },
      { instance: 'other', triangleOffset: 28, triangleCount: 2 },
      { slot: 0 },
      { rgb: [0, 1, 1.1] },
    ] as const) {
      writeJson(path, { ...manifest, presentation: { bindings: [{ ...packed, ...patch }] } });
      const rejected = check();
      expect(rejected.exitCode).toBe(1);
    }
  });
}, 30_000);

test('property clips reject unresolved routes, conflicting writers and invalid keys', async () => {
  await fixture((_root, project) => {
    const { clip, rotation, fade, move, binding } = installPropertyFixture(project);
    for (const [value, diagnostic] of [
      [[{ ...clip, duration: 3601 }], /duration/],
      [[clip, { ...clip, tracks: [fade] }], /duplicate property clip ID/],
      [[{ ...clip, tracks: [fade, fade] }], /duplicate property target/],
      [[{ ...clip, tracks: [{ ...rotation, target: { ...rotation.target, pivot: [0, 0, 0] } }] }], /unsupported field "pivot"/],
      [[{ ...clip, tracks: [{ ...rotation, target: { ...rotation.target, model: 'missing' } }] }], /unknown or empty model occurrence/],
      [[{ ...clip, tracks: [{ ...rotation, keys: [{ time: 0, value: [1, 1, 0, 0] }] }] }], /unit XYZW quaternion/],
      [[{ ...clip, tracks: [{ ...fade, target: { ...fade.target, material: 'static.material.json' } }] }], /alphaMode blend/],
      [[{ ...clip, tracks: [{ ...fade, keys: [{ time: 0, value: 1.1 }] }] }], /opacity in \[0, 1\]/],
      [[{ ...clip, tracks: [{ ...fade, keys: [{ time: 0.1, value: 1 }] }] }], /must start at 0/],
      [[{ ...clip, tracks: [{ ...fade, keys: [{ time: 0, value: 1 }, { time: 0, value: 0 }] }] }], /increase strictly/],
      [[{ ...clip, tracks: [{ ...move, target: { kind: 'panel.offset', id: move.target.panel, rect: [0, 0, 240, 160] } }] }], /legacy kind\/id\/rect targets were removed/],
      [[{ ...clip, tracks: [{ ...move, keys: [{ time: 0, value: [0, -16385] }] }] }], /position must be within/],
    ] as const) {
      configure(project, { propertyClips: value });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    configure(project, { propertyClips: [clip], presentation: { bindings: [{ ...binding, clip: 'other' }] } });
    expect(() => compileScenePackage(project)).toThrow(/unknown property clip "other"/);
    configure(project, { presentation: { bindings: [binding, { ...binding, loop: false }] } });
    expect(() => compileScenePackage(project)).toThrow(/duplicate .* marker binding/);
    configure(project, { presentation: { bindings: [{ ...binding, marker: 'missing' }] } });
    expect(() => compileScenePackage(project)).toThrow(/exact marker emitted/);
    configure(project, { presentation: { bindings: [binding] }, interaction: { grabs: [
      { mode: 'static', instance: 'second', mesh: 'meshes/desk.mesh.json', face: 'front' },
    ] } });
    expect(() => compileScenePackage(project)).toThrow(/competing transform writer.*second/);
  });
});

test('property clips lower model position and scale together, reuse channels across clips, and reject lifecycle writers', async () => {
  await fixture((_root, project) => {
    const { clip } = installPropertyFixture(project);
    const track = (property: string, value: number[]) => ({
      target: { model: 'second', property }, keys: [{ time: 0, value }],
    });
    const position = track('transform.position', [-4, 1.25, 0]);
    const scale = track('transform.scale', [0.5, 2, 1]);
    configure(project, { propertyClips: [{ ...clip, tracks: [position, scale] },
      { ...clip, id: 'return', tracks: [track('transform.position', [0, 0, 0])] }] });
    const { manifest } = compileScenePackage(project);
    expect(manifest.propertyClips?.map(c => c.tracks.map(t => [t.target.kind, t.keys[0]!.value]))).toEqual([
      [['model.position', [-4, 1.25, 0]], ['model.scale', [0.5, 2, 1]]], [['model.position', [0, 0, 0]]],
    ]);
    configure(project, { presentation: { bindings: [{ action: 'rest', marker: 'done', op: 'model.unmount', instance: 'second' }] } });
    expect(() => compileScenePackage(project)).toThrow(/model lifecycle conflicts/);
    configure(project, { presentation: undefined, propertyClips: [{ ...clip, tracks: [track('transform.scale', [0.5, 0, 1])] }] });
    expect(() => compileScenePackage(project)).toThrow(/scale components must be positive/);
  });
});

test('named directional tracks preserve the exact scene light identity and normalize values', async () => {
  await fixture((_root, project) => {
    const config=JSON.parse(fs.readFileSync(join(project,'domiro.project.json'),'utf8'));
    const path=join(project,config.application.entryScene);
    const scene=JSON.parse(fs.readFileSync(path,'utf8'));
    const light='边光';
    writeJson(path,{...scene,lights:[{id:light,type:'directional',direction:[1,0,0]}]});
    const track={target:{light,property:'direction'},keys:[{time:0,value:[2,0,0]},{time:2,value:[0,0,7]}]};
    configure(project,{propertyClips:[{id:'turn',duration:2,tracks:[track]}]});
    const pack=compileScenePackage(project);
    expect(pack.manifest.propertyClips?.[0]?.tracks[0]).toEqual({
      target:{kind:'light.direction',id:light},keys:[{time:0,value:[1,0,0]},{time:2,value:[0,0,1]}],
    });
    configure(project,{propertyClips:[{id:'turn',duration:2,tracks:[{...track,
      target:{light,property:'position'}}]}]});
    expect(()=>compileScenePackage(project)).toThrow(/directional 3D light has no position/);
  });
});

test('panel transform tracks validate placement space, child membership, value bounds and per-clip writers', async () => {
  await fixture((_root, project) => {
    installAction(project, compound);
    const children = [{ id: 'caption', type: 'text', text: 'Ready' }, { id: 'detail', type: 'text', text: 'Detail' }];
    const definition = { id: 'card', title: 'Card', root: { id: 'root', type: 'panel', children } };
    const source = join(project, 'card.panel.json');
    writeJson(source, definition);
    const inSurface = { surface: 'main', rect: [8, 9, 220, 140] };
    const panel = { id: definition.id, source: 'card.panel.json', inSurface };
    const track = (property: string, value: unknown, extra = {}) => ({
      target: { panel: panel.id, property: `transform.${property}`, ...extra }, keys: [{ time: 0, value }],
    });
    const travel = track('position', [0.1, 1], { space: 'travel' });
    const move = track('position', [120, -32]);
    const child = track('position', [4, 7], { node: 'caption' });
    const secondChild = track('position', [-10, 20], { node: 'detail' });
    const scale = track('scale', [0.25, 8]);
    const rotation = track('rotation', 450, { node: 'caption' });
    const clip = { id: 'enter', duration: 1, tracks: [travel, child, secondChild, scale, rotation] };
    const configureTracks = (...tracks: unknown[]) => configure(project, { propertyClips: [{ ...clip, tracks }] });
    configure(project, {
      display: { surfaces: [{ id: 'main', viewport: 'desktop', layer: 'overlay', extent: { mode: 'monitor' } }] },
      ui: { panels: [panel] }, propertyClips: [clip],
      presentation: { bindings: [{ action: 'rest', marker: 'done', op: 'property.play', clip: clip.id }] },
    });
    for (const [tracks, diagnostic] of [
      [[travel, move], /duplicate property target within this clip/],
      [[track('position', [1.01, 0], { space: 'travel' })], /travel position components/],
      [[track('position', [0, 0], { node: 'caption', space: 'travel' })], /only panel position without a child/],
      [[track('position', [0, 0], { node: 'root' })], /existing non-root node/],
      [[track('rotation', 30, { node: 'missing' })], /existing non-root node/],
      [[track('rotation', 0, { space: 'travel' })], /only panel position without a child/],
      [[track('rotation', -360001)], /rotation must be within/],
      [[track('scale', [1, 8.01])], /scale components/],
    ] as const) {
      configureTracks(...tracks);
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    configure(project, { ui: { panels: [{ ...panel, transformMode: 'auto' }] } });
    expect(() => compileScenePackage(project)).toThrow(/transformMode: expected live or snapshot/);
    configure(project, { ui: { panels: [panel] } });
    configureTracks(travel);
    if (process.platform !== 'win32') {
      expect(() => compileScenePackage(project)).toThrow(/panel transforms require Windows/);
      return;
    }
    const transform = { position: [0.2, 0.8], scale: [1, 0.5], rotation: -45, space: 'travel' };
    configure(project, { propertyClips: [clip, { ...clip, id: 'return', tracks: [move, child] }] });
    for (const [transform, diagnostic] of [
      [{ space: 'travel' }, /expected travel with position/],
      [{ position: [0, 2], space: 'travel' }, /travel position components/],
      [{ scale: [1, 0] }, /scale components/],
    ] as const) {
      configure(project, { ui: { panels: [{ ...panel, transform }] } });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    configure(project, { ui: { panels: [{ ...panel, transform, transformMode: 'snapshot' }] } });
    writeJson(source, { ...definition, root: { ...definition.root, transform: { position: [0, 0] } } });
    expect(() => compileScenePackage(project)).toThrow(/root node cannot declare transform/);
    writeJson(source, { ...definition, root: { ...definition.root, transformMode: 'live' } });
    expect(() => compileScenePackage(project)).toThrow(/root node cannot declare transformMode/);
    const panelWithChild = { ...definition, root: { ...definition.root, children: [
      { ...children[0], transform: { position: [1, 2], scale: [1, 2], rotation: 90 }, transformMode: 'live' },
      { ...children[1], transformMode: 'snapshot' },
    ] } };
    writeJson(source, panelWithChild);
    const { manifest, files } = compileScenePackage(project);
    expect(manifest.panels?.[0]).toMatchObject({
      inSurface, transform, transformMode: 'snapshot', nodeTransforms: true, nodeTransformModes: true,
    });
    expect(JSON.parse(String(files.get(manifest.panels![0]!.resource)))).toEqual(panelWithChild);
    expect(manifest.propertyClips?.map(c => c.tracks.map(t => t.target))).toEqual([
      [{ kind: 'panel.position', id: 'card', space: 'travel' }, { kind: 'panel.position', id: 'card', node: 'caption' },
       { kind: 'panel.position', id: 'card', node: 'detail' }, { kind: 'panel.scale', id: 'card' },
       { kind: 'panel.rotation', id: 'card', node: 'caption' }],
      [{ kind: 'panel.position', id: 'card' }, { kind: 'panel.position', id: 'card', node: 'caption' }],
    ]);
    const capabilities = { format: 'domiro.player-check/1', panelAssets: 1, embeddedOverlayPanel: 1 };
    expect(() => validatePlayerCapabilities(JSON.stringify(capabilities), manifest, 'player')).toThrow(/packaged panel transforms/);
    const trackCapabilities = { ...capabilities, panelTransformTracks: 1 };
    expect(() => validatePlayerCapabilities(JSON.stringify(trackCapabilities), manifest, 'player')).toThrow(/live and snapshot panel transform policies/);
    const full = { ...trackCapabilities, panelTransformModes: 1 };
    expect(validatePlayerCapabilities(JSON.stringify(full), manifest, 'player')).toEqual({ includesPanelRuntime: true });
    configure(project, { propertyClips: undefined, presentation: undefined, ui: { panels: [panel] } });
    writeJson(source, { ...definition, root: { ...definition.root, children: [{ ...children[0], transformMode: 'snapshot' }] } });
    const modeOnly = compileScenePackage(project).manifest;
    expect(modeOnly.panels?.[0]).toMatchObject({ nodeTransformModes: true });
    expect(modeOnly.panels?.[0]?.nodeTransforms).toBeUndefined();
    expect(() => validatePlayerCapabilities(JSON.stringify(capabilities), modeOnly, 'player')).toThrow(/live and snapshot panel transform policies/);
  });
});

test('source-free property clip maps the model basis, draw slot and supported panel target', async () => {
  await fixture((root, project, output) => {
    const { clip, rotation, fade, move, binding } = installPropertyFixture(project);
    const preview = compileScenePackage(project);
    const manifest = buildApp(project, output);
    expect(manifest).toEqual(preview.manifest);
    expect(manifest.presentation?.bindings).toEqual([binding]);
    const packed = manifest.propertyClips![0]!;
    expect(packed).toMatchObject({ id: clip.id, duration: clip.duration, tracks: [
      { target: { kind: 'model.rotation', id: 'second', triangleOffset: 12, triangleCount: 12, pivot: [2, 1, -1] }, keys: rotation.keys },
      { target: { kind: 'material.opacity', id: fade.target.material, slot: 2 }, interpolation: 'step', keys: fade.keys },
      ...(process.platform === 'win32' ? [{ target: { kind: 'panel.position', id: move.target.panel }, keys: move.keys }] : []),
    ] });
    const target = packed.tracks[0]!.target;
    if (target.kind !== 'model.rotation') throw Error('missing packed rotation target');
    const expected = [0, -1, 0, 1, 0, 0, 0, 0, 1];
    expected.forEach((entry, index) => expect(target.basis[index]).toBeCloseTo(entry, 10));
    expect(target.parentBasis).toEqual([1, 0, 0, 0, 1, 0, 0, 0, 1]);
    expect(String(preview.files.get(manifest.renderScene!))).toContain('\ntriangle 2 ');
    configure(project, { propertyClips: [{ ...clip, duration: 2 }] });
    expect(compileScenePackage(project).manifest.revision).not.toBe(manifest.revision);
    fs.rmSync(project, { recursive: true });
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const path = join(output, 'app.manifest.json');
    const check = () => Bun.spawnSync([player, '--check-manifest', path], { cwd: root, timeout: 8_000 });
    const accepted = check();
    if (accepted.exitCode !== 0) throw Error(accepted.stderr.toString());
    const capability = JSON.parse(accepted.stdout.toString());
    expect(capability.propertyClips).toBe(1);
    delete capability.propertyClips;
    expect(() => validatePlayerCapabilities(JSON.stringify(capability), manifest, player)).toThrow(/does not validate packaged scene property clips/);
    writeJson(path, { ...manifest, propertyClips: [{ ...packed, tracks: [
      { ...packed.tracks[1], target: { ...packed.tracks[1]!.target, slot: 1 } },
    ] }] });
    const rejected = check();
    expect(rejected.exitCode).not.toBe(0);
    expect(rejected.stderr.toString()).toMatch(/material|opacity/i);
  });
}, 30_000);

test('compound definitions reject unsupported nodes, duplicate channels, and excessive critical paths', async () => {
  let deep: unknown = { op: 'emit', marker: 'done' };
  for (let index = 0; index < 14; index++) deep = { op: 'sequence', children: [deep] };
  const cases: [Record<string, unknown>, RegExp][] = [
    [{ channels: [channel, channel] }, /duplicate channel/],
    [{ lane: 'exclusive' }, /foreground or background/],
    [{ root: { op: 'parallel', children: [] } }, /requires at least one child/],
    [{ root: { op: 'emit', marker: '', payload: {} } }, /unsupported field "payload"/],
    [{ root: { op: 'script' } }, /\.op: expected/],
    [{ root: deep }, /exceeds depth/],
    [{ root: { op: 'parallel', children: Array.from({ length: 256 }, () => ({ op: 'wait', durationMs: 0 })) } }, /exceeds 256 nodes/],
    [{ root: { op: 'sequence', children: [
      { op: 'wait', durationMs: 3_600_000 }, { op: 'wait', durationMs: 1 },
    ] } }, /duration exceeds 3600000/],
  ];
  await fixture((root, project, output) => {
    for (const [patch, error] of cases) {
      installAction(project, { ...compound, plan: { ...compound.plan, ...patch } });
      expect(() => buildApp(project, output)).toThrow(error);
      expect(fs.readdirSync(root)).toEqual(['source']);
    }
    installAction(project, { ...compound, durationMs: 20 });
    expect(() => buildApp(project, output)).toThrow(/unsupported field "durationMs"/);
  });
});

test('public events reject unbound publishers, open payload schemas, and mismatched payloads', async () => {
  await fixture((root, project, output) => {
    installAction(project, compound);
    for (const [patch, error] of [
      [{ publisher: { action: 'rest', marker: 'missing' } }, /exact marker/],
      [{ publisher: { action: 'hidden', marker: 'done' } }, /public tool/],
      [{ payloadSchema: { type: 'object' } }, /additionalProperties: false/],
      [{ payload: { result: 'wrong' } }, /events\[0\].*payload/],
    ] as const) {
      configure(project, { events: { public: [{ ...publicEvent, ...patch }] } });
      expect(() => buildApp(project, output)).toThrow(error);
      expect(fs.readdirSync(root)).toEqual(['source']);
    }
  });
});

test('scoped events require literal session and permission IDs, never payload-selected authority', async () => {
  await fixture((_root, project) => {
    installAction(project, compound);
    const scope = { permission: 'comment.read', session: 'review-1' };
    const apply = (value: unknown) => configure(project, { events: { public: [{ ...publicEvent, scope: value }] } });
    apply(scope);
    expect(compileScenePackage(project).manifest.events?.[0]?.scope).toEqual(scope);
    for (const value of [{...scope, permission:'*'}, {...scope, session:'review-1\n'}, {permission:'comment.read'}, {...scope, field:'conversationId'}]) {
      apply(value);
      expect(() => compileScenePackage(project)).toThrow();
    }
  });
});

test('the bundled CLI builds a standalone data app with only the Host and Player beside it', async () => {
  await fixture((root, project, output) => {
    const suffix = process.platform === 'win32' ? '.exe' : '';
    const isolatedCli = join(root, 'domiro_cli.mjs');
    const dist = resolve(process.env.DOMIRO_APP_TEST_BIN_DIR ?? join(import.meta.dir, '../dist'));
    const compiled = Bun.spawnSync([process.execPath, resolve(import.meta.dir, '../scripts/bundle-v8.ts'), root],
      { cwd: root, timeout: 30_000 });
    if (compiled.exitCode !== 0) throw Error(compiled.stderr.toString());
    for (const binary of ['domiro-host', 'domiro-player']) {
      const result = Bun.spawnSync([process.execPath, isolatedCli, 'build', '--project', project, '--output', output], {
        cwd: root, timeout: 8_000,
      });
      expect(result.exitCode).not.toBe(0);
      expect(result.stderr.toString()).toContain(`${binary}${suffix}`);
      expect(fs.existsSync(output)).toBe(false);
      fs.copyFileSync(join(dist, `${binary}${suffix}`), join(root, `${binary}${suffix}`));
    }
    const result = Bun.spawnSync([process.execPath, isolatedCli, 'build', '--project', project, '--output', output], {
      cwd: root, timeout: 8_000,
    });
    if (result.exitCode !== 0) throw Error(result.stderr.toString());
    const path = join(output, 'app.manifest.json');
    expect(fs.existsSync(join(output, `domiro-render${suffix}`))).toBe(false);
    fs.rmSync(project, { recursive: true });
    for (const binary of ['domiro-host', 'domiro-player']) {
      const checked = Bun.spawnSync([join(output, `${binary}${suffix}`), '--check-manifest', path], { cwd: root, timeout: 8_000 });
      if (checked.exitCode !== 0) throw Error(checked.stderr.toString());
      expect(checked.exitCode).toBe(0);
    }
  });
}, 60_000);

test('visual configuration rejects unknown surfaces and bindings before publication', async () => {
  await fixture((root, project, output) => {
    installAction(project, compound);
    const surface = { id: 'visible', viewport: 'desktop', layer: 'regular',
      extent: { mode: 'fixed', width: 512, height: 256, unit: 'dip' } };
    const binding = { action: 'rest', marker: 'done', op: 'surface.hide', surface: 'visible' };
    for (const [display, bindings, error] of [
      [{ surfaces: [] }, [], /1 to 16 surfaces/],
      [{ surfaces: Array.from({ length: 17 }, () => surface) }, [], /1 to 16 surfaces/],
      [{ surfaces: [surface, surface] }, [], /duplicate surface ID/],
      [{ surfaces: [surface, { ...surface, id: 'other' }] }, [], /duplicate surface viewport/],
      [{ surfaces: [{ ...surface, extent: { ...surface.extent, width: 8 } }] }, [], /16 to 2048 DIP/],
      [{ surfaces: [surface] }, [{ ...binding, surface: 'absent' }], /unknown surface/],
      [{ surfaces: [surface] }, [{ ...binding, marker: 'absent' }], /exact marker/],
      [{ surfaces: [surface] }, [binding, binding], /duplicate surface marker binding/],
    ] as const) {
      configure(project, { display, presentation: { bindings } });
      expect(() => buildApp(project, output)).toThrow(error);
      expect(fs.readdirSync(root)).toEqual(['source']);
    }
  });
});

test('the packaged native host runs the compound action and only explicitly publishes its declared event', async () => {
  await fixture(async (root, project, output) => {
    installAction(project, compound);
    const backgroundFile = 'actions/background.action.json';
    writeJson(join(project, backgroundFile), {
      format: 'domiro.action/1', id: 'background',
      plan: { lane: 'background', channels: [channel], root: { op: 'wait', durationMs: 5_000 } },
    });
    const inputSchema = {
      type: 'object', properties: { labels: { type: 'array', items: { type: 'string' } } },
      required: ['labels'], additionalProperties: false,
    };
    configure(project, {
      actions: { sources: [actionPath, backgroundFile] },
      mcp: { tools: [{ ...publicTool, inputSchema }, { name: 'idle', action: 'background', inputSchema: schema }] },
      events: { public: [publicEvent] },
    });
    const manifest = buildApp(project, output);
    fs.rmSync(project, { recursive: true });
    const windows = process.platform === 'win32';
    const runId = randomUUID();
    const endpoint = windows ? `\\\\.\\pipe\\domiro-pack-${runId}` : join(root, 'run.sock');
    const child = Bun.spawn([
      join(output, windows ? 'domiro-host.exe' : 'domiro-host'),
      '--run', runId, '--endpoint', endpoint, '--manifest', join(output, 'app.manifest.json'),
    ], { cwd: root, stdout: 'ignore', stderr: 'inherit' });
    type Result = {
      loadedRevision?: string;
      cursor: number;
      executionId: string;
      state?: string;
      startedAtMs: number;
      finishedAtMs: number;
      events: { type: string; executionId?: string; marker?: string; tickMs: number; payload?: unknown }[];
    };
    type Reply = { result?: Result; error?: { code: string; message: string } };
    function rpc(method: string, params: object = {}): Promise<Reply> {
      const { promise, resolve, reject } = Promise.withResolvers<Reply>();
      const socket = createConnection(endpoint);
      let response = '';
      socket.setEncoding('utf8');
      socket.on('error', reject);
      socket.on('end', () => reject(Error(`Host closed without responding to ${method}`)));
      socket.setTimeout(2_000, () => socket.destroy(Error(`Timeout waiting for ${method}`)));
      socket.on('connect', () => socket.write(`${JSON.stringify({ id: 1, method, runId, params })}\n`));
      socket.on('data', chunk => {
        response += chunk;
        const end = response.indexOf('\n');
        if (end < 0) return;
        socket.destroy();
        try { resolve(JSON.parse(response.slice(0, end)) as Reply); } catch (error) { reject(error); }
      });
      return promise;
    }
    async function call(method: string, params: object = {}): Promise<Result> {
      const reply = await rpc(method, params);
      if (!reply.result) throw Error(`${method}: ${reply.error?.message ?? 'no result'}`);
      return reply.result;
    }
    try {
      let ready;
      const deadline = performance.now() + 3_000;
      // On Linux the socket is created asynchronously by the exported Host.
      // Avoid connecting to an absent path (Bun 1.3 may surface ENOENT outside the RPC promise).
      while (!ready?.result && performance.now() < deadline) {
        if (child.exitCode !== null) throw Error(`Packaged Host exited (${child.exitCode}) before readiness`);
        if (windows || fs.existsSync(endpoint)) ready = await rpc('runs.status').catch(() => undefined);
        // The native process has its own clock and becomes ready asynchronously.
        if (!ready?.result) await Bun.sleep(25);
      }
      expect(ready?.result?.loadedRevision).toBe(manifest.revision);
      const diagnosticCursor = (await call('runs.watch')).cursor;
      const publicCursor = (await call('runs.connect')).cursor;
      const idle = await call('actions.call', { name: 'idle', arguments: {} });
      expect(idle).toMatchObject({ state: 'running', lane: 'background' });
      const invalid = await rpc('actions.call', { name: 'rest', arguments: { labels: [10] } });
      expect(invalid.error?.code).toBe('invalid_arguments');
      const started = await call('actions.call', { name: 'rest', arguments: { labels: ['not-public'] } });
      expect(started).toMatchObject({ durationMs: 35, lane: 'foreground' });
      const preempted = await call('actions.status', { executionId: idle.executionId });
      expect(preempted).toMatchObject({ state: 'cancelled', cancellation: 'interrupted' });
      let completed;
      const completionDeadline = performance.now() + 2_000;
      while (performance.now() < completionDeadline) {
        completed = await call('actions.status', { executionId: started.executionId });
        if (completed?.state === 'succeeded') break;
        await Bun.sleep(10);
      }
      expect(completed).toMatchObject({ state: 'succeeded', elapsedMs: 35 });
      if (!completed) throw Error('No completion snapshot');
      const { startedAtMs, finishedAtMs } = completed;
      const marks = (await call('runs.watch', { after: diagnosticCursor })).events
        .filter(entry => entry.type === 'execution.marker' && entry.executionId === started.executionId);
      expect(marks.map(entry => [entry.marker, entry.tickMs - startedAtMs]))
        .toEqual([['begin', 0], ['fast', 10], ['slow', 30], ['done', 35]]);
      const visible = (await call('runs.connect', { after: publicCursor })).events;
      expect(visible.map(entry => [entry.type, entry.tickMs, entry.payload]))
        .toEqual([[publicEvent.type, finishedAtMs, publicEvent.payload]]);
      expect(visible[0]).not.toHaveProperty('marker');
      expect(visible[0]).not.toHaveProperty('executionId');
      expect((await call('runs.stop')).state).toBe('stopping');
    } finally {
      if (child.exitCode === null) child.kill();
      await child.exited;
    }
  });
}, 15_000);

function importMotionFixture(root: string) {
    const source = join(root, 'motion.gltf');
    const data = Buffer.alloc(94);
    // POSITION, morph POSITION, time keys, weight keys for a single triangle.
    [0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 2, 0, 1]
      .forEach((value, index) => data.writeFloatLE(value, index * 4));
    [0, 1, 2].forEach((value, index) => data.writeUInt16LE(value, 88 + index * 2));
    fs.writeFileSync(join(root, 'motion.bin'), data);
    writeJson(source, {
      asset: { version: '2.0' }, buffers: [{ uri: 'motion.bin', byteLength: data.length }],
      bufferViews: [[0, 36], [36, 36], [72, 8], [80, 8], [88, 6]].map(([byteOffset, byteLength]) => ({
        buffer: 0, byteOffset, byteLength,
      })),
      accessors: [
        { bufferView: 0, componentType: 5126, count: 3, type: 'VEC3', min: [0, 0, 0], max: [1, 1, 0] },
        { bufferView: 1, componentType: 5126, count: 3, type: 'VEC3', min: [0, 0, 0], max: [1, 0, 0] },
        { bufferView: 2, componentType: 5126, count: 2, type: 'SCALAR', min: [0], max: [2] },
        { bufferView: 3, componentType: 5126, count: 2, type: 'SCALAR' },
        { bufferView: 4, componentType: 5123, count: 3, type: 'SCALAR' },
      ],
      nodes: [{ mesh: 0 }], scenes: [{ nodes: [0] }], scene: 0,
      meshes: [{ primitives: [{ attributes: { POSITION: 0 }, indices: 4, targets: [{ POSITION: 1 }] }], weights: [0.25] }],
      animations: [{ samplers: [{ input: 2, output: 3 }], channels: [{ sampler: 0, target: { node: 0, path: 'weights' } }] }],
    });
    return importGltf(source, join(root, 'imported')).projectRoot;
}

test('only the exact deformed mesh with authored normals requires native skinned-normal support', async () => {
  await fixture((root) => {
    const project = importMotionFixture(root);
    const doc = JSON.parse(fs.readFileSync(join(project, 'domiro.project.json'), 'utf8'));
    const [binding] = doc.deformation;
    const [original] = binding.skins;
    const scene = JSON.parse(fs.readFileSync(join(project, doc.application.entryScene), 'utf8'));
    const modelPath = join(project, scene.instances[0].model);
    const model = JSON.parse(fs.readFileSync(modelPath, 'utf8'));
    const mesh = JSON.parse(fs.readFileSync(join(project, original.mesh), 'utf8'));
    const skin = JSON.parse(fs.readFileSync(join(project, original.skin), 'utf8'));
    const second = { mesh: 'second.mesh.json', skin: 'second.skin.json' };
    const staticMesh = 'static.mesh.json';
    const authored = structuredClone(mesh);
    for (const corner of authored.faces[0].corners) corner.normal = [1, 0, 0];
    writeJson(join(project, second.mesh), mesh);
    writeJson(join(project, second.skin), { ...skin, mesh: second.mesh });
    writeJson(join(project, staticMesh), authored);
    writeJson(modelPath, { ...model, meshes: [...model.meshes, second.mesh, staticMesh] });
    configure(project, { deformation: [{ ...binding, skins: [...binding.skins, second] }] });

    const oldPlayer = { format: 'domiro.player-check/1', poseAssets: 1, renderScene: 1 };
    const staticOnly = compileScenePackage(project).manifest;
    expect(staticOnly.deformation?.some(row => row.skinnedNormals)).toBe(false);
    validatePlayerCapabilities(JSON.stringify(oldPlayer), staticOnly, 'old player');

    writeJson(join(project, original.mesh), authored);
    const { manifest, files } = compileScenePackage(project);
    const [withNormals, withoutNormals] = manifest.deformation!;
    expect(withNormals).toMatchObject({ mesh: original.mesh, skinnedNormals: true });
    expect(withoutNormals).toMatchObject({ mesh: second.mesh });
    expect(withoutNormals).not.toHaveProperty('skinnedNormals');
    expect(JSON.parse(String(files.get(withNormals.resource))).mesh.vertices[0].normal).toEqual([1, 0, 0]);
    expect(() => validatePlayerCapabilities(JSON.stringify(oldPlayer), manifest, 'old player')).toThrow(/packaged skinned normals/);
    expect(() => validatePlayerCapabilities(JSON.stringify({ ...oldPlayer, skinnedNormals: true }), manifest, 'invalid player'))
      .toThrow(/packaged skinned normals/);
    validatePlayerCapabilities(JSON.stringify({ ...oldPlayer, skinnedNormals: 1 }), manifest, 'updated player');
  });
});

test('authored rig gravity and damping reject values outside the simulation budget', async () => {
  await fixture((root) => {
    const project = importMotionFixture(root);
    const doc = JSON.parse(fs.readFileSync(join(project, 'domiro.project.json'), 'utf8'));
    const [binding] = doc.deformation;
    const { instance } = binding;
    const mesh = binding.skins[0].mesh;
    const face = JSON.parse(fs.readFileSync(join(project, mesh), 'utf8')).faces[0].id;
    const rig = { instance, mesh, bodies: [{ id: 'body', joint: 'joint-identity', mass: 1, inertia: [1, 1, 1] }], joints: [] };
    const compile = (settings: Record<string, unknown>) => {
      configure(project, { interaction: {
        rigs: [{ ...rig, ...settings }],
        grabs: [{ instance, mesh, face, mode: 'rig', body: 'body', point: [0, 0, 0] }],
      } });
      return compileScenePackage(project).manifest.interaction!.rigs![0]!;
    };
    expect(compile({ gravity: [-1000, 0, 1000], dampingPerSecond: 1000 })).toMatchObject({
      gravity: [-1000, 0, 1000], dampingPerSecond: 1000,
    });
    expect(compile({ gravity: [0, 0, 0], dampingPerSecond: 0 })).toMatchObject({ gravity: [0, 0, 0], dampingPerSecond: 0 });
    for (const gravity of [[0, 1], [0, 0, 1000.01], [-1000.01, 0, 0], [0, '1', 0], [Infinity, 0, 0]]) {
      expect(() => compile({ gravity })).toThrow(/\.gravity/);
    }
    for (const dampingPerSecond of [-0.01, 1000.01, '5', Infinity]) {
      expect(() => compile({ dampingPerSecond })).toThrow(/\.dampingPerSecond/);
    }
  });
});

test('an imported deformation shares pose bytes but keeps separate replacement slots, and panels survive source deletion', async () => {
  await fixture((root, _project, output) => {
    const project = importMotionFixture(root);
    const projectDoc = JSON.parse(fs.readFileSync(join(project, 'domiro.project.json'), 'utf8'));
    const entry = join(project, projectDoc.application.entryScene);
    const scene = JSON.parse(fs.readFileSync(entry, 'utf8'));
    const [original] = scene.instances;
    scene.instances.push({ ...original, id: 'static', transform: { translation: [2, 0, 0] } });
    scene.instances.push({ ...original, id: 'another', transform: { translation: [4, 0, 0] } });
    writeJson(entry, scene);
    // Source declaration order is not draw order.
    const [deformation] = projectDoc.deformation;
    const mesh = deformation.skins[0].mesh;
    const meshSource = JSON.parse(fs.readFileSync(join(project, mesh), 'utf8'));
    const face = meshSource.faces[0].id;
    const panelSource = fs.readFileSync(resolve(import.meta.dir, '../ui-panel/example.panel.json'), 'utf8');
    fs.writeFileSync(join(project, 'editor.panel.json'), panelSource);
    installAction(project, compound);
    configure(project, {
      deformation: [{ ...deformation, instance: 'another' }, deformation],
      interaction: {
        rigs: [{
          instance: 'another', mesh, bodies: [{ id: 'clickBody', joint: 'joint-identity', mass: 1, inertia: [1, 1, 1] }],
          joints: [],
        }],
        grabs: [{ instance: 'another', mesh, face, mode: 'rig', body: 'clickBody', point: [0, 0, 0] }],
      },
      ui: { panels: [{ id: 'workNote', source: 'editor.panel.json' }] },
      presentation: { bindings: [
        { action: 'rest', marker: 'begin', op: 'animation.play', instance: original.id, clip: 'animation-0' },
        { action: 'rest', marker: 'done', op: 'panel.show', panel: 'workNote' },
      ] },
    });
    const manifest = buildApp(project, output);
    const preview = compileScenePackage(project);
    expect(preview.manifest.revision).toBe(manifest.revision);
    expect([...preview.files.keys()]).toEqual([
      'scene.tri', manifest.deformation![0]!.resource, manifest.panels![0]!.resource, 'app.manifest.json',
    ]);
    for (const [file, content] of preview.files) expect(fs.readFileSync(join(output, file)).equals(Buffer.from(
      typeof content === 'string' ? Buffer.from(content, 'utf8') : content,
    ))).toBe(true);
    const [other, first] = manifest.deformation!;
    expect([other, first].map(row => [row!.instance, row!.triangleOffset, row!.triangleCount])).toEqual([
      ['another', 2, 1], [original.id, 0, 1],
    ]);
    expect(manifest.interaction?.grabs).toEqual([{
      instance: 'another', mesh, face, mode: 'rig', body: 'clickBody', point: [0, 0, 0], ranges: [{ offset: 2, count: 1 }],
    }]);
    expect(other!.resource).toBe(first!.resource);
    expect(other!.transform[3]).toBe(4);
    const rows = fs.readFileSync(join(output, 'scene.tri'), 'utf8').trimEnd().split('\n').slice(1);
    expect(rows.map(row => Number(row.split(' ')[0]))).toEqual([0, 2, 4]);
    expect(manifest.events).toBeUndefined();
    expect(manifest.tools.map(tool => tool.name)).toEqual(['rest']);
    const [panel] = manifest.panels!;
    const payload = `panel-${createHash('sha256').update(panelSource).digest('hex')}.json`;
    expect(panel).toEqual({ id: 'workNote', resource: payload });

    fs.writeFileSync(join(project, 'editor.panel.json'), panelSource.replace('Work note — Enter or Save', 'Edited label'));
    const revised = buildApp(project, join(root, 'revised'));
    expect(revised.revision).not.toBe(manifest.revision);
    expect(revised.deformation![0]!.resource).toBe(other!.resource);
    fs.rmSync(project, { recursive: true });
    fs.rmSync(join(root, 'motion.gltf'));
    fs.rmSync(join(root, 'motion.bin'));
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const check = () => Bun.spawnSync([player, '--check-manifest', join(output, 'app.manifest.json')], { cwd: root });
    const verified = check();
    if (verified.exitCode !== 0) throw Error(verified.stderr.toString());
    expect(JSON.parse(verified.stdout.toString())).toMatchObject({
      format: 'domiro.player-check/1', poseAssets: 1, panelAssets: 1,
    });
    fs.rmSync(join(output, payload));
    expect(check().exitCode).not.toBe(0);
  });
}, 20_000);

function packageRun(root: string, output: string, runtime: 'desktop' | 'headless' = 'desktop') {
  const runId = randomUUID();
  const windows = process.platform === 'win32';
  const endpoint = windows ? `\\\\.\\pipe\\domiro-pack-${runId}` : join(root, 'run.sock');
  const binary = `${runtime === 'desktop' ? 'domiro-player' : 'domiro-host'}${windows ? '.exe' : ''}`;
  const child = Bun.spawn([join(output, binary), '--run', runId, '--endpoint', endpoint,
    '--manifest', join(output, 'app.manifest.json')], { cwd: root, stdout: 'ignore', stderr: 'inherit' });
  // The Linux host binds this private endpoint after startup, not at spawn.
  function rpc(method: string, params: object = {}): Promise<{
    result?: { executionId?: string; state?: string; cursor?: number; events?: unknown[]; elapsedMs?: number; durationMs?: number }; error?: { code: string };
  }> {
    if (!windows && !fs.existsSync(endpoint)) return Promise.reject(Error(`Run endpoint is not ready: ${endpoint}`));
    return new Promise((resolve, reject) => {
      const socket = createConnection(endpoint);
      let input = '';
      socket.setEncoding('utf8');
      socket.on('error', reject);
      socket.on('end', () => reject(Error(`No reply to ${method}`)));
      socket.setTimeout(1_000, () => socket.destroy(Error(`Timeout: ${method}`)));
      socket.on('connect', () => socket.write(`${JSON.stringify({ id: 1, runId, method, params })}\n`));
      socket.on('data', chunk => {
        input += chunk;
        const end = input.indexOf('\n');
        if (end === -1) return;
        socket.destroy();
        try { resolve(JSON.parse(input.slice(0, end))); } catch (error) { reject(error); }
      });
    });
  }
  async function until<T>(read: () => T | Promise<T>, ready: (value: T) => boolean, label: string): Promise<T> {
    const limit = performance.now() + 5_000;
    do {
      if (child.exitCode !== null) throw Error(`Player exited (${child.exitCode}) before ${label}`);
      const value = await read();
      if (ready(value)) return value;
      await Bun.sleep(20);
    } while (performance.now() < limit);
    throw Error(`Timed out waiting for ${label}`);
  }
  return { child, rpc, until };
}

function installPoseControls(project: string) {
  const asset = JSON.parse(fs.readFileSync(resolve(import.meta.dir, '../animation/example/graph.pose.json'), 'utf8'));
  const mesh = 'meshes/arm.mesh.json';
  const model = 'models/desk.model.json';
  // The morph remains editable even when no authored animation has a channel for it.
  for (const clip of Object.values(asset.clips) as Record<string, unknown>[]) delete clip.morphWeights;
  writeJson(join(project, mesh), {
    format: 'domiro.mesh/1',
    vertices: asset.mesh.vertices.map(({ sourceVertexId, uv: _uv, ...vertex }: any) => ({ id: sourceVertexId, ...vertex })),
    faces: asset.mesh.triangles.map(({ faceId, indices }: any) => ({
      id: faceId, corners: indices.map((i: number) => ({ vertex: asset.mesh.vertices[i].sourceVertexId, uv: asset.mesh.vertices[i].uv })),
    })),
  });
  writeJson(join(project, model), { format: 'domiro.model/1', meshes: [mesh] });
  writeJson(join(project, 'rig-source-only.json'), asset.rig);
  writeJson(join(project, 'skin-source-only.json'), { ...asset.skin, mesh });
  const clips = Object.fromEntries(Object.entries(asset.clips).map(([name, clip]) => {
    const path = `private-clip-source-${name}.json`;
    writeJson(join(project, path), clip);
    return [name, path];
  }));
  const instance = 'desk-01';
  const deformation = { instance, rig: 'rig-source-only.json', skins: [{ mesh, skin: 'skin-source-only.json' }],
    clips, restClip: asset.restClip, graph: asset.graph, ik: asset.ik };
  installAction(project, compound);
  const vec3 = { type: 'array', items: { type: 'number' }, minItems: 3, maxItems: 3 };
  const inputSchema = { type: 'object', additionalProperties: false, properties: {
    flag: { type: 'boolean' }, weight: { type: 'number' }, target: vec3, pole: vec3,
    loose: { type: 'array', items: { type: 'number' } }, optionalWeight: { type: 'number' },
  }, required: ['flag', 'weight', 'target', 'pole', 'loose'] };
  const tools = ['parameter', 'morph', 'clearMorph', 'ik', 'clearIK'].map(name => ({ ...publicTool, name,
    inputSchema: name.startsWith('clear') ? schema : inputSchema }));
  const bindings = ([
    { action: 'parameter', op: 'animation.parameter', parameter: 'go', valueFrom: 'flag' },
    { action: 'morph', op: 'animation.morph', morph: 'lift', weightFrom: 'weight' },
    { action: 'clearMorph', op: 'animation.morph', morph: 'lift', clear: true },
    { action: 'ik', op: 'animation.ik', ik: 'reach', targetFrom: 'target', poleFrom: 'pole' },
    { action: 'clearIK', op: 'animation.ik', ik: 'reach', clear: true },
  ] as const).map(row => ({ ...row, instance, marker: 'done' }));
  configure(project, { deformation: [deformation], mcp: { tools }, presentation: { bindings } });
  return { deformation, bindings, mesh, asset };
}

test('a rig grant targets one named body mesh, not every skin of the model', async () => {
  await fixture((_root, project, output) => {
    const { mesh, asset, deformation } = installPoseControls(project);
    const shirt = 'meshes/shirt.mesh.json';
    fs.copyFileSync(join(project, mesh), join(project, shirt));
    writeJson(join(project,'models/desk.model.json'), { format:'domiro.model/1', meshes:[shirt,mesh] });
    writeJson(join(project,'shirt.skin.json'), { ...asset.skin, mesh:shirt });
    const rig = { instance:deformation.instance, mesh, bodies:[{id:'grip',joint:'hand',mass:1,inertia:[1,1,1]}], joints:[] };
    const grab = { instance:deformation.instance, mesh, face:asset.mesh.triangles[0].faceId, mode:'rig', body:'grip', point:[0,0,0] };
    configure(project, { deformation:[{...deformation, skins:[...deformation.skins,{mesh:shirt,skin:'shirt.skin.json'}]}],
      interaction:{ rigs:[rig], grabs:[grab] } });
    const manifest=buildApp(project, output);
    const selected=manifest.deformation!.find(row=>row.mesh===mesh)!;
    expect(manifest.interaction!.grabs[0]!.ranges[0]!.offset).toBe(selected.triangleOffset);
    expect(selected.triangleOffset).toBeGreaterThan(0);
    configure(project, { interaction:{rigs:[rig],grabs:[{...grab,mesh:shirt}]} });
    expect(()=>compileScenePackage(project)).toThrow(/rig grab must reference a declared rig on the selected mesh/);
    configure(project, { interaction:{rigs:[rig,{...rig,mesh:shirt}],grabs:[grab]} });
    expect(()=>compileScenePackage(project)).toThrow(/duplicate interactive rig instance/);
    fs.rmSync(project, {recursive:true});
    const exe=join(output, process.platform==='win32'?'domiro-player.exe':'domiro-player');
    const run=Bun.spawnSync([exe,'--check-manifest',join(output,'app.manifest.json')], {timeout:8000});
    if(run.exitCode!==0)throw Error(run.stderr.toString());
    expect(JSON.parse(run.stdout.toString())).toMatchObject({poseAssets:1,interaction:1});
  });
});

function clipWaitProject(root: string) {
  const project = join(root, 'clip-wait');
  makeCardProject(project, 'result', 'motion-only');
  const clipPath = join(project, 'offer.clip.json');
  const clip = { ...JSON.parse(fs.readFileSync(clipPath, 'utf8')), markers: [{ time: 0.35, name: 'arrived' }] };
  writeJson(clipPath, clip);
  const node = { op: 'playUntilMarker', instance: 'courier', clip: 'offer', marker: 'arrived', timeoutMs: 2000 };
  const emit = { op: 'emit', marker: 'release' };
  const install = (root: unknown) => installAction(project, { ...compound, plan: { lane: 'foreground', channels: [], root } });
  const marker = join(project, 'domiro.project.json');
  const authored = JSON.parse(fs.readFileSync(marker, 'utf8'));
  const binding = { action: publicTool.name, marker: emit.marker, op: 'panel.show', panel: authored.ui.panels[0].id };
  install({ op: 'sequence', children: [node, emit] });
  configure(project, { events: undefined, propertyClips: undefined, presentation: { bindings: [binding] } });
  return { project, clip, clipPath, node, emit, install, binding, authored };
}

test('clip waits resolve compiled timelines and cannot publish awaited markers as emit nodes', async () => {
  await fixture(root => {
    const { project, clip, clipPath, node, emit, install, binding, authored } = clipWaitProject(root);
    for (const [wait, diagnostic] of [
      [{ ...node, instance: 'missing' }, /unknown deformable instance/],
      [{ ...node, clip: 'missing' }, /unknown clip/],
      [{ ...node, marker: 'missing' }, /unknown clip marker/],
      [{ ...node, timeoutMs: 0 }, /timeoutMs/],
      [{ ...node, timeoutMs: 3_600_001 }, /timeoutMs/],
      [{ ...node, timeoutMs: 1.5 }, /timeoutMs/],
      [{ ...node, loop: false }, /unsupported field "loop"/],
      [{ op: 'parallel', children: [node, { op: 'sequence', children: [node] }] }, /parallel clip waits compete/],
      [{ op: 'sequence', children: [{ ...node, timeoutMs: 3_600_000 }, { op: 'wait', durationMs: 1 }] }, /action duration exceeds/],
    ] as const) {
      install({ op: 'sequence', children: [wait, emit] });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    install({ op: 'sequence', children: [node, emit] });
    configure(project, { presentation: { bindings: [{ ...binding, marker: 'arrived' }] } });
    expect(() => compileScenePackage(project)).toThrow(/exact marker emitted by its plan/);
    configure(project, { presentation: { bindings: [binding] } });
    writeJson(clipPath, { ...clip, markers: [...clip.markers, ...clip.markers] });
    expect(() => compileScenePackage(project)).toThrow(/duplicate clip marker at the same time/);

    // Distinct staged meshes have separate content-addressed pose resources, even with shared clips.
    const mesh = 'second.mesh.json';
    fs.copyFileSync(join(project, 'arm.mesh.json'), join(project, mesh));
    writeJson(join(project, 'arm.model.json'), { format: 'domiro.model/1', meshes: ['arm.mesh.json', mesh] });
    const skin = JSON.parse(fs.readFileSync(join(project, 'arm.skin.json'), 'utf8'));
    writeJson(join(project, 'second.skin.json'), { ...skin, mesh });
    const [pose] = authored.deformation;
    configure(project, { deformation: [{ ...pose, skins: [...pose.skins, { mesh, skin: 'second.skin.json' }] }] });
    writeJson(clipPath, clip);
    const packed = compileScenePackage(project);
    expect(packed.manifest.deformation?.map(row => row.mesh)).toEqual(['arm.mesh.json', mesh]);
    expect(packed.manifest.tools).toContainEqual(expect.objectContaining({ plan: expect.objectContaining({
      root: { op: 'sequence', children: [node, emit] },
    }) }));
  });
});

function clipTransportProject(root: string) {
  const { project, install, authored } = clipWaitProject(root);
  const mesh = 'second.mesh.json';
  fs.copyFileSync(join(project, 'arm.mesh.json'), join(project, mesh));
  writeJson(join(project, 'arm.model.json'), { format: 'domiro.model/1', meshes: ['arm.mesh.json', mesh] });
  const skin = JSON.parse(fs.readFileSync(join(project, 'arm.skin.json'), 'utf8'));
  writeJson(join(project, 'second.skin.json'), { ...skin, mesh });
  const [pose] = authored.deformation;
  configure(project, { deformation: [{ ...pose, skins: [...pose.skins, { mesh, skin: 'second.skin.json' }] }] });
  const target = { action: publicTool.name, instance: 'courier', clip: 'offer' };
  const bindings = [
    { ...target, marker: 'start', op: 'animation.play' },
    { ...target, marker: 'pause', op: 'animation.pause' },
    { ...target, marker: 'resume', op: 'animation.resume' },
    { ...target, marker: 'seek', op: 'animation.seek', seconds: 0.5 },
    { ...target, marker: 'rate', op: 'animation.rate', rate: 2 },
  ] satisfies [Binding, ...Binding[]];
  install({ op: 'sequence', children: bindings.map(({ marker }) => ({ op: 'emit', marker })) });
  configure(project, { presentation: { bindings } });
  return { project, install, bindings };
}

test('clip transport requires explicit marker, exact target, closed fields and bounded literals', async () => {
  await fixture(root => {
    const { project, install, bindings } = clipTransportProject(root);
    const [, pause, resume, seek, rate] = bindings;
    for (const [binding, diagnostic] of [
      [{ ...pause, instance: 'missing' }, /unknown deformable instance/],
      [{ ...pause, clip: 'missing' }, /not available on every bound mesh/],
      [{ ...pause, instance: 'courier\n' }, /portable ASCII identifier/],
      [{ ...resume, marker: 'arrived' }, /exact marker emitted/],
      [{ ...resume, rate: 1 }, /unsupported field "rate"/],
      [{ ...seek, seconds: '0.5' }, /seconds.*\[0, 1\]/],
      [{ ...seek, seconds: -0.01 }, /seconds.*\[0, 1\]/],
      [{ ...seek, seconds: 1.01 }, /seconds.*\[0, 1\]/],
      [{ ...seek, seconds: undefined }, /seconds.*\[0, 1\]/],
      [{ ...rate, rate: 0.124 }, /rate.*\[0.125, 8\]/],
      [{ ...rate, rate: 8.1 }, /rate.*\[0.125, 8\]/],
      [{ ...rate, rate: null }, /rate.*\[0.125, 8\]/],
    ] as const) {
      configure(project, { presentation: { bindings: [binding] } });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    const boundary = [
      { ...seek, marker: 'first', seconds: 0 }, { ...seek, marker: 'last', seconds: 1 },
      { ...rate, marker: 'slow', rate: 0.125 }, { ...rate, marker: 'fast', rate: 8 },
    ];
    install({ op: 'sequence', children: boundary.map(({ marker }) => ({ op: 'emit', marker })) });
    configure(project, { presentation: { bindings: boundary } });
    expect(compileScenePackage(project).manifest.presentation?.bindings).toEqual(boundary);
  });
});

test('source-free clip transport validates staged target and common duration', async () => {
  await fixture((root, _project, output) => {
    const { project, bindings } = clipTransportProject(root);
    const manifest = buildApp(project, output);
    expect(manifest.presentation?.bindings).toEqual(bindings);
    fs.rmSync(project, { recursive: true });
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const path = join(output, 'app.manifest.json');
    const check = () => Bun.spawnSync([player, '--check-manifest', path], { cwd: root, timeout: 8_000 });
    const accepted = check();
    if (accepted.exitCode !== 0) throw Error(accepted.stderr.toString());
    const capability = JSON.parse(accepted.stdout.toString());
    expect(capability.clipTransport).toBe(1);
    delete capability.clipTransport;
    expect(() => validatePlayerCapabilities(JSON.stringify(capability), manifest, player)).toThrow(/packaged clip transport/);
    const reject = (diagnostic: RegExp) => {
      const result = check();
      expect(result.exitCode).not.toBe(0);
      expect(result.stderr.toString()).toMatch(diagnostic);
    };
    const original = fs.readFileSync(path, 'utf8');
    for (const [replacement, diagnostic] of [
      [{ ...bindings[1], instance: 'missing' }, /clip transport requires matching duration/],
      [{ ...bindings[3], seconds: 1.25 }, /clip seek outside duration/],
      [{ ...bindings[4], rate: 0 }, /clip rate.*\[0.125,8\]/],
    ] as const) {
      writeJson(path, { ...manifest, presentation: { bindings: bindings.map(row => row.marker === replacement.marker ? replacement : row) } });
      reject(diagnostic);
    }
    fs.writeFileSync(path, original);
    const resource = join(output, manifest.deformation![1]!.resource);
    const altered = JSON.parse(fs.readFileSync(resource, 'utf8'));
    altered.clips.offer.duration = 2;
    writeJson(resource, altered);
    reject(/clip transport requires matching duration/);
  });
}, 30_000);

test('source-free clip wait packages attest native support and headless fails closed', async () => {
  await fixture(async (root, _project, output) => {
    const { project } = clipWaitProject(root);
    const manifest = buildApp(project, output);
    fs.rmSync(project, { recursive: true });
    const exe = process.platform === 'win32' ? '.exe' : '';
    const player = join(output, `domiro-player${exe}`);
    const manifestPath = join(output, 'app.manifest.json');
    const check = () => Bun.spawnSync([player, '--check-manifest', manifestPath], { cwd: root, timeout: 8_000 });
    const checked = check();
    if (checked.exitCode !== 0) throw Error(checked.stderr.toString());
    const capabilities = JSON.parse(checked.stdout.toString());
    expect(capabilities).toMatchObject({ clipMarkerActions: 1 });
    delete capabilities.clipMarkerActions;
    expect(() => validatePlayerCapabilities(JSON.stringify(capabilities), manifest, player)).toThrow(/does not support packaged clip marker actions/);
    const resource = join(output, manifest.deformation![0]!.resource);
    const originalPose = fs.readFileSync(resource, 'utf8');
    const altered = JSON.parse(originalPose);
    altered.clips.offer.markers = [];
    writeJson(resource, altered);
    const rejected = check();
    expect(rejected.exitCode).not.toBe(0);
    expect(rejected.stderr.toString()).toMatch(/missing awaited clip marker/);
    fs.writeFileSync(resource, originalPose);
    const { child, rpc, until } = packageRun(root, output, 'headless');
    try {
      await until(() => rpc('runs.status').catch(() => undefined), reply => reply?.result?.state === 'ready', 'Host readiness');
      expect((await rpc('actions.call', { name: publicTool.name, arguments: {} })).error?.code).toBe('presentation_unavailable');
      expect((await rpc('runs.stop')).result?.state).toBe('stopping');
    } finally {
      if (child.exitCode === null) child.kill();
      await child.exited;
    }
    if (process.platform !== 'win32' || process.env.DOMIRO_PANEL_DESKTOP_TEST !== '1') return;
    const desktop = packageRun(root, output);
    try {
      await desktop.until(() => desktop.rpc('runs.status').catch(() => undefined),
        reply => reply?.result?.state === 'ready', 'Player readiness');
      const after = (await desktop.rpc('runs.watch')).result?.cursor;
      if (after === undefined) throw Error('missing diagnostic cursor');
      const invokedAt = performance.now();
      const started = await desktop.rpc('actions.call', { name: publicTool.name, arguments: {} });
      const executionId = started.result?.executionId;
      if (!executionId) throw Error(started.error?.code ?? 'missing executionId');
      await desktop.until(() => desktop.rpc('actions.status', { executionId }),
        reply => reply.result?.state === 'succeeded', 'clip marker plan completion');
      expect(performance.now() - invokedAt).toBeGreaterThanOrEqual(300);
      const diagnostics = (await desktop.rpc('runs.watch', { after })).result?.events ?? [];
      expect(diagnostics.filter((event): event is { marker: string } => {
        const row = event as { type?: string; executionId?: string; marker?: string };
        return row.type === 'execution.marker' && row.executionId === executionId && typeof row.marker === 'string';
      }).map(event => event.marker)).toEqual(['release']);
      expect((await desktop.rpc('runs.stop')).result?.state).toBe('stopping');
    } finally {
      if (desktop.child.exitCode === null) desktop.child.kill();
      await desktop.child.exited;
    }
  });
}, 30_000);

test('removed panel motion ops point authors to property tracks', async () => {
  await fixture((_root, project) => {
    const diagnostic = /was removed; author panel transform tracks in propertyClips/;
    installAction(project, { ...compound, plan: { ...compound.plan, root: {
      op: 'sequence', children: [{ op: 'flyPanel', panel: 'panel', marker: 'arrival', timeoutMs: 1000 }],
    } } });
    expect(() => compileScenePackage(project)).toThrow(diagnostic);
    installAction(project, compound);
    for (const op of ['panel.toss', 'panel.flight']) {
      configure(project, { presentation: { bindings: [{ action: 'rest', marker: 'done', op, panel: 'panel', durationMs: 15 }] } });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
  });
});

test('joint chains package without pointer grants and validate indexed spring fields', async () => {
  await fixture((_root, project) => {
    const { mesh } = installPoseControls(project);
    const chain = { instance: 'desk-01', mesh, joints: ['shoulder', 'elbow', 'hand'] };
    configure(project, { interaction: { hairChains: [chain] } });
    expect(() => compileScenePackage(project)).toThrow(/unsupported field "hairChains"/);
    configure(project, { interaction: undefined, jointChains: [chain] });
    const packed = compileScenePackage(project).manifest;
    expect(packed.interaction).toBeUndefined();
    expect(packed.jointChains).toEqual([chain]);
    const single = { ...chain, joints: ['hand'], tip: [0.02, 0, 0], stiffness: 0 } satisfies JointChain;
    configure(project, { jointChains: [single] });
    expect(compileScenePackage(project).manifest.jointChains).toEqual([single]);
    for (const [patch, diagnostic] of [
      [{ joints: ['hand'] }, /jointChains\[0\]\.joints: .*without tip/],
      [{ joints: ['hand','hand'] }, /jointChains\[0\]\.joints: .*distinct joints/],
      [{ maxSwingRadians: 4 }, /jointChains\[0\]\.maxSwingRadians:/],
      [{ gravity: [0, -9] }, /jointChains\[0\]\.gravity:/],
      [{ instance: 'absent' }, /jointChains\[0\]: unknown deformed mesh occurrence/],
      [{ tip: null }, /jointChains\[0\]\.tip: expected three finite components/],
      [{ tip: [1e-7, 0, 0] }, /jointChains\[0\]\.tip: local offset length/],
      [{ tip: [10000, 1, 0] }, /jointChains\[0\]\.tip: local offset length/],
      [{ stiffness: -1 }, /jointChains\[0\]\.stiffness: .*0, 10000/],
      [{ stiffness: 10001 }, /jointChains\[0\]\.stiffness: .*0, 10000/],
      [{ stiffness: '3' }, /jointChains\[0\]\.stiffness: .*finite number/],
      [{ stiffnessPerSecond: 1 }, /jointChains\[0\]: unsupported field "stiffnessPerSecond"/],
    ] as const) {
      configure(project, { jointChains: [{ ...chain, ...patch }] });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
  });
});

test('joint chain spring fields require numeric attestation without affecting legacy chains', async () => {
  await fixture((_root, project) => {
    const { mesh } = installPoseControls(project);
    const chain = { instance: 'desk-01', mesh, joints: ['shoulder', 'elbow', 'hand'] };
    configure(project, { jointChains: [chain], mcp: undefined, presentation: undefined, actions: undefined });
    const { manifest } = compileScenePackage(project);
    const oldPlayer = { format: 'domiro.player-check/1', poseAssets: 1, jointChains: 1, renderScene: 1 };
    expect(validatePlayerCapabilities(JSON.stringify(oldPlayer), manifest, 'old player')).toEqual({ includesPanelRuntime: false });
    const diagnostic = /does not support packaged joint chain springs/;
    for (const field of [{ tip: [0.02, 0, 0] as [number, number, number] }, { stiffness: 0 }, { motion: { translation: 'sway' } }]) {
      const candidate = { ...manifest, jointChains: [{ ...chain, ...field }] };
      expect(() => validatePlayerCapabilities(JSON.stringify(oldPlayer), candidate, 'old player')).toThrow(diagnostic);
      expect(() => validatePlayerCapabilities(JSON.stringify({ ...oldPlayer, jointChainSprings: true }), candidate, 'bad player'))
        .toThrow(diagnostic);
      expect(() => validatePlayerCapabilities(JSON.stringify({ ...oldPlayer, jointChainSprings: '1' }), candidate, 'bad player'))
        .toThrow(diagnostic);
      expect(validatePlayerCapabilities(JSON.stringify({ ...oldPlayer, jointChainSprings: 1 }), candidate, 'new player'))
        .toEqual({ includesPanelRuntime: false });
    }
  });
});

test('joint chain motion checks exact project shaderGlobals and a shared occurrence frame', async () => {
  await fixture((_root, project) => {
    const { mesh } = installPoseControls(project);
    const chain = { instance: 'desk-01', mesh, joints: ['hand'], tip: [0.02, 0, 0] } satisfies JointChain;
    const other = { ...chain, joints: ['elbow'] };
    const motion = { translation: 'swayOffset', rotation: 'swayOrientation' };
    const shaderGlobals = { swayOffset: { type: 'vec3', value: [0, 0, 0] }, swayOrientation: { type: 'vec4', value: [0, 0, 0, 2] } };
    configure(project, { shaderGlobals });
    for (const [value, diagnostic] of [
      [null, /jointChains\[0\]\.motion: expected an object/],
      [{ pivot: [0,0,0] }, /jointChains\[0\]\.motion: expected translation or rotation/],
      [{ ...motion, position: 'swayOffset' }, /jointChains\[0\]\.motion: unsupported field "position"/],
      [{ translation: 'swayoffset' }, /jointChains\[0\]\.motion.translation: .*vec3 uniform/],
      [{ translation: 'swayOrientation' }, /jointChains\[0\]\.motion.translation: .*vec3 uniform/],
      [{ rotation: 'swayOffset' }, /jointChains\[0\]\.motion.rotation: .*vec4 uniform/],
      [{ ...motion, pivot: [0, 0, 10001] }, /jointChains\[0\]\.motion.pivot: .*10000/],
    ] as const) {
      configure(project, { jointChains: [{ ...chain, motion: value }] });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    for (const frame of [undefined, { ...motion, pivot: [0,1,0] }, { translation: motion.translation }]) {
      configure(project, { jointChains: [{ ...chain, motion }, { ...other, motion: frame }] });
      expect(() => compileScenePackage(project)).toThrow(/jointChains\[1\]\.motion: must match .*jointChains\[0\]\.motion/);
    }
    const jointChains = [{ ...chain, motion }, { ...other, motion: { ...motion, pivot: [0,0,0] } }] satisfies JointChain[];
    configure(project, { jointChains, shaderGlobals: { ...shaderGlobals, swayOrientation: { type: 'vec4', value: [0,0,0,0] } } });
    expect(() => compileScenePackage(project)).toThrow(/jointChains\[0\]\.motion.rotation: .*nonzero xyzw quaternion/);
    configure(project, { jointChains, shaderGlobals });
    expect(() => compileScenePackage(project)).toThrow(/shaderGlobals\.swayOffset: not declared by any used shader/);

    fs.writeFileSync(join(project, 'sway.gdshader'), `shader_type canvas_item;
      global uniform vec3 swayOffset;
      global uniform vec4 swayOrientation;
      void fragment() { COLOR = vec4(swayOffset + swayOrientation.xyz, swayOrientation.w); }`);
    configure(project, { canvasItems: [{ id: 'sway', rect: [0,0,1,1], shader: 'sway.gdshader' }] });
    const shaderTools = { godotDirectory: process.env.DOMIRO_TEST_GODOT_SHADER_DIR, glslangDirectory: process.env.DOMIRO_TEST_GLSLANG_DIR };
    const suffix = process.platform === 'win32' ? '.exe' : '';
    const dist = resolve(import.meta.dir, '../dist');
    if ((shaderTools.godotDirectory !== undefined || fs.existsSync(join(dist, `domiro-godot-shader${suffix}`))) &&
        (shaderTools.glslangDirectory !== undefined || fs.existsSync(join(dist, `glslangValidator${suffix}`)))) {
      expect(compileScenePackage(project, { shaderTools }).manifest.jointChains).toEqual(jointChains);
    }
  });
}, 30_000);

test('joint chains are validated by a source-free native package', async () => {
  await fixture((root, project, output) => {
    const { mesh } = installPoseControls(project);
    const chain = { instance: 'desk-01', mesh, joints: ['shoulder', 'elbow', 'hand'] };
    configure(project, { jointChains: [chain] });
    expect(() => buildApp(project, output)).toThrow(/unit-scale rest ancestors/);
    const card = join(root, 'chain-source');
    makeCardProject(card, 'result', 'motion-only');
    const passive = { ...chain, instance: 'courier', mesh: 'arm.mesh.json' };
    configure(card, { actions: undefined, mcp: undefined, presentation: undefined, events: undefined, propertyClips: undefined,
      ui: undefined, jointChains: [passive] });
    const manifest = buildApp(card, output);
    fs.rmSync(card, { recursive: true });
    const player = join(output, 'domiro-player' + (process.platform === 'win32' ? '.exe' : ''));
    const path = join(output, 'app.manifest.json');
    const validate = () => Bun.spawnSync([player, '--check-manifest', path], { cwd: root, timeout: 8_000 });
    const accepted = validate();
    if (accepted.exitCode !== 0) throw Error(accepted.stderr.toString());
    expect(JSON.parse(accepted.stdout.toString())).toMatchObject({ jointChains: 1 });
    writeJson(path, { ...manifest, jointChains: [{ ...passive, joints: ['shoulder', 'hand'] }] });
    const rejected = validate();
    expect(rejected.exitCode).not.toBe(0);
    expect(rejected.stderr.toString()).toMatch(/contiguous/);
  });
}, 20_000);

test('pose controls reject wrong input schema, non-compiled targets and nonexclusive clear', async () => {
  await fixture((_root, project) => {
    const { deformation, bindings, mesh, asset } = installPoseControls(project);
    for (const [row, patch, diagnostic] of [
      [0, { instance: 'absent' }, /unknown deformable instance/],
      [0, { parameter: 'missing' }, /graph parameter.*every bound mesh/],
      [0, { valueFrom: 'weight' }, /declared boolean/],
      [0, { valueFrom: 'toString' }, /declared boolean/],
      [1, { weightFrom: 'optionalWeight' }, /must be required/],
      [1, { clear: true }, /unsupported field "weightFrom"/],
      [2, { clear: false }, /expected true/],
      [3, { targetFrom: 'loose' }, /declared three-number array/],
      [3, { poleFrom: 'weight' }, /declared three-number array/],
      [3, { mesh }, /unsupported field "mesh"/],
      [4, { ik: 'missing' }, /unknown ik/],
      [4, { marker: 'absent' }, /exact marker emitted/],
    ] as const) {
      configure(project, { presentation: { bindings: [{ ...bindings[row], ...patch }] } });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    const other = 'meshes/plain.mesh.json';
    const meshDoc = JSON.parse(fs.readFileSync(join(project, mesh), 'utf8'));
    for (const vertex of meshDoc.vertices) delete vertex.morphs;
    writeJson(join(project, other), meshDoc);
    writeJson(join(project, 'models/desk.model.json'), { format: 'domiro.model/1', meshes: [mesh, other] });
    writeJson(join(project, 'plain-skin.json'), { ...asset.skin, mesh: other });
    configure(project, { deformation: [{ ...deformation, skins: [...deformation.skins, { mesh: other, skin: 'plain-skin.json' }] }],
      presentation: { bindings: [bindings[1]] } });
    expect(() => compileScenePackage(project)).toThrow(/unknown morph "lift" on a bound mesh/);
  });
});

test('the source-free native package checks pose targets and the Host rejects short IK input', async () => {
  await fixture(async (root, project, output) => {
    const { bindings } = installPoseControls(project);
    const manifest = buildApp(project, output);
    const manifestPath = join(output, 'app.manifest.json');
    const text = fs.readFileSync(manifestPath, 'utf8');
    expect(manifest.presentation?.bindings).toEqual(bindings);
    expect(manifest.events).toBeUndefined();
    for (const name of fs.readdirSync(output).filter(name => name.endsWith('.json'))) {
      expect(fs.readFileSync(join(output, name), 'utf8')).not.toMatch(/(?:rig|skin)-source-only|private-clip-source/);
    }
    fs.rmSync(project, { recursive: true });
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const check = () => Bun.spawnSync([player, '--check-manifest', manifestPath], { cwd: root, timeout: 8_000 });
    const checked = check();
    if (checked.exitCode !== 0) throw Error(checked.stderr.toString());
    expect(JSON.parse(checked.stdout.toString())).toMatchObject({ poseControls: 1 });
    for (const [row, cause] of [
      [{ ...bindings[0], parameter: 'missing' }, /pose graph parameter is missing/],
      [{ ...bindings[3], ik: 'missing' }, /pose IK chain is missing/],
      [{ ...bindings[1], morph: 'missing' }, /pose morph is missing/],
    ] as const) {
      writeJson(manifestPath, { ...manifest, presentation: { bindings: [row] } });
      const rejected = check();
      expect(rejected.exitCode).not.toBe(0);
      expect(rejected.stderr.toString()).toMatch(cause);
    }
    fs.writeFileSync(manifestPath, text);
    const { child, rpc, until } = packageRun(root, output, 'headless');
    try {
      await until(() => rpc('runs.status').catch(() => undefined), reply => reply?.result?.state === 'ready', 'Host readiness');
      const args = { flag: true, weight: -0.5, target: [3, 6, 0], pole: [3, 4, 0], loose: [] };
      expect((await rpc('actions.call', { name: 'ik', arguments: { ...args, target: [3, 6] } })).error?.code).toBe('invalid_arguments');
      expect((await rpc('actions.call', { name: 'ik', arguments: { ...args, pole: [3, 4, 0, 0] } })).error?.code).toBe('invalid_arguments');
      expect((await rpc('actions.call', { name: 'ik', arguments: args })).result?.executionId).toBeString();
      expect((await rpc('runs.connect', { after: 0 })).result?.events).toEqual([]);
      expect((await rpc('runs.stop')).result?.state).toBe('stopping');
    } finally {
      if (child.exitCode === null) child.kill();
      await child.exited;
    }
  });
}, 30_000);

test.if(process.platform === 'win32' && process.env.DOMIRO_PANEL_DESKTOP_TEST === '1')(
  'a source-free desktop Run changes and restores rendered pixels on morph markers', async () => {
    await fixture(async (root, project, output) => {
      const { mesh } = installPoseControls(project);
      const meshFile = join(project, mesh);
      const doc = JSON.parse(fs.readFileSync(meshFile, 'utf8'));
      doc.vertices.find((vertex: { id: string }) => vertex.id === 'edge').morphs.lift = [-2, 0, 0];
      writeJson(meshFile, doc);
      configure(project, { camera: {
        projection: 'orthographic', eye: [10.5, 6, 5], target: [10.5, 6, 0], orthoHeight: 6,
      } });
      buildApp(project, output);
      fs.rmSync(project, { recursive: true });
      const user32 = dlopen('user32.dll', {
        FindWindowExW: { args: ['ptr', 'ptr', 'ptr', 'ptr'], returns: 'ptr' },
        GetWindowThreadProcessId: { args: ['ptr', 'ptr'], returns: 'u32' },
        IsWindowVisible: { args: ['ptr'], returns: 'i32' },
        GetClientRect: { args: ['ptr', 'ptr'], returns: 'i32' },
        GetDC: { args: ['ptr'], returns: 'ptr' },
        ReleaseDC: { args: ['ptr', 'ptr'], returns: 'i32' },
      });
      const gdi = dlopen('gdi32.dll', { GetPixel: { args: ['ptr', 'i32', 'i32'], returns: 'u32' } });
      const { FindWindowExW, GetWindowThreadProcessId, IsWindowVisible, GetClientRect, GetDC, ReleaseDC } = user32.symbols;
      const { child, rpc, until } = packageRun(root, output);
      try {
        await until(() => rpc('runs.status').catch(() => undefined), reply => reply?.result?.state === 'ready', 'desktop readiness');
        const cls = Buffer.from('Domiro.Player.Scene\0', 'utf16le'), owner = new Uint32Array(1);
        let window: ReturnType<typeof FindWindowExW> = null;
        do {
          window = FindWindowExW(null, window, ptr(cls), null);
          if (window) GetWindowThreadProcessId(window, ptr(owner));
        } while (window && owner[0] !== child.pid);
        if (!window || !IsWindowVisible(window)) throw Error('Visible player window not found');
        const handle = window;
        const sample = () => {
          const rect = new Int32Array(4);
          if (!GetClientRect(handle, ptr(rect))) throw Error('Cannot read player dimensions');
          const dc = GetDC(handle);
          if (!dc) throw Error('Cannot read live pixels');
          try {
            const colors: number[] = [];
            for (let y = 1; y < 20; y++) for (let x = 1; x < 20; x++) {
              colors.push(gdi.symbols.GetPixel(dc, Math.floor(rect[2]! * x / 20), Math.floor(rect[3]! * y / 20)));
            }
            if (colors.includes(0xffffffff)) throw Error('Player pixels unavailable');
            return colors.join(',');
          } finally {
            ReleaseDC(handle, dc);
          }
        };
        const baseline = sample();
        const invoke = async (name: string, args: object) => {
          const started = await rpc('actions.call', { name, arguments: args });
          const executionId = started.result?.executionId;
          if (!executionId) throw Error(`Cannot invoke ${name}: ${started.error?.code}`);
          await until(() => rpc('actions.status', { executionId }), reply => reply.result?.state === 'succeeded', name);
          return executionId;
        };
        await invoke('morph', { flag: false, weight: 1, target: [3, 6, 0], pole: [3, 4, 0], loose: [] });
        await until(sample, value => value !== baseline, 'changed morph pixels');
        await invoke('clearMorph', {});
        expect(await until(sample, value => value === baseline, 'restored pixels after clearing morph')).toBe(baseline);
        const after = (await rpc('runs.watch')).result?.cursor;
        if (after === undefined) throw Error('missing diagnostic cursor');
        const missed = await invoke('ik', { flag: false, weight: 0, target: [1000, 0, 0], pole: [0, 1, 0], loose: [] });
        const rejection = await until(async () => {
          const events = (await rpc('runs.watch', { after })).result?.events;
          if (!events) throw Error('missing diagnostic events');
          return events.find((event): event is { type: 'presentation.rejected'; executionId: string; reason?: unknown } =>
            typeof event === 'object' && event !== null && 'type' in event && event.type === 'presentation.rejected' &&
            'executionId' in event && event.executionId === missed);
        }, Boolean, 'rejected IK reported separately from scheduler completion');
        if (!rejection) throw Error('missing IK rejection');
        expect(rejection.reason).toBe('pose_rejected');
        expect(sample()).toBe(baseline);
        expect((await rpc('runs.connect', { after: 0 })).result?.events).toEqual([]);
      } finally {
        if (child.exitCode === null) child.kill();
        await child.exited;
        gdi.close();
        user32.close();
      }
    });
  }, 30_000,
);

test('missing native modules fail publication instead of silently producing a data-only package', async () => {
  await fixture((root, project, output) => {
    const nativeFrame = { modules: [{ model: 'desk-01', sources: ['frame.c'], refs: [] }] };
    writeJson(join(project, 'domiro.project.json'), {
      format: 'domiro.project/1', application: { id: 'domiro.source', entryScene: 'scenes/desk.scene.json' }, nativeFrame,
    });
    expect(() => compileScenePackage(project, { behavior: 'release' })).toThrow(/native frame modules require a standalone build/);
    expect(() => compileScenePackage(project, { nativeFrame: 'preview' })).toThrow(/frame\.c|ENOENT/);
    expect(() => buildApp(project, output)).toThrow(/frame\.c|ENOENT/);
    expect(fs.readdirSync(root)).toEqual(['source']);
  });
});

test('panel sources and presentation dependencies must qualify before a package is published', async () => {
  await fixture((root, project, output) => {
    installAction(project, compound);
    const panel = { id: 'editor', title: 'Editor', root: { id: 'main', type: 'panel' } };
    writeJson(join(root, 'outside.panel.json'), panel);
    const source = join(project, 'editor.panel.json');
    writeJson(source, panel);
    const binding = { action: 'rest', marker: 'done', op: 'panel.show', panel: 'editor' };
    for (const [declarations, bindings, error] of [
      [[{ id: 'editor', source: '../outside.panel.json' }], [binding], /without parent traversal/],
      [[{ id: 'mismatch', source: 'editor.panel.json' }], [binding], /document ID must match/],
      [[{ id: 'editor', source: 'editor.panel.json' }], [{ ...binding, panel: 'not-declared' }], /unknown panel/],
      [[{ id: 'editor', source: 'editor.panel.json' }], [
        { action: 'rest', marker: 'done', op: 'animation.play', instance: 'desk-01', clip: 'not-declared' },
      ], /unknown deformable instance/],
    ] as const) {
      configure(project, { ui: { panels: declarations }, presentation: { bindings } });
      expect(() => buildApp(project, output)).toThrow(error);
      expect(fs.existsSync(output)).toBe(false);
    }
    configure(project, { ui: { panels: [{ id: 'editor', source: 'editor.panel.json' }] }, presentation: { bindings: [binding] } });
    writeJson(source, { ...panel, root: { ...panel.root, externalScript: 'missing.js' } });
    expect(() => buildApp(project, output)).toThrow(/unknown field externalScript/);
    expect(fs.readdirSync(root).some(name => name === 'release & desktop' || name.startsWith('.domiro-app-'))).toBe(false);
  });
});

function installUpdatePanel(project: string) {
  installAction(project, compound);
  const definition = {
    id: 'editor', title: 'Bound Panel Update',
    theme: { gap: 4, defaults: { button: { height: 28 }, textInput: { height: 28 } } },
    root: { id: 'layout', type: 'panel', children: [
      { id: 'status', type: 'text', label: 'Initial status', style: { height: 24 } },
      { id: 'feed', type: 'scrollList', scroll: { axis: 'vertical', bar: 'hidden' }, templates: {
        entry: { id: 'entry-body', type: 'text', selectable: true, label: '' },
      } },
      { id: 'compose', type: 'row', children: [
        { id: 'accessory', type: 'button', label: 'Accessory' },
        { id: 'draft', type: 'textInput', label: 'Draft' },
        { id: 'send', type: 'button', label: 'Send' },
      ] },
    ] },
  };
  writeJson(join(project, 'editor.panel.json'), definition);
  const inputSchema = {
    type: 'object', additionalProperties: false,
    properties: { content: { type: 'string' }, rowId: { type: 'string' }, anchor: { type: 'string' }, count: { type: 'integer' } },
    required: ['content', 'rowId', 'count'],
  };
  const tools = ['show', 'set', 'put', 'remove', 'presence'].map(name => ({ ...publicTool, name, inputSchema }));
  configure(project, { ui: { panels: [{ id: 'editor', source: 'editor.panel.json' }] }, mcp: { tools } });
  const common = { marker: 'done', op: 'panel.update', panel: 'editor' };
  const set = { ...common, action: 'set', mutation: 'setText', target: 'status', textArg: 'content' };
  const put = { ...common, action: 'put', mutation: 'putChild', target: 'feed', keyArg: 'rowId', template: 'entry' };
  const remove = { ...common, action: 'remove', mutation: 'removeChild', target: 'feed', keyArg: 'rowId' };
  const show = { action: 'show', marker: 'done', op: 'panel.show', panel: 'editor' };
  const presence = { ...common, action: 'presence', mutation: 'setPresence', target: 'accessory', stateArg: 'content' };
  configure(project, { presentation: { bindings: [show, set, put, remove, presence] } });
  return { definition, set, put, remove, show, presence };
}

test('a panel update rejects inexact targets, wrong types and undeclared or optional required arguments', async () => {
  await fixture((root, project, output) => {
    const { definition, set, put, remove, presence } = installUpdatePanel(project);
    for (const [invalid, diagnostic] of [
      [{ ...presence, target: 'draft' }, /requires a button/],
      [{ ...presence, stateArg: 'anchor' }, /must be required/],
      [{ ...presence, keyArg: 'rowId' }, /unsupported field/],
      [{ ...set, panel: 'other' }, /\.panel: unknown panel/],
      [{ ...set, target: 'STATUS' }, /\.target: unknown node/],
      [{ ...set, target: 'feed' }, /\.target: setText requires a text node/],
      [{ ...put, target: 'status' }, /\.target: putChild requires a scrollList node/],
      [{ ...remove, marker: 'never' }, /exact marker emitted/],
      [{ ...put, mutation: 'setHtml' }, /\.mutation: expected/],
      [{ ...set, textArg: 'toString' }, /\.textArg: expected a declared string input property/],
      [{ ...set, textArg: 'count' }, /\.textArg: expected a declared string input property/],
      [{ ...set, textArg: 'anchor' }, /\.textArg: input property "anchor" must be required/],
      [{ ...set, keyArg: 'rowId' }, /unsupported field "keyArg"/],
      [{ ...put, template: 'absent' }, /\.template: unknown child template/],
      [{ ...put, beforeArg: 'draft' }, /unsupported field "beforeArg"/],
      [{ ...put, keyArg: 'anchor' }, /\.keyArg: input property "anchor" must be required/],
      [{ ...remove, beforeArg: 'anchor' }, /unsupported field "beforeArg"/],
    ] as const) {
      configure(project, { presentation: { bindings: [invalid] } });
      expect(() => buildApp(project, output)).toThrow(diagnostic);
    }
    configure(project, { presentation: { bindings: [set] } });
    definition.root.children.push({ ...definition.root.children[0]! });
    writeJson(join(project, 'editor.panel.json'), definition);
    expect(() => buildApp(project, output)).toThrow(/duplicate panel node ID/);
    expect(fs.readdirSync(root)).toEqual(['source']);
  });
});

test('borderless is a top-level panel choice, not a scene surface default', async () => {
  await fixture((_root, project) => {
    installUpdatePanel(project);
    const row = {id:'editor', source:'editor.panel.json'};
    const compile = (extra: Record<string, unknown>) => {
      configure(project, {ui:{panels:[{...row,...extra}]}});
      return compileScenePackage(project).manifest;
    };
    const legacy = compile({});
    expect(compile({borderless:false})).toEqual(legacy);
    const custom = compile({borderless:true});
    expect(custom.panels?.[0]?.borderless).toBe(true);
    expect(custom.display).toEqual(legacy.display);
    expect(() => compile({borderless:'true'})).toThrow(/boolean/);
  });
});

test('local pointer requires explicit node opt-in and a matching Player', async () => {
  await fixture((_root, project) => {
    const source = 'capture.panel.json';
    configure(project, { ui: { panels: [{ id: 'capture', source }] } });
    const definition = { id: 'capture', title: 'Capture', root: { id: 'handle', type: 'column', children: [] } };
    writeJson(join(project, source), { ...definition, root: { ...definition.root, pointer: false } });
    expect(() => compileScenePackage(project)).toThrow(/\.pointer: expected true/);
    writeJson(join(project, source), { ...definition, root: { ...definition.root, pointer: true } });
    if (process.platform !== 'win32') {
      expect(() => compileScenePackage(project)).toThrow(/local pointer input requires Windows/);
      return;
    }
    const { manifest } = compileScenePackage(project);
    expect(manifest.panels?.[0]?.localPointer).toBe(true);
    const oldPlayer = { format: 'domiro.player-check/1', panelAssets: 1 };
    expect(() => validatePlayerCapabilities(JSON.stringify(oldPlayer), manifest, 'old player'))
      .toThrow(/does not support local panel pointer input/);
  });
});

test('embedded panels cannot silently become independent popups or bind a secondary surface', async () => {
  await fixture((_root, project) => {
    installUpdatePanel(project);
    const surf = (id: string) => ({id, viewport:`view-${id}`, layer:'overlay', extent:{mode:'monitor'}});
    const placement = {surface:'pet', rect:[24,32,720,650]} satisfies NonNullable<Manifest['panels']>[number]['inSurface'];
    const panel = {id:'editor', source:'editor.panel.json', inSurface:placement};
    configure(project,{display:{surfaces:[surf('pet'),surf('other')]},ui:{panels:[panel]}});
    const good = compileScenePackage(project).manifest;
    expect(good.panels?.[0]?.inSurface).toEqual(placement);
    for (const bad of [{size:[720,650]}, {borderless:false}, {inSurface:{...placement,surface:'other'}},
                       {inSurface:{...placement,rect:[0,0,-10,100]}}]) {
      configure(project,{ui:{panels:[{...panel,...bad}]}});
      expect(() => compileScenePackage(project)).toThrow(/inSurface/);
    }
    configure(project,{ui:{panels:[panel]},display:{surfaces:[{...surf('pet'),layer:'regular',transparent:true}]}});
    expect(() => compileScenePackage(project)).toThrow(/inSurface/);
  });
});

test('regular primary inSurface supports only live root relative position and needs its own capability', async () => {
  await fixture((_root, project) => {
    installAction(project, compound);
    writeJson(join(project, 'card.panel.json'), { id: 'card', title: 'Card', root: { id: 'root', type: 'panel' } });
    const inSurface = { surface: 'main', rect: [10, 20, 210, 120] };
    const panel = { id: 'card', source: 'card.panel.json', inSurface, transform: { position: [-5, 10] }, transformMode: 'live' };
    const position = { target: { panel: 'card', property: 'transform.position' }, keys: [{ time: 0, value: [-4, 0] }] };
    const clip = { id: 'shift', duration: 1, tracks: [position] };
    configure(project, {
      display: { surfaces: [{ id: 'main', viewport: 'desktop', layer: 'regular', extent: { mode: 'monitor' } }] },
      ui: { panels: [panel] }, propertyClips: [clip],
      presentation: { bindings: [{ action: 'rest', marker: 'done', op: 'property.play', clip: clip.id }] },
    });
    const { manifest } = compileScenePackage(project);
    expect(manifest.panels?.[0]).toMatchObject({ inSurface, transform: { position: [-5, 10] }, transformMode: 'live' });
    expect(manifest.propertyClips?.[0]?.tracks[0]?.target).toEqual({ kind: 'panel.position', id: 'card' });
    const caps = { format: 'domiro.player-check/1', panelAssets: 1 };
    expect(() => validatePlayerCapabilities(JSON.stringify({ ...caps, embeddedOverlayPanel: 1 }), manifest, 'player'))
      .toThrow(/panels in a regular primary surface/);
    expect(validatePlayerCapabilities(JSON.stringify({ ...caps, regularSurfacePanel: 1 }), manifest, 'player'))
      .toEqual({ includesPanelRuntime: true });
    for (const patch of [{ transformMode: 'snapshot' }, { transform: { rotation: 0 } }, { transform: { scale: [1, 1] } },
      { transform: { position: [0.5, 1], space: 'travel' } }]) {
      configure(project, { ui: { panels: [{ ...panel, ...patch }] } });
      expect(() => compileScenePackage(project)).toThrow(/regular inSurface panel root supports only live relative position/);
    }
    configure(project, { ui: { panels: [panel] } });
    for (const [property, value, extra] of [
      ['transform.scale', [1, 2], {}], ['transform.rotation', 15, {}], ['transform.position', [0.1, 0.5], { space: 'travel' }],
    ] as const) {
      configure(project, { propertyClips: [{ ...clip, tracks: [
        { target: { panel: 'card', property, ...extra }, keys: [{ time: 0, value }] },
      ] }] });
      expect(() => compileScenePackage(project)).toThrow(/regular inSurface panel root supports only relative position/);
    }
  });
});

test('selectable text append is independent of scroll visibility and validates exact template fields', async () => {
  await fixture((_root, project) => {
    const {put,definition} = installUpdatePanel(project);
    const append = {action: put.action, marker: put.marker, op: put.op, panel: put.panel,
      target: put.target, mutation:'appendText', node:'entry-body', textArg:'content', keyArg:put.keyArg};
    configure(project, {presentation:{bindings:[append]}});
    expect(compileScenePackage(project).manifest.panels?.[0]?.scrollTree).toBe(true);
    configure(project, {presentation:{bindings:[{...append, node:'other'}]}});
    expect(() => compileScenePackage(project)).toThrow(/unknown or incompatible text node/);
    configure(project, {presentation:{bindings:[{...put, role:'user'}]}});
    expect(() => compileScenePackage(project)).toThrow(/unsupported field "role"/);
    Object.assign(definition.root.children[1]!, {presentation:'transcript'});
    writeJson(join(project,'editor.panel.json'), definition);
    expect(() => compileScenePackage(project)).toThrow(/use scrollList children/);
    delete (definition.root.children[1]! as Record<string, unknown>).presentation;
    writeJson(join(project,'editor.panel.json'), definition);
    configure(project,{presentation:{bindings:[append]}});
    configure(project,{ui:{panels:[{id:'editor',source:'editor.panel.json',size:[720,0]}]}});
    expect(() => compileScenePackage(project)).toThrow(/integers 1..4096/);
  });
});

test('the packaged player validates bound updates and rejects a corrupted target without source files', async () => {
  await fixture((root, project, output) => {
    const { set, presence } = installUpdatePanel(project);
    const manifest = buildApp(project, output);
    expect(manifest.events).toBeUndefined();
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const manifestPath = join(output, 'app.manifest.json');
    const check = () => Bun.spawnSync([player, '--check-manifest', manifestPath], { cwd: root, timeout: 8_000 });
    fs.rmSync(project, { recursive: true });
    const accepted = check();
    if (accepted.exitCode !== 0) throw Error(accepted.stderr.toString());
    expect(JSON.parse(accepted.stdout.toString())).toMatchObject({ format: 'domiro.player-check/1', panelUpdates: 1, panelPresence: 1 });
    writeJson(manifestPath, { ...manifest, presentation: { bindings: [{ ...presence, target: 'draft' }] } });
    expect(check().exitCode).not.toBe(0);
    writeJson(manifestPath, { ...manifest, presentation: { bindings: [{ ...set, target: 'feed' }] } });
    expect(check().exitCode).not.toBe(0);
  });
}, 20_000);

test.if(process.platform === 'win32' && process.env.DOMIRO_PANEL_DESKTOP_TEST === '1')(
  'accepted actions mutate the live packaged panel without exposing arguments', async () => {
    await fixture(async (root, project, output) => {
      const { definition } = installUpdatePanel(project);
      definition.title = randomUUID();
      writeJson(join(project, 'editor.panel.json'), definition);
      buildApp(project, output);
      fs.rmSync(project, { recursive: true });

      const user32 = dlopen('user32.dll', {
        FindWindowW: { args: ['ptr', 'ptr'], returns: 'ptr' },
        FindWindowExW: { args: ['ptr', 'ptr', 'ptr', 'ptr'], returns: 'ptr' },
        IsWindowVisible: { args: ['ptr'], returns: 'i32' },
        SendMessageTimeoutW: { args: ['ptr', 'u32', 'u64', 'ptr', 'u32', 'u32', 'ptr'], returns: 'u64' },
      });
      const wide = (name: string) => Buffer.from(`${name}\0`, 'utf16le');
      const panelClass = wide('Domiro.NativePanel'), title = wide(definition.title);
      const labelClass = wide('STATIC'), listClass = wide('LISTBOX');
      const { FindWindowW, FindWindowExW, IsWindowVisible, SendMessageTimeoutW } = user32.symbols;
      type WindowHandle = bigint | Pointer;
      const message = (window: WindowHandle, id: number, param = 0n, output?: Buffer) => {
        const result = new BigInt64Array(1);
        if (!SendMessageTimeoutW(window, id, param, output ? ptr(output) : null, 2, 500, ptr(result))) {
          throw Error(`Native control did not respond to message ${id}`);
        }
        return Number(result[0]!);
      };
      const readControl = (window: WindowHandle, id: number, param: bigint) => {
        const buffer = Buffer.alloc(4096);
        const length = message(window, id, param, buffer);
        if (length < 0) throw Error(`Native control rejected message ${id}`);
        return buffer.toString('utf16le', 0, length * 2);
      };
      const { child, rpc, until } = packageRun(root, output);
      const base = { content: 'not sent to unrelated widget', rowId: 'new', count: 0 };
      async function action(name: string, args: Record<string, unknown> = base) {
        const started = await rpc('actions.call', { name, arguments: args });
        expect(started.result?.executionId).toBeString();
        await until(() => rpc('actions.status', { executionId: started.result?.executionId }),
          reply => reply.result?.state === 'succeeded', `${name} execution`);
      }
      try {
        await until(() => rpc('runs.status').catch(() => undefined), reply => reply?.result?.state === 'ready', 'player readiness');
        const rejected = await rpc('actions.call', { name: 'set', arguments: { ...base, content: 0 } });
        expect(rejected.error?.code).toBe('invalid_arguments');
        expect(FindWindowW(ptr(panelClass), ptr(title))).toBe(null);
        await action('set', { ...base, content: 'Updated while hidden' });
        const panel = (await until(() => FindWindowW(ptr(panelClass), ptr(title)), Boolean, 'panel window'))!;
        const label = (await until(() => FindWindowExW(panel, null, ptr(labelClass), null), Boolean, 'panel label control'))!;
        const list = (await until(() => FindWindowExW(panel, null, ptr(listClass), null), Boolean, 'panel list control'))!;
        const labelText = () => readControl(label, 0x000d, 2048n); // WM_GETTEXT
        const rows = () => Array.from({ length: message(list, 0x018b) }, (_, i) => readControl(list, 0x0189, BigInt(i)));
        await until(labelText, text => text === 'Updated while hidden', 'hidden label update');
        expect(rows()).toEqual(['Anchored row']);
        expect(IsWindowVisible(panel)).toBe(0);
        await action('show');
        await until(() => IsWindowVisible(panel), Boolean, 'panel reveal');
        expect(labelText()).toBe('Updated while hidden');
        await action('put', { ...base, content: 'First row', anchor: 'anchor' });
        expect(await until(rows, entries => entries.length === 2, 'insert before')).toEqual(['First row', 'Anchored row']);
        await action('put', { ...base, rowId: 'last', content: 'Appended row' });
        expect(await until(rows, entries => entries.length === 3, 'append')).toEqual(['First row', 'Anchored row', 'Appended row']);
        await action('remove');
        expect(await until(rows, entries => entries.length === 2, 'remove row')).toEqual(['Anchored row', 'Appended row']);
        const buttonClass = wide('Button'), accessoryTitle = wide('Accessory'), editClass = wide('Edit');
        const attachment = () => FindWindowExW(panel, null, ptr(buttonClass), ptr(accessoryTitle));
        const draft = () => FindWindowExW(panel, null, ptr(editClass), null);
        const original = (await until(attachment, Boolean, 'attachment'))!;
        const editor = (await until(draft, Boolean, 'untouched draft'))!;
        for (const content of ['hidden','visible','collapsed','unmounted','visible']) {
          await action('presence', { ...base, content });
          if (content === 'unmounted') await until(attachment, handle => !handle, 'destroyed attachment');
          else {
            const handle = (await until(attachment, Boolean, 'mounted attachment'))!;
            await until(() => Boolean(IsWindowVisible(handle)), visible => visible === (content === 'visible'), content);
            if (content !== 'visible') expect(handle).toBe(original);
          }
          expect(draft()).toBe(editor);
        }
        expect((await rpc('runs.connect', { after: 0 })).result?.events).toEqual([]);
        expect((await rpc('runs.stop')).result?.state).toBe('stopping');
      } finally {
        if (child.exitCode === null) child.kill();
        await child.exited;
        user32.close();
      }
    });
  }, 45_000,
);

test('a public program event cannot name an unknown publisher, publish a local intent, or use a legacy form route', async () => {
  await fixture((root, project, output) => {
    configure(project, { behaviors: { modules: [{ program: 'editor', module: 'editor.js' }] } });
    const event = {
      type: 'demo.saved.v1', visibility: 'public', scope: 'current-user',
      publisher: { program: 'editor' },
      payloadSchema: {
        type: 'object', properties: { text: { type: 'string' } }, required: ['text'], additionalProperties: false,
      },
    };
    for (const [declarations, error] of [
      [[{ ...event, publisher: { program: 'other' } }], /expected a declared script program/],
      [[{ ...event, type: 'entry.submit' }], /events\.public\[0\]\.type/],
      [[{ ...event, publisher: { panel: 'notes', form: 'entry', submit: 'save' }, fields: { text: 'note' } }], /unsupported field "fields"/],
      [[{ ...event, payload: {} }], /require the script to supply the payload/],
      [[event, event], /duplicate public event type/],
    ] as const) {
      configure(project, { events: { public: declarations } });
      expect(() => buildApp(project, output)).toThrow(error);
      expect(fs.existsSync(output)).toBe(false);
    }
    expect(fs.readdirSync(root)).toEqual(['source']);
  });
});

test('animated view keeps projection-specific lenses and rejects invalid orbits',async()=>{
  await fixture((_root,project)=>{
    const view={target:[0,1,0],rotation:[0,0,0,1],distance:6,orthoHeight:4};
    const compile=(value:unknown,camera='default')=>{
      configure(project,{camera:{projection:'orthographic',orthoHeight:6},propertyClips:[{
        id:'orbit',duration:2,tracks:[{target:{camera,property:'view'},keys:[{time:0,value}]}],
      }]});
      return compileScenePackage(project).manifest.propertyClips![0]!.tracks[0]!;
    };
    expect(compile(view).keys[0]!.value).toEqual([0,1,0,0,0,0,1,6,4]);
    expect(()=>compile(view,'missing')).toThrow(/unknown animated camera/);
    expect(()=>compile({...view,distance:0})).toThrow(/distance/);
    expect(()=>compile({...view,rotation:[0,0,0,0]})).toThrow(/quaternion/);
    expect(()=>compile({...view,fovYDegrees:40})).toThrow(/fovYDegrees/);
  });
});

test('camera activation can target only a known camera on the actual player viewport', async () => {
  await fixture((_root, project, output) => {
    installAction(project, compound);
    const camera = { id: 'front', projection: 'orthographic', eye: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0] };
    const switchTo = { action: 'rest', marker: 'done', op: 'camera.activate', viewport: 'desk', camera: 'back' };
    configure(project, {
      display: { surfaces: [{
        id: 'main', viewport: 'desk', layer: 'regular', extent: { mode: 'fixed', width: 320, height: 240, unit: 'dip' },
      }] },
      cameras: [camera, { ...camera, id: 'back', eye: [0, 0, -5] }],
      viewports: [{ id: 'desk', camera: 'front' }],
      presentation: { bindings: [switchTo] },
    });
    const initial = compileScenePackage(project).manifest;
    expect(initial.renderScene).toBeUndefined();
    expect(() => sceneTriangles(project)).toThrow(/triangle stream alone omits authored render state/);
    expect(buildApp(project, output).revision).toBe(initial.revision);
    configure(project, { viewports: [{ id: 'desk', camera: 'back' }] });
    expect(compileScenePackage(project).manifest.revision).not.toBe(initial.revision);
    configure(project, { viewports: [{ id: 'desktop', camera: 'back' }] });
    expect(() => compileScenePackage(project)).toThrow(/viewport must match/);
    configure(project, { viewports: [{ id: 'desk', camera: 'front' }], presentation: { bindings: [{ ...switchTo, camera: 'absent' }] } });
    expect(() => compileScenePackage(project)).toThrow(/unknown camera/);
    configure(project, { camera: { projection: 'perspective' } });
    expect(() => compileScenePackage(project)).toThrow(/cannot combine legacy camera/);
  });
});

test('multi-surface packages preserve primary order and bind cameras and visibility to secondary surfaces', async () => {
  await fixture((root, project, output) => {
    installAction(project, compound);
    const extent = { mode: 'fixed', width: 320, height: 240, unit: 'dip' };
    const surfaces = [
      { id: 'main', viewport: 'frontView', layer: 'regular', extent },
      { id: 'detail', viewport: 'backView', layer: 'regular', extent },
    ] satisfies NonNullable<Manifest['display']>['surfaces'];
    const front = { id: 'front', projection: 'orthographic', eye: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0] };
    const cameras = [front, { ...front, id: 'back', eye: [0, 0, -5] }];
    const views = [{ id: 'backView', camera: 'back' }, { id: 'frontView', camera: 'front' }];
    const bindings = [
      { action: 'rest', marker: 'begin', op: 'surface.hide', surface: 'detail' },
      { action: 'rest', marker: 'done', op: 'camera.activate', viewport: 'backView', camera: 'front' },
    ] satisfies Binding[];
    configure(project, { display: { surfaces } });
    expect(compileScenePackage(project).manifest.viewports).toBeUndefined();
    configure(project, { cameras, presentation: { bindings } });
    for (const [viewports, diagnostic] of [
      [[views[0]], /one active camera for each surface viewport/],
      [[views[0], views[0]], /duplicate active viewport/],
      [[views[0], { id: 'extra', camera: 'front' }], /viewport must match/],
    ] as const) {
      configure(project, { viewports });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    configure(project, { viewports: views });
    const preview = compileScenePackage(project).manifest;
    expect(preview.display?.surfaces).toEqual(surfaces);
    expect(preview.viewports).toEqual(views);
    expect(preview.presentation?.bindings).toEqual(bindings);
    const built = buildApp(project, output);
    expect(built.revision).toBe(preview.revision);
    fs.rmSync(project, { recursive: true });
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const actual = Bun.spawnSync([player, '--check-manifest', join(output, 'app.manifest.json')], { cwd: root, timeout: 8_000 });
    if (actual.exitCode !== 0) throw Error(actual.stderr.toString());
    expect(JSON.parse(actual.stdout.toString())).toMatchObject({ format: 'domiro.player-check/1', multiSurface: 1 });
  });
}, 20_000);

test('rich render resources affect revision and preserve legacy triangle slots', async () => {
  await fixture((_root, project) => {
    const meshPath = join(project, 'meshes/desk.mesh.json');
    const mesh = JSON.parse(fs.readFileSync(meshPath, 'utf8'));
    mesh.faces[0].material = 'paint.material.json';
    writeJson(meshPath, mesh);
    writeJson(join(project, 'paint.material.json'), { format: 'domiro.material/1', baseTexture: 'paint.tga' });
    const image = Buffer.alloc(22);
    image[2] = 2;
    image.writeUInt16LE(1, 12);
    image.writeUInt16LE(1, 14);
    image.set([32, 0x28, 20, 80, 230, 255], 16);
    const tga = join(project, 'paint.tga');
    fs.writeFileSync(tga, image);
    const first = compileScenePackage(project);
    const base = first.files.get('scene.tri');
    const draw = first.manifest.renderScene && first.files.get(first.manifest.renderScene);
    if (typeof base !== 'string' || typeof draw !== 'string') throw Error('Missing triangle streams');
    const worldPositions = draw.split('\n').filter(line => line.startsWith('triangle ')).map(line => {
      const values = line.split(' ').slice(2).map(Number);
      return [0, 10, 20].flatMap(start => values.slice(start, start + 3));
    });
    expect(worldPositions).toEqual(base.trimEnd().split('\n').slice(1).map(line => line.split(' ').map(Number)));
    const digest = createHash('sha256').update(image).digest('hex');
    expect(Buffer.from(first.files.get(`texture-${digest}.tga`) as Uint8Array)).toEqual(image);
    expect(() => sceneTriangles(project)).toThrow(/triangle stream alone omits authored render state/);
    image[18] = 220;
    fs.writeFileSync(tga, image);
    const changed = compileScenePackage(project);
    expect(changed.files.get('scene.tri')).toBe(base);
    expect(changed.manifest.revision).not.toBe(first.manifest.revision);
  });
});

test('a grab selects only the authored face but translates the entire chosen occurrence', async () => {
  await fixture((_root, project) => {
    const scenePath = join(project, 'scenes/desk.scene.json');
    const scene = JSON.parse(fs.readFileSync(scenePath, 'utf8'));
    scene.instances.push({ ...scene.instances[0], id: 'second', transform: { translation: [3, 0, 0] } });
    writeJson(scenePath, scene);
    const grab = { instance: 'second', mesh: 'meshes/desk.mesh.json', face: 'front', mode: 'static' } as const;
    configure(project, { interaction: { grabs: [grab] } });
    const compiled = compileScenePackage(project);
    expect(compiled.manifest.interaction?.grabs).toEqual([{ ...grab,
      ranges: [{ offset: 12, count: 2 }], moveRanges: [{ offset: 12, count: 12 }],
    }]);
    configure(project, { interaction: { grabs: [{ ...grab, face: 'not-a-face' }] } });
    expect(() => compileScenePackage(project)).toThrow(/unknown triangle-producing face/);
    configure(project, { interaction: { grabs: [{ ...grab, mesh: '../outside.json' }] } });
    expect(() => compileScenePackage(project)).toThrow(/without parent traversal/);
  });
});

test('plain compilation and standalone builds cannot silently omit missing behavior', async () => {
  await fixture((_root, project, output) => {
    configure(project, { behaviors: { modules: [{ model: 'desk-01', module: 'not-read.js' }] } });
    expect(() => compileScenePackage(project)).toThrow(/behavior modules require/);
    expect(() => buildApp(project, output)).toThrow(/not-read\.js|ENOENT/);
    expect(fs.existsSync(output)).toBe(false);
  });
});

test('monitor wallpaper has no fixed dimensions, movable border, or resize handle', async () => {
  await fixture((_root, project, output) => {
    const surface = { id: 'main', viewport: 'desktop', layer: 'wallpaper', extent: { mode: 'monitor' } };
    configure(project, { display: { surfaces: [surface] } });
    expect(compileScenePackage(project).manifest.display?.surfaces).toEqual([surface]);
    if (process.platform === 'win32') expect(buildApp(project, output).display?.surfaces).toEqual([surface]);
    configure(project, { interaction: { grabs: [{
      instance: 'desk-01', mesh: 'meshes/desk.mesh.json', face: 'front', mode: 'static',
    }] } });
    expect(() => compileScenePackage(project)).toThrow(/wallpaper surfaces do not accept pointer grabs/);
    configure(project, { interaction: undefined });
    for (const [patch, diagnostic] of [
      [{ extent: { mode: 'fixed', width: 640, height: 480, unit: 'dip' } }, /wallpaper requires monitor/],
      [{ extent: { mode: 'monitor', index: 1 } }, /unsupported field "index"/],
      [{ windowMovable: true }, /nonmovable/],
      [{ resizable: true }, /nonresizable/],
      [{ borderless: false }, /borderless/],
    ] as const) {
      configure(project, { display: { surfaces: [{ ...surface, ...patch }] } });
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
  });
}, 20_000);

// Keep the default private preview cache inside the disposable fixture.
const isolatedPackProfile = `
      import { mock as mockProfile } from 'bun:test';
      const { profile, project, output, installation } = JSON.parse(process.env.DOMIRO_PACK_FIXTURE);
      mockProfile.module(${JSON.stringify(new URL('./trust.ts', import.meta.url).href)}, () => ({ currentUserProfile: () => profile }));
`;

const gripEvent = {
  ...publicEvent, type: 'desk.gripped', publisher: { grab: { instance: 'desk-01', phase: 'pressed' } },
} satisfies PublicEvent;
const deskGrab = { instance: 'desk-01', mesh: 'meshes/desk.mesh.json', face: 'front', mode: 'static' };

test('grip publication requires an exact unique instance and phase with static payload', async () => {
  await fixture((_root, project) => {
    installAction(project, compound);
    const released = { ...gripEvent, type: 'desk.released', publisher: { grab: { ...gripEvent.publisher.grab, phase: 'released' } } } satisfies PublicEvent;
    const accept = [gripEvent, released, publicEvent];
    const apply = (events: unknown[], grabs: unknown[] = [deskGrab]) => configure(project, {
      events: { public: events }, interaction: grabs.length ? { grabs } : undefined,
    });
    apply(accept);
    const { manifest } = compileScenePackage(project);
    expect(manifest.events).toEqual(accept);
    for (const [items, diagnostic] of [
      [[gripEvent, { ...gripEvent, type: 'other', scope: { permission: 'grab.read', session: 'review' } }], /duplicate public grab publisher/],
      [[{ ...gripEvent, publisher: { grab: { instance: 'missing', phase: 'pressed' } } }], /declared grabbable instance/],
      [[{ ...gripEvent, publisher: { grab: { instance: '*', phase: 'pressed' } } }], /portable ASCII identifier/],
      [[{ ...gripEvent, publisher: { grab: { ...gripEvent.publisher.grab, phase: 'moved' } } }], /pressed, released or cancelled/],
      [[{ ...gripEvent, publisher: { ...gripEvent.publisher, marker: 'done' } }], /unsupported field "marker"/],
      [[{ ...gripEvent, fields: { result: 'cursor' } }], /unsupported field "fields"/],
      [[{ ...gripEvent, payload: undefined }], /static JSON object/],
      [[{ ...gripEvent, payload: { result: 'a'.repeat(2048) } }], /exceeds 2048/],
    ] as const) {
      apply([...items]);
      expect(() => compileScenePackage(project)).toThrow(diagnostic);
    }
    apply([gripEvent], []);
    expect(() => compileScenePackage(project)).toThrow(/declared grabbable instance/);
  });
});

test('source-free grip events pass native preflight and fail when their grab is missing', async () => {
  await fixture((root, project, output) => {
    configure(project, { interaction: { grabs: [deskGrab] }, events: { public: [gripEvent] } });
    const manifest = buildApp(project, output);
    fs.rmSync(project, { recursive: true });
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const host = join(output, process.platform === 'win32' ? 'domiro-host.exe' : 'domiro-host');
    const path = join(output, 'app.manifest.json');
    const preflight = Bun.spawnSync([player, '--check-manifest', path], { cwd: root, timeout: 8_000 });
    if (preflight.exitCode !== 0) throw Error(preflight.stderr.toString());
    const capability = JSON.parse(preflight.stdout.toString());
    expect(capability.gripEvents).toBe(1);
    delete capability.gripEvents;
    expect(() => validatePlayerCapabilities(JSON.stringify(capability), manifest, player)).toThrow(/packaged grip events/);
    const headless = Bun.spawnSync([host, '--capabilities'], { cwd: root, timeout: 8_000 });
    expect(JSON.parse(headless.stdout.toString()).gripEvents).toBe(1);
    const missing = { ...gripEvent, publisher: { grab: { instance: 'missing', phase: 'pressed' } } };
    writeJson(path, { ...manifest, events: [missing] });
    const rejected = Bun.spawnSync([host, '--check-manifest', path], { cwd: root, timeout: 8_000 });
    expect(rejected.exitCode).not.toBe(0);
    expect(rejected.stderr.toString()).toMatch(/grab|grip/i);
  });
}, 30_000);

test('a shared authenticated position reader keeps both grabbable and can nominate an authored camera action', async () => {
  await fixture((root, project, output) => {
    const sceneFile = join(project, 'scenes/desk.scene.json');
    const scene = JSON.parse(fs.readFileSync(sceneFile, 'utf8'));
    scene.instances.push({ ...scene.instances[0], id: 'second', transform: { translation: [3, 0, 0] } });
    writeJson(sceneFile, scene);
    installAction(project, compound);
    const zoom = { ...publicTool, name: 'zoom' };
    const activate = { action: 'zoom', marker: 'done', op: 'camera.activate', viewport: 'desktop', camera: 'close' };
    const otherEvent = { ...gripEvent, type: 'second.gripped', publisher: { grab: { instance: 'second', phase: 'pressed' } } };
    const caps = { positions: 'read', events: [gripEvent.type], actions: [zoom.name] };
    const modules = ['desk-01', 'second'].map(model => ({
      model, module: 'observe.js', refs: [model === 'desk-01' ? 'second' : 'desk-01'], capabilities: caps,
    }));
    configure(project, {
      behaviors: { modules }, mcp: { tools: [zoom] }, events: { public: [gripEvent, otherEvent] },
      interaction: { grabs: [deskGrab, { ...deskGrab, instance: 'second' }] },
      cameras: [
        { id: 'wide', projection: 'orthographic', eye: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0], orthoHeight: 5 },
        { id: 'close', projection: 'orthographic', eye: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0], orthoHeight: 3 },
      ],
      viewports: [{ id: 'desktop', camera: 'wide' }], presentation: { bindings: [activate] },
    });
    fs.writeFileSync(join(project, 'observe.js'), `({ onEvent(scene) { scene.callAction('zoom', {}); } })`);
    const script = `${isolatedPackProfile}
      const { compileScenePackage, buildApp } = await import(${JSON.stringify(new URL('./app-pack.ts', import.meta.url).href)});
      if (output) console.log(JSON.stringify(buildApp(project, output)));
      else compileScenePackage(project, { behavior: 'release' });
    `;
    const compile = (output?: string) => Bun.spawnSync([process.execPath, '--no-env-file', '--eval', script], {
      cwd: root, env: { ...process.env, DOMIRO_PACK_FIXTURE: JSON.stringify({ profile: fs.realpathSync.native(root), project, output }) },
      timeout: 30_000,
    });
    configure(project, { behaviors: { modules: [{ ...modules[0], capabilities: { ...caps, actions: ['missing'] } }] } });
    expect(compile().stderr.toString()).toMatch(/actions.*missing/);
    configure(project, { behaviors: { modules: [{ ...modules[0], capabilities: { events: caps.events, actions: caps.actions } }] } });
    expect(compile().stderr.toString()).toMatch(/conflicting behavior and grab owners for "desk-01"/);
    configure(project, { behaviors: { modules } });
    const observer = join(project, 'observe.js');
    const valid = fs.readFileSync(observer);
    fs.writeFileSync(observer, 'self => { !');
    const broken = compile(output);
    expect(broken.exitCode).not.toBe(0);
    expect(broken.stderr.toString()).toContain('for models ["desk-01","second"]');
    expect(broken.stderr.toString()).toContain('"source":"observe.js"');
    expect(fs.existsSync(output)).toBe(false);
    fs.writeFileSync(observer, valid);
    const compiled = compile(output);
    if (compiled.exitCode !== 0) throw Error(compiled.stderr.toString());
    const manifest = JSON.parse(compiled.stdout.toString());
    expect(manifest.interaction.grabs.map((row: { instance: string }) => row.instance)).toEqual(['desk-01', 'second']);
    expect(manifest.presentation.bindings).toEqual([activate]);
    fs.rmSync(project, { recursive: true });
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const path = join(output, 'app.manifest.json');
    const check = Bun.spawnSync([player, '--check-manifest', path], { cwd: root, timeout: 8_000 });
    if (check.exitCode !== 0) throw Error(check.stderr.toString());
    const capability = JSON.parse(check.stdout.toString());
    expect(capability.readonlyBehavior).toBe(1);
    const { readonlyBehavior, ...staleReader } = capability;
    expect(() => validatePlayerCapabilities(JSON.stringify(staleReader), manifest, player, true, true)).toThrow(/read-only behavior bindings/);
    const sourcePath = join(output, 'behavior.source.json');
    fs.appendFileSync(sourcePath, '\n');
    expect(() => validatePlayerManifest(player, path, manifest)).toThrow(/source digest changed/);
  });
}, 55_000);

test('release compilation never runs the behavior and rejects competing transform owners', async () => {
  await fixture((root, project, output) => {
    const sceneFile = join(project, 'scenes/desk.scene.json');
    const scene = JSON.parse(fs.readFileSync(sceneFile, 'utf8'));
    scene.instances.push({ ...scene.instances[0], id: 'second', transform: { translation: [3, 4, 5] } });
    writeJson(sceneFile, scene);
    fs.writeFileSync(join(project, 'never-evaluate.js'), `(() => { throw Error('must not execute on build'); })()`);
    const profile = fs.realpathSync.native(root);
    const script = `${isolatedPackProfile}
      const { compileScenePackage, buildApp } = await import(${JSON.stringify(new URL('./app-pack.ts', import.meta.url).href)});
      const { manifest, files } = compileScenePackage(project, { behavior: 'release' });
      if (output) buildApp(project, output);
      console.log(JSON.stringify({ manifest, source: files.get('behavior.source.json') }));
    `;
    const compile = (output?: string) => Bun.spawnSync([process.execPath, '--no-env-file', '--eval', script], {
      cwd: root, env: { ...process.env, DOMIRO_PACK_FIXTURE: JSON.stringify({ profile, project, output }) }, timeout: 20_000,
    });
    const grab = { instance: 'second', mesh: 'meshes/desk.mesh.json', face: 'front', mode: 'static' };
    const module = { model: 'desk-01', module: 'never-evaluate.js' };
    configure(project, { behaviors: { modules: [{ ...module, refs: ['second'] }] }, interaction: { grabs: [grab] } });
    expect(compile().stderr.toString()).toMatch(/conflicting behavior and grab owners for "second"/);
    configure(project, { behaviors: { modules: [module] } });
    const result = compile(output);
    if (result.exitCode !== 0) throw Error(result.stderr.toString());
    const { manifest, source } = JSON.parse(result.stdout.toString());
    expect(manifest.behaviorModels).toEqual([
      { id: 'desk-01', triangleOffset: 0, triangleCount: 12, translation: [0, 0, 0] },
      { id: 'second', triangleOffset: 12, triangleCount: 12, translation: [3, 4, 5] },
    ]);
    expect(manifest.behavior.sha256).toBe(createHash('sha256').update(source).digest('hex'));
    expect(manifest.interaction.grabs[0].instance).toBe('second');
    expect(fs.readFileSync(join(output, 'behavior.source.json'), 'utf8')).toBe(source);
    expect(JSON.parse(fs.readFileSync(join(output, 'app.manifest.json'), 'utf8')).revision).toBe(manifest.revision);
    const player = join(output, process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    const check = () => Bun.spawnSync([player, '--check-manifest', join(output, 'app.manifest.json')], { cwd: root, timeout: 8_000 });
    fs.rmSync(project, { recursive: true });
    const preflight = check();
    expect(preflight.exitCode).toBe(0);
    const legacy = JSON.parse(preflight.stdout.toString());
    expect(legacy.directExecution).toBe(1);
    delete legacy.directExecution;
    expect(() => validatePlayerCapabilities(JSON.stringify(legacy), manifest, player, true)).toThrow(/direct execution/);
    expect(fs.existsSync(join(output, 'RELEASE-CONSENT.txt'))).toBe(false);
    // Authoring may populate the authenticated engine cache, but no Run or permission state.
    expect(fs.readdirSync(join(profile, '.domiro'))).toEqual(['engines-v1']);
    fs.unlinkSync(join(output, behaviorComponentFile));
    const incomplete = check();
    expect(incomplete.exitCode).not.toBe(0);
  });
}, 45_000);

test('packed frame action IDs are exact, bounded and unique declared tools', () => {
  const module = { model: 'desk-01', library: process.platform === 'win32' ? 'native-frame-0.dll' : 'native-frame-0.so',
    sha256: 'a'.repeat(64), refs: [] };
  const packed = { format: nativeFrameFormat, modules: [module] };
  expect(readNativeFrameDescriptor(packed, []).modules[0]).not.toHaveProperty('actions');
  const withActions = (actions: unknown) => ({ ...packed, modules: [{ ...module, actions }] });
  const unicode = '🐈'.repeat(32);
  const valid = [unicode, ...Array.from({ length: 63 }, (_, i) => `tool-${i}`)];
  const names = valid.map(name => ({ name }));
  expect(readNativeFrameDescriptor(withActions(valid), names).modules[0]!.actions).toEqual(valid);
  expect(readNativeFrameDescriptor(withActions([]), []).modules[0]!.actions).toEqual([]);
  for (const [actions, error] of [
    [null, /0–64/], ['tool-0', /0–64/], [[...valid, 'extra'], /0–64/],
    [[`${unicode}x`], /invalid native frame action ID/], [[''], /invalid native frame action ID/],
    [[42], /invalid native frame action ID/], [['tool-\ud800'], /invalid native frame action ID/],
    [['tool-\x7f'], /invalid native frame action ID/], [['tool-*'], /invalid native frame action ID/],
    [['tool-0', 'tool-0'], /duplicate native frame action ID/], [['Tool-0'], /undeclared tool/],
  ] as const) {
    expect(() => readNativeFrameDescriptor(withActions(actions), [...names, { name: 'tool-*' }])).toThrow(error);
  }
  expect(() => readNativeFrameDescriptor(withActions(['tool-0']), [{ name: 'tool-0' }, { name: 'tool-0' }])).toThrow(/undeclared tool/);
});

test.if(process.platform === 'win32')('native build and preview reject invalid authored action authority before using a toolchain', async () => {
  await fixture((root, project, output) => {
    installAction(project);
    fs.writeFileSync(join(project, 'frame.c'), '');
    const script = `${isolatedPackProfile}
      // Load compilation only after the subprocess profile seam has been installed.
      const { buildApp, compileScenePackage } = await import(${JSON.stringify(new URL('./app-pack.ts', import.meta.url).href)});
      for (const compile of [() => buildApp(project, output), () => compileScenePackage(project, { nativeFrame: 'preview' })]) {
        try { compile(); console.log('accepted'); }
        catch (error) { console.log(error.message); }
      }
    `;
    for (const [actions, error] of [
      [null, /0–64 native frame action IDs/],
      [['rest', 'rest'], /duplicate native frame action ID/],
      [['desk.wait'], /undeclared tool "desk.wait"/],
    ] as const) {
      configure(project, { nativeFrame: { modules: [{ model: 'desk-01', sources: ['frame.c'], actions }] } });
      const result = Bun.spawnSync([process.execPath, '--no-env-file', '--eval', script], {
        cwd: root, env: { ...process.env, DOMIRO_PACK_FIXTURE: JSON.stringify({ profile: fs.realpathSync.native(root), project, output }) },
        timeout: 15_000,
      });
      if (result.exitCode !== 0) throw Error(result.stderr.toString());
      const errors = result.stdout.toString().trim().split(/\r?\n/);
      expect(errors).toHaveLength(2);
      for (const diagnostic of errors) expect(diagnostic).toMatch(error);
      expect(fs.existsSync(output)).toBe(false);
    }
  });
});

test('player validation requires an exact native frame action attestation even for an explicit empty list', async () => {
  await fixture((_root, project) => {
    const plain = { ...compileScenePackage(project).manifest, nativeFrame: { format: nativeFrameFormat, modules: [
      { model: 'desk-01', library: process.platform === 'win32' ? 'native-frame-0.dll' : 'native-frame-0.so',
        sha256: 'a'.repeat(64), refs: [] },
    ] } } satisfies Manifest;
    const withEmptyList = { ...plain, nativeFrame: { ...plain.nativeFrame, modules: [{ ...plain.nativeFrame.modules[0]!, actions: [] }] } };
    const capability = { format: 'domiro.player-check/1', nativeFrame: 1, standaloneRegistration: 1, directExecution: 1, windowedStandalone: 1 };
    for (const standalone of [false, true]) {
      expect(validatePlayerCapabilities(JSON.stringify(capability), plain, 'player', standalone)).toEqual({ includesPanelRuntime: false });
      for (const nativeFrameActions of [undefined, true, 2]) {
        expect(() => validatePlayerCapabilities(JSON.stringify({ ...capability, nativeFrameActions }), withEmptyList, 'player', standalone))
          .toThrow(/does not support packaged native frame actions/);
      }
      expect(validatePlayerCapabilities(JSON.stringify({ ...capability, nativeFrameActions: 1 }), withEmptyList, 'player', standalone))
        .toEqual({ includesPanelRuntime: false });
    }
  });
});

test.if(Boolean(process.env.DOMIRO_FRAME_TEST_INSTALL))('a verified private toolchain builds a digest-bound standalone native frame app', async () => {
  await fixture((root, project, output) => {
    const installation = fs.realpathSync.native(process.env.DOMIRO_FRAME_TEST_INSTALL!);
    fs.copyFileSync(resolve(import.meta.dir, '../native-behavior/tests/fixture.c'), join(project, 'frame.c'));
    fs.writeFileSync(join(project, 'frame.cpp'), 'extern "C" int app_pack_fixture_cpp(void) { return 42; }\n');
    const windows = process.platform === 'win32';
    const actions = ['später', 'rest'];
    if (windows) {
      installAction(project);
      configure(project, { mcp: { tools: [publicTool, { ...publicTool, name: actions[0] }, { ...publicTool, name: 'not-granted' }] } });
    }
    configure(project, { nativeFrame: { modules: [{ model: 'desk-01', sources: ['frame.c', 'frame.cpp'],
      ...(windows && { actions }) }] } });
    const script = `${isolatedPackProfile}
      import { join } from 'node:path';
      import { mock } from 'bun:test';
      const behaviorPath = ${JSON.stringify(new URL('./behavior.ts', import.meta.url).href)};
      const behavior = await import(behaviorPath);
      mock.module(behaviorPath, () => ({ ...behavior, behaviorBinDir: join(installation, 'bin') }));
      const { compileScenePackage, buildApp, validatePlayerManifest } =
        await import(${JSON.stringify(new URL('./app-pack.ts', import.meta.url).href)});
      if (output) {
        buildApp(project, output);
      } else if (process.platform === 'win32') {
        const { readFileSync } = await import('node:fs');
        const { prepareSourcePreview } = await import(${JSON.stringify(new URL('./preview-trust.ts', import.meta.url).href)});
        const { compilePreview } = await import(${JSON.stringify(new URL('./preview-store.ts', import.meta.url).href)});
        const prepared = prepareSourcePreview(project);
        const player = ${JSON.stringify(resolve(import.meta.dir, '../dist/domiro-player.exe'))};
        const built = compilePreview(project, prepared.cache, (path, manifest) => validatePlayerManifest(player, path, manifest), prepared.package);
        prepared.verifyPublishedRevision(built.directory);
        const manifest = readFileSync(join(built.directory, 'app.manifest.json'), 'utf8');
        const { existsSync, appendFileSync } = await import('node:fs');
        const image = JSON.parse(manifest).nativeFrame.modules[0].library;
        appendFileSync(join(built.directory, image), 'changed');
        let rejected = false;
        try { prepared.verifyPublishedRevision(built.directory); } catch { rejected = true; }
        console.log(JSON.stringify({ manifest, rejected, receipts: existsSync(join(prepared.cache, 'receipts')) }));
      } else {
        console.log(JSON.stringify({ manifest: JSON.stringify(compileScenePackage(project, { nativeFrame: 'preview' }).manifest) }));
      }
    `;
    const run = (where?: string) => Bun.spawnSync([process.execPath, '--no-env-file', '--eval', script], {
      cwd: root, env: { ...process.env, DOMIRO_PACK_FIXTURE: JSON.stringify({
        profile: fs.realpathSync.native(root), project, installation, output: where,
      }) }, timeout: 120_000,
    });
    const preview = run();
    if (preview.exitCode !== 0) throw Error(preview.stderr.toString() || `Preview exited ${preview.exitCode}`);
    const compiledPreview = JSON.parse(preview.stdout.toString());
    const previewBinding = JSON.parse(compiledPreview.manifest).nativeFrame.modules[0];
    expect(previewBinding.model).toBe('desk-01');
    if (windows) {
      expect(previewBinding.actions).toEqual(actions);
      expect(compiledPreview.rejected).toBe(true);
      expect(compiledPreview.receipts).toBe(false);
    }
    const result = run(output);
    if (result.exitCode !== 0) throw Error(result.stderr.toString() || `Build exited ${result.exitCode}`);
    expect(fs.readdirSync(output)).not.toContain('toolchain');
    expect(fs.readdirSync(output)).not.toContain(behaviorComponentFile);
    expect(fs.readdirSync(output)).not.toContain('frame.c');
    const manifestPath = join(output, 'app.manifest.json');
    const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
    expect(manifest.behaviorModels).toEqual([{ id: 'desk-01', triangleOffset: 0, triangleCount: 12, translation: [0, 0, 0] }]);
    const module = manifest.nativeFrame.modules[0];
    if (windows) expect(module.actions).toEqual(actions);
    else expect(module).not.toHaveProperty('actions');
    const image = join(output, module.library);
    expect(module.sha256).toBe(createHash('sha256').update(fs.readFileSync(image)).digest('hex'));
    fs.rmSync(project, { recursive: true });
    const suffix = windows ? '.exe' : '';
    const check = (name: string) => Bun.spawnSync([join(output, `domiro-${name}${suffix}`), '--check-manifest', manifestPath], { cwd: root, timeout: 8_000 });
    for (const name of ['host', 'player']) {
      const verified = check(name);
      if (verified.exitCode !== 0) throw Error(verified.stderr.toString());
      if (windows && name === 'player') expect(JSON.parse(verified.stdout.toString()).nativeFrameActions).toBe(1);
    }
    if (windows) {
      const { stdout, stderr, exitCode } = Bun.spawnSync([join(output, 'domiro-host.exe'), '--capabilities'], { cwd: root, timeout: 8_000 });
      if (exitCode !== 0) throw Error(stderr.toString());
      expect(JSON.parse(stdout.toString()).nativeFrameActions).toBe(1);
      writeJson(manifestPath, { ...manifest, nativeFrame: { ...manifest.nativeFrame, modules: [{ ...module, actions: ['unknown'] }] } });
      for (const name of ['host', 'player']) {
        const rejected = check(name);
        expect(rejected.exitCode).not.toBe(0);
        expect(rejected.stderr.toString()).toMatch(/action|tool/i);
      }
      writeJson(manifestPath, manifest);
    }
    fs.appendFileSync(image, 'altered');
    for (const name of ['host', 'player']) {
      const rejected = check(name);
      expect(rejected.exitCode).not.toBe(0);
      expect(rejected.stderr.toString()).toMatch(/digest mismatch/);
    }
  });
}, 300_000);

test.if(Boolean(process.env.DOMIRO_FRAME_TEST_INSTALL))('mixed package preserves grants, one clock and exclusive writers', async () => {
  await fixture((root, project, output) => {
    const installation = fs.realpathSync.native(process.env.DOMIRO_FRAME_TEST_INSTALL!);
    const scenePath = join(project, 'scenes/desk.scene.json');
    const scene = JSON.parse(fs.readFileSync(scenePath, 'utf8'));
    scene.instances.push(...['native', 'observer'].map(id => ({ ...scene.instances[0], id })));
    writeJson(scenePath, scene);
    fs.copyFileSync(resolve(import.meta.dir, '../native-behavior/tests/fixture.c'), join(project, 'frame.c'));
    fs.writeFileSync(join(project, 'tick.js'), '({fixedUpdate() {}})');
    const writer = { model: 'desk-01', module: 'tick.js' };
    const observer = { model: 'observer', module: 'tick.js', refs: ['native'],
      capabilities: { positions: 'read', events: [], actions: [] } };
    const nativeFrame = { modules: [{ model: 'native', sources: ['frame.c'],
      refs: [{ alias: 'script', model: 'desk-01', writable: false }] }] };
    const modules = [writer, observer];
    const suffix = process.platform === 'win32' ? '.exe' : '';
    const player = resolve(import.meta.dir, `../dist/domiro-player${suffix}`);
    const script = `${isolatedPackProfile}
      import { join } from 'node:path';
      import { mock } from 'bun:test';
      import { readFileSync } from 'node:fs';
      const { mode, player } = JSON.parse(process.env.DOMIRO_PACK_FIXTURE);
      const behaviorPath = ${JSON.stringify(new URL('./behavior.ts', import.meta.url).href)};
      const behavior = await import(behaviorPath);
      mock.module(behaviorPath, () => ({ ...behavior, behaviorBinDir: join(installation, 'bin') }));
      const { compileScenePackage, buildApp, validatePlayerManifest, validatePlayerCapabilities } =
        await import(${JSON.stringify(new URL('./app-pack.ts', import.meta.url).href)});
      const { compilePreview } = await import(${JSON.stringify(new URL('./preview-store.ts', import.meta.url).href)});
      if (mode === 'build') {
        console.log(JSON.stringify(buildApp(project, output)));
      } else if (mode === 'js') {
        const built = compileScenePackage(project, { behavior: 'release' });
        console.log(built.files.get('behavior.source.json'));
      } else {
        const prepared = compileScenePackage(project, { behavior: 'release', nativeFrame: 'preview' });
        const validate = mode === 'stale' ? (path, manifest) => {
          const result = Bun.spawnSync([player, '--check-manifest', path], { timeout: 15000 });
          if (result.exitCode !== 0) throw Error(result.stderr.toString());
          const capabilities = JSON.parse(result.stdout.toString());
          if (capabilities.mixedStep !== 1) throw Error('test requires a compatible player');
          delete capabilities.mixedStep;
          validatePlayerCapabilities(JSON.stringify(capabilities), manifest, player, false, true);
        } : (path, manifest) => validatePlayerManifest(player, path, manifest);
        const published = compilePreview(project, output, validate, prepared);
        console.log(readFileSync(published.manifest, 'utf8'));
      }
    `;
    const cache = join(root, 'preview');
    const run = (mode: 'build' | 'js' | 'preview' | 'stale') =>
      Bun.spawnSync([process.execPath, '--no-env-file', '--eval', script], {
        cwd: root, env: { ...process.env, DOMIRO_PACK_FIXTURE: JSON.stringify({
          profile: fs.realpathSync.native(root), project, installation, mode, player, output: mode === 'build' ? output : cache,
        }) }, timeout: 120_000,
      });
    configure(project, { nativeFrame: undefined, behaviors: { modules, fixedStep: { dt: .125, steps: 2 } } });
    const pure = run('js');
    if (pure.exitCode !== 0) throw Error(pure.stderr.toString());
    expect(JSON.parse(pure.stdout.toString()).fixedStep.dt).toBe(.125);
    configure(project, { nativeFrame });
    const clock = /mixed native\/JS behavior requires a 1\/60 second fixed step/;
    expect(run('build').stderr.toString()).toMatch(clock);
    expect(run('preview').stderr.toString()).toMatch(clock);
    expect(fs.existsSync(output)).toBe(false);
    expect(fs.existsSync(cache)).toBe(false);
    configure(project, { behaviors: { modules: [writer, { ...observer, capabilities: undefined }] } });
    expect(run('build').stderr.toString()).toMatch(/conflicting behavior writers.*"native"/);
    expect(fs.existsSync(output)).toBe(false);
    configure(project, { behaviors: { modules } });
    const stale = run('stale');
    expect(stale.stderr.toString()).toMatch(/native player does not support mixed native\/JS behavior steps/);
    expect(fs.existsSync(join(cache, 'current.json'))).toBe(false);
    expect(fs.readdirSync(join(cache, 'revisions'))).toEqual([]);
    const preview = run('preview');
    if (preview.exitCode !== 0) throw Error(preview.stderr.toString());
    expect(JSON.parse(preview.stdout.toString()).revision).toMatch(/^[a-f0-9]{64}$/);
    const release = run('build');
    if (release.exitCode !== 0) throw Error(release.stderr.toString());
    const manifest = JSON.parse(release.stdout.toString());
    const source = fs.readFileSync(join(output, 'behavior.source.json'));
    expect(JSON.parse(source.toString()).fixedStep.dt).toBe(1 / 60);
    expect(createHash('sha256').update(source).digest('hex')).toBe(manifest.behavior.sha256);
    const module = manifest.nativeFrame.modules[0];
    expect(createHash('sha256').update(fs.readFileSync(join(output, module.library))).digest('hex')).toBe(module.sha256);
    expect(fs.existsSync(join(output, 'tick.js'))).toBe(false);
    expect(fs.existsSync(join(output, 'frame.c'))).toBe(false);
    fs.rmSync(project, { recursive: true });
    const probe = (exe: string, args: string[]) => {
      const child = Bun.spawnSync([join(output, `${exe}${suffix}`), ...args], { cwd: root, timeout: 8_000 });
      if (child.exitCode !== 0) throw Error(child.stderr.toString());
      return child.stdout.toString();
    };
    const path = join(output, 'app.manifest.json');
    probe('domiro-host', ['--check-manifest', path]);
    expect(JSON.parse(probe('domiro-host', ['--capabilities'])).mixedStep).toBe(1);
    expect(JSON.parse(probe('domiro-player', ['--check-manifest', path])).mixedStep).toBe(1);
  });
}, 300_000);
