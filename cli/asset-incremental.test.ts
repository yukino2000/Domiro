import { expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, symlinkSync, utimesSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { compileScenePackage } from './app-pack';
import { decodeMesh, encodeMesh } from './mesh-codec';
import { createMeshBuildSession, inspectScene } from './assets';
import { initProject } from './init';
import { splitEdge, type Mesh } from './mesh-edit';
import { compilePreview } from './preview-store';

const marker = 'domiro.project.json';
const first = 'meshes/desk.mesh';
const second = 'meshes/independent.mesh';
const model = 'models/desk.model.json';
const action = 'wait.action.json';
const material = 'material/desk.material.json';

function fixture(run: (project: string, parent: string) => void): void {
  const parent = mkdtempSync(join(tmpdir(), 'domiro-incremental-'));
  const {projectRoot} = initProject(join(parent, 'project'));
  try {
    writeFileSync(join(projectRoot, second), readFileSync(join(projectRoot, first)));
    writeFileSync(join(projectRoot, model), JSON.stringify({format: 'domiro.model/1', meshes: [first, second]}));
    run(projectRoot, parent);
  } finally { rmSync(parent, {recursive: true, force: true}); }
}

function authoredMaterial(project: string): void {
  mkdirSync(join(project, 'material'));
  writeFileSync(join(project, material), '{"format":"domiro.material/1"}');
  const path = join(project, second);
  const mesh = decodeMesh(readFileSync(path)) as Mesh;
  mesh.faces[0].material = material;
  writeFileSync(path, encodeMesh(mesh));
}

test('preview retessellates only the edited mesh; current dependencies and full rebuilt bytes still agree', () => {
  fixture((project, parent) => {
    authoredMaterial(project);
    const markerPath = join(project, marker);
    const config = JSON.parse(readFileSync(markerPath, 'utf8'));
    const wait = {format: 'domiro.action/1', id: 'desk.wait', op: 'wait', durationMs: 100};
    const camera = {projection: 'orthographic', eye: [0, 0, 4], target: [0, 0, 0], up: [0, 1, 0], verticalSize: 2};
    const configured = {...config, camera, actions: {sources: [action]}, mcp: {tools: [
      {name: 'wait', action: 'desk.wait', description: 'Wait.', inputSchema: {type: 'object', properties: {}, additionalProperties: false}},
    ]}};
    writeFileSync(markerPath, JSON.stringify(configured));
    writeFileSync(join(project, action), JSON.stringify(wait));
    const meshSession = createMeshBuildSession(project);
    const compile = () => compileScenePackage(project, {meshSession});
    const store = join(parent, 'store');
    const initial = compile();
    expect(meshSession.lastStats).toEqual({tessellatedMeshes: 2, reusedMeshes: 0});
    const editedPath = join(project, first);
    const prior = decodeMesh(readFileSync(editedPath));
    writeFileSync(editedPath, encodeMesh(splitEdge(prior, 'a', 'b', 0.5, 'middle')));
    const edited = compile();
    expect(meshSession.lastStats).toEqual({tessellatedMeshes: 1, reusedMeshes: 1});
    expect(edited.files.get('scene.tri')).not.toBe(initial.files.get('scene.tri'));

    writeFileSync(markerPath, JSON.stringify({...configured, camera: {...camera, verticalSize: 3}}));
    const newCamera = compile();
    expect(meshSession.lastStats).toEqual({tessellatedMeshes: 0, reusedMeshes: 2});
    expect(newCamera.manifest.revision).not.toBe(edited.manifest.revision);
    expect(newCamera.files.get('scene.tri')).toBe(edited.files.get('scene.tri'));
    writeFileSync(join(project, action), JSON.stringify({...wait, durationMs: 200}));
    const newAction = compile();
    expect(meshSession.lastStats).toEqual({tessellatedMeshes: 0, reusedMeshes: 2});
    expect(newAction.manifest.revision).not.toBe(newCamera.manifest.revision);
    expect(newAction).toEqual(compileScenePackage(project));

    const published = compilePreview(project, store, undefined, newAction);
    const pointer = readFileSync(published.manifest, 'utf8');
    const goodScene = readFileSync(published.scene);
    const revisions = readdirSync(join(store, 'revisions'));
    writeFileSync(join(project, 'material', 'bake.tga'), Buffer.from([
      0,0,2,0,0,0,0,0,0,0,0,0,1,0,1,0,24,0x20,255,255,255,
    ]));
    writeFileSync(join(project, material), '{"format":"domiro.material/1","lightmap":"material/bake.tga"}');
    expect(() => compilePreview(project, store, undefined, compile())).toThrow(/lightmapped face requires uv2/);
    expect(meshSession.lastStats).toEqual({tessellatedMeshes: 0, reusedMeshes: 2});
    expect(readFileSync(published.manifest, 'utf8')).toBe(pointer);
    expect(readFileSync(published.scene)).toEqual(goodScene);
    expect(readdirSync(join(store, 'revisions'))).toEqual(revisions);
    writeFileSync(join(project, material), '{"format":"domiro.material/1"}');
    expect(compile()).toEqual(newAction);
  });
});

test('same-size writes at a fixed mtime invalidate geometry; callers cannot mutate cached attributes', () => {
  fixture(project => {
    const path = join(project, first);
    const mesh = decodeMesh(readFileSync(path)) as Mesh;
    // Find two distinct edits of equal compressed size without assuming any
    // particular Zstd version or block layout.
    const sizes = new Map<number, Buffer>();
    let before: Buffer | undefined, after: Buffer | undefined;
    for (let joint = 2; joint <= 64; joint++) {
      mesh.vertices[0].weights = {['__proto__']: 1, joint};
      after = encodeMesh(mesh);
      before = sizes.get(after.length);
      if (before) break;
      sizes.set(after.length, after);
    }
    if (!before || !after) throw Error('no equal-size mesh fixture');
    const stamp = new Date('2024-01-01T00:00:00Z');
    writeFileSync(path, before);
    utimesSync(path, stamp, stamp);
    const session = createMeshBuildSession(project);
    const mutable = inspectScene(project, session);
    mutable.meshes[0].vertices[0].position[0] = 123;
    mutable.meshes[0].triangles[0].indices[0] = 999;
    expect(inspectScene(project, session)).toEqual(inspectScene(project));
    expect(session.lastStats).toEqual({tessellatedMeshes: 0, reusedMeshes: 2});
    expect(after).not.toEqual(before);
    expect(Buffer.byteLength(after)).toBe(Buffer.byteLength(before));
    writeFileSync(path, after);
    utimesSync(path, stamp, stamp);
    const current = inspectScene(project, session);
    expect(session.lastStats).toEqual({tessellatedMeshes: 1, reusedMeshes: 1});
    expect(current.meshes[0].vertices.find(v => v.sourceVertexId === mesh.vertices[0].id)?.weights).toEqual(mesh.vertices[0].weights);
    expect(current).toEqual(inspectScene(project));
  });
});

test('a warm cache re-resolves authored material paths and rejects cross-root use', () => {
  fixture((project, parent) => {
    const outside = join(parent, 'outside');
    const local = join(project, 'local');
    const alternate = join(project, 'alternate');
    const alias = join(project, 'material');
    const kind = process.platform === 'win32' ? 'junction' : 'dir';
    mkdirSync(outside);
    mkdirSync(local);
    mkdirSync(alternate);
    for (const folder of [outside, local, alternate]) writeFileSync(join(folder, 'desk.material.json'), '{"format":"domiro.material/1"}');
    const meshPath = join(project, second);
    const mesh = decodeMesh(readFileSync(meshPath)) as Mesh;
    mesh.faces[0].material = material;
    writeFileSync(meshPath, encodeMesh(mesh));
    symlinkSync(local, alias, kind);
    const session = createMeshBuildSession(project);
    const projectAlias = join(parent, 'same-root');
    symlinkSync(project, projectAlias, kind);
    expect(inspectScene(projectAlias, session).materials?.[0].path).toBe('local/desk.material.json');
    expect(() => inspectScene(outside, session)).toThrow(/different canonical project root/);
    rmSync(alias, {recursive: true, force: true});
    symlinkSync(outside, alias, kind);
    expect(() => inspectScene(project, session)).toThrow(/outside the project root/);
    expect(session.lastStats).toEqual({tessellatedMeshes: 0, reusedMeshes: 2});
    rmSync(alias, {recursive: true, force: true});
    symlinkSync(alternate, alias, kind);
    const rebound = inspectScene(project, session);
    expect(rebound.materials?.[0].path).toBe('alternate/desk.material.json');
    expect(rebound.meshes[1].triangles[0].material).toBe('alternate/desk.material.json');
    expect(rebound).toEqual(inspectScene(project));
  });
});

test('an oversized project keeps a reusable working set across compiler scans', () => {
  fixture(project => {
    const meshSession = createMeshBuildSession(project, {maxEntries: 1});
    const compile = () => compileScenePackage(project, {meshSession});
    const initial = compile();
    expect(compile()).toEqual(initial);
    expect(meshSession.lastStats).toEqual({tessellatedMeshes: 1, reusedMeshes: 1});
    const editedPath = join(project, first);
    const edited = decodeMesh(readFileSync(editedPath)) as Mesh;
    for (const vertex of edited.vertices) vertex.position[0] += 2;
    writeFileSync(editedPath, encodeMesh(edited));
    const next = compile();
    expect(next.manifest.revision).not.toBe(initial.manifest.revision);
    expect(next).toEqual(compileScenePackage(project));
  });
});

test('eviction bounds retained entries and bytes without changing returned meshes', () => {
  fixture(project => {
    const cold = inspectScene(project);
    for (const limits of [{maxEntries: 1}, {maxSourceBytes: Buffer.byteLength(readFileSync(join(project, first))) - 1}]) {
      const session = createMeshBuildSession(project, limits);
      expect(inspectScene(project, session)).toEqual(cold);
      expect(inspectScene(project, session)).toEqual(cold);
      expect(session.lastStats).toEqual({tessellatedMeshes: 2, reusedMeshes: 0});
    }
  });
});
