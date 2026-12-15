import { expect, test } from 'bun:test';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { inspectScene } from './assets';
import { importGltf } from './import-gltf';
import { compilePoseAssets } from './pose-assets';

function inTemporaryProject(run: (directory: string) => void): void {
  const directory = fs.mkdtempSync(join(tmpdir(), 'domiro-pose-assets-'));
  try { run(directory); }
  finally { fs.rmSync(directory, { recursive: true, force: true }); }
}

const marker = 'domiro.project.json';
const poseTool = process.env.DOMIRO_POSE_TEST_BIN;

// Indexed triangle with a position morph and LINEAR animation. The nonzero
// rest weight is independent of the animation's midpoint.
function importMorphAnimation(directory: string): string {
  const data = Buffer.alloc(94);
  [0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 2, 0, 1]
    .forEach((value, i) => data.writeFloatLE(value, i * 4));
  [0, 1, 2].forEach((value, i) => data.writeUInt16LE(value, 88 + i * 2));
  fs.writeFileSync(join(directory, 'morph.bin'), data);
  const source = join(directory, 'morph.gltf');
  fs.writeFileSync(source, JSON.stringify({
    asset: { version: '2.0' },
    buffers: [{ uri: 'morph.bin', byteLength: data.length }],
    bufferViews: [[0, 36, 34962], [36, 36, 34962], [72, 8], [80, 8], [88, 6, 34963]].map(([byteOffset, byteLength, target]) => ({
      buffer: 0, byteOffset, byteLength, ...(target ? { target } : {}),
    })),
    accessors: [
      { bufferView: 0, componentType: 5126, count: 3, type: 'VEC3', min: [0, 0, 0], max: [1, 1, 0] },
      { bufferView: 1, componentType: 5126, count: 3, type: 'VEC3', min: [0, 0, 0], max: [0, 0, 2] },
      { bufferView: 2, componentType: 5126, count: 2, type: 'SCALAR', min: [0], max: [2] },
      { bufferView: 3, componentType: 5126, count: 2, type: 'SCALAR' },
      { bufferView: 4, componentType: 5123, count: 3, type: 'SCALAR' },
    ],
    nodes: [{ mesh: 0 }], scenes: [{ nodes: [0] }], scene: 0,
    meshes: [{ primitives: [{ attributes: { POSITION: 0 }, indices: 4, targets: [{ POSITION: 1 }] }], weights: [0.25] }],
    animations: [{ samplers: [{ input: 2, output: 3 }], channels: [{ sampler: 0, target: { node: 0, path: 'weights' } }] }],
  }));
  return importGltf(source, join(directory, 'imported')).projectRoot;
}

test('compiles one immutable animation asset shared by two independently transformed occurrences', () => {
  inTemporaryProject(directory => {
    const root = importMorphAnimation(directory);
    const projectPath = join(root, marker);
    const project = JSON.parse(fs.readFileSync(projectPath, 'utf8'));
    const scenePath = join(root, project.application.entryScene);
    const sceneDoc = JSON.parse(fs.readFileSync(scenePath, 'utf8'));
    const second = { id: 'second', model: sceneDoc.instances[0].model, transform: { translation: [1, 2, 3] } };
    sceneDoc.instances.push(second);
    fs.writeFileSync(scenePath, JSON.stringify(sceneDoc));
    project.deformation.push({ ...project.deformation[0], instance: second.id });
    fs.writeFileSync(projectPath, JSON.stringify(project));

    const scene = inspectScene(root);
    const { resources: [asset, ...extra], bindings } = compilePoseAssets(root, scene, project.deformation);
    expect(extra).toEqual([]);
    const mesh = scene.meshes[0];
    const clips = ['animation-0', 'rest'];
    expect(bindings).toEqual([
      { instance: 'node-0', mesh: mesh.path, resource: asset.path, transform: [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0], clips },
      { instance: second.id, mesh: mesh.path, resource: asset.path, transform: [1, 0, 0, 1, 0, 1, 0, 2, 0, 0, 1, 3], clips },
    ]);
    expect(asset.path).toBe(`pose-${createHash('sha256').update(asset.content).digest('hex')}.json`);
    const envelope = JSON.parse(asset.content);
    expect(envelope.format).toBe('domiro.pose/1');
    expect(envelope.restClip).toBe('rest');
    expect(envelope.mesh.triangles).toEqual([{ faceId: 'f-0', indices: [0, 1, 2] }]);
    expect(envelope.mesh.vertices[0].morphs).toEqual({ 'morph-0': [0, 0, 2] });
    expect(envelope.clips['animation-0'].morphWeights['morph-0']).toEqual([{ time: 0, value: 0 }, { time: 2, value: 1 }]);
    const graph = {initial: 'motion', parameters: {enabled: true}, states: {motion: {clip: 'animation-0'}}, transitions: []};
    const variants = compilePoseAssets(root, scene, [
      {...project.deformation[0], graph},
      {...project.deformation[1], graph, ik: []},
    ]);
    expect(new Set(variants.bindings.map(binding => binding.resource)).size).toBe(2);
    expect(variants.bindings.some(binding => binding.resource === asset.path)).toBe(false);

    // Sidecar property order does not change the content address; a pose edit does.
    const clipPath = join(root, project.deformation[0].clips['animation-0']);
    const motion = JSON.parse(fs.readFileSync(clipPath, 'utf8'));
    fs.writeFileSync(clipPath, JSON.stringify(Object.fromEntries(Object.entries(motion).reverse())));
    expect(compilePoseAssets(root, scene, project.deformation).resources[0].path).toBe(asset.path);
    motion.morphWeights['morph-0'][1].value = 0.75;
    fs.writeFileSync(clipPath, JSON.stringify(motion));
    expect(compilePoseAssets(root, scene, project.deformation).resources[0].path).not.toBe(asset.path);
  });
});

test('rejects ambiguous or external authored inputs and mismatched sidecars', () => {
  inTemporaryProject(directory => {
    const root = importMorphAnimation(directory);
    const { deformation: [binding] } = JSON.parse(fs.readFileSync(join(root, marker), 'utf8'));
    const scene = inspectScene(root);
    const external = join(directory, 'external');
    fs.mkdirSync(external);
    fs.copyFileSync(join(root, binding.rig), join(external, 'rig.json'));
    fs.symlinkSync(external, join(root, 'alias'), process.platform === 'win32' ? 'junction' : 'dir');
    expect(() => compilePoseAssets(root, scene, [{ ...binding, rig: 'alias/rig.json' }])).toThrow(/inside the project root/);
    expect(() => compilePoseAssets(root, scene, [{ ...binding, rig: '../external/rig.json' }])).toThrow(/parent traversal/);
    expect(() => compilePoseAssets(root, scene, [{ ...binding, instance: 'gone' }])).toThrow(/unknown scene instance/);
    expect(() => compilePoseAssets(root, scene, [binding, binding])).toThrow(/duplicate deformation binding/);
    expect(() => compilePoseAssets(root, scene, [{ ...binding, skins: [binding.skins[0], binding.skins[0]] }]))
      .toThrow(/duplicate skin binding/);
    expect(() => compilePoseAssets(root, scene, [{ ...binding, restClip: 'not-authored' }])).toThrow(/unknown clip name/);
    const skin = join(root, binding.skins[0].skin);
    fs.writeFileSync(skin, JSON.stringify({ ...JSON.parse(fs.readFileSync(skin, 'utf8')), mesh: 'other.mesh.json' }));
    expect(() => compilePoseAssets(root, scene, [binding])).toThrow(/expected canonical compiled mesh path/);
  });
});

test.if(Boolean(poseTool))('samples a resource compiled from actual imported sidecars in the native pose evaluator', () => {
  inTemporaryProject(directory => {
    const root = importMorphAnimation(directory);
    const { deformation } = JSON.parse(fs.readFileSync(join(root, marker), 'utf8'));
    const scene = inspectScene(root);
    const { resources: [asset] } = compilePoseAssets(root, scene, deformation);
    function sample(resource: typeof asset, ...options: string[]) {
      const path = join(directory, resource.path);
      if (!fs.existsSync(path)) fs.writeFileSync(path, resource.content);
      const result = Bun.spawnSync([poseTool!, '--asset', path, ...options], { stdout: 'pipe', stderr: 'pipe' });
      if (result.exitCode !== 0) throw Error(result.stderr.toString());
      const pose = JSON.parse(result.stdout.toString());
      return pose.positions[pose.sourceVertexIds.indexOf('v-0')];
    }
    expect(sample(asset)).toEqual([0, 0, 0.5]);
    expect(sample(asset, '--clip', 'animation-0', '--time', '1')).toEqual([0, 0, 1]);
    const { resources: [rigRest] } = compilePoseAssets(root, scene, [{ ...deformation[0], clips: {}, restClip: undefined }]);
    expect(sample(rigRest)).toEqual([0, 0, 0]);
    const graph = {initial: 'motion', parameters: {}, states: {motion: {clip: 'animation-0'}}, transitions: []};
    const { resources: [configured] } = compilePoseAssets(root, scene, [{...deformation[0], graph, ik: []}]);
    expect(sample(configured)).toEqual([0, 0, 0]);
  });
});
