import fs from 'node:fs';
import { basename, dirname, join, resolve } from 'node:path';
import { encodeMesh } from './mesh-codec';

// Global CLI users have no local npm package for an editor to resolve.
declare const __DOMIRO_BEHAVIOR_TYPES__: string;

const projectFile = 'domiro.project.json';
const sceneFile = 'scenes/desk.scene.json';
const modelFile = 'models/desk.model.json';
const meshFile = 'meshes/desk.mesh';

const scene = {
  format: 'domiro.scene/1',
  instances: [{ id: 'desk-01', model: modelFile }],
};
const model = { format: 'domiro.model/1', meshes: [meshFile] };

const vertex = (id: string, x: number, y: number, z: number) => ({ id, position: [x, y, z] as [number, number, number] });
const uvs = [[0, 0], [1, 0], [1, 1], [0, 1]] as const;
const quad = (id: string, ...vertices: [string, string, string, string]) => ({
  id,
  corners: vertices.map((vertex, i) => ({ vertex, uv: uvs[i]! })),
});

// The front rectangle is smaller than the back so the beveled sides also
// show in a head-on view. Each face winds counterclockwise from outside.
const mesh = {
  format: 'domiro.mesh/1',
  vertices: [
    vertex('a', -.42, -.34, .44), vertex('b', .42, -.34, .44),
    vertex('c', .42, .34, .44), vertex('d', -.42, .34, .44),
    vertex('e', -.68, -.50, -.36), vertex('f', .68, -.50, -.36),
    vertex('g', .68, .50, -.36), vertex('h', -.68, .50, -.36),
  ],
  faces: [
    quad('front', 'a', 'b', 'c', 'd'), quad('back', 'e', 'h', 'g', 'f'),
    quad('bottom', 'e', 'f', 'b', 'a'), quad('right', 'b', 'f', 'g', 'c'),
    quad('top', 'd', 'c', 'g', 'h'), quad('left', 'e', 'a', 'd', 'h'),
  ],
};

export function initProject(directory: string): { projectRoot: string; projectId: string; source: string } {
  const projectRoot = resolve(directory);
  const source = join(projectRoot, projectFile);
  const slug = basename(projectRoot).toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '');
  const projectId = `domiro.${slug || 'desk'}`;
  let staging: string | undefined;
  let removedEmptyDirectory = false;
  try {
    const existing = fs.lstatSync(projectRoot, { throwIfNoEntry: false });
    if (existing && (!existing.isDirectory() || fs.readdirSync(projectRoot).length !== 0)) {
      throw Error('expected a new or empty directory');
    }

    staging = fs.mkdtempSync(join(dirname(projectRoot), '.domiro-init-'));
    const write = (path: string, value: object) => {
      fs.writeFileSync(join(staging!, path), `${JSON.stringify(value, null, 2)}\n`, { flag: 'wx' });
    };
    for (const path of [sceneFile, modelFile, meshFile]) fs.mkdirSync(join(staging, dirname(path)));
    write(projectFile, { format: 'domiro.project/1', application: { id: projectId, entryScene: sceneFile } });
    write(sceneFile, scene);
    write(modelFile, model);
    fs.writeFileSync(join(staging, meshFile), encodeMesh(mesh), { flag: 'wx' });
    const declarations = typeof __DOMIRO_BEHAVIOR_TYPES__ === 'string'
      ? __DOMIRO_BEHAVIOR_TYPES__
      : fs.readFileSync(new URL('../packaging/behavior.d.ts', import.meta.url), 'utf8');
    fs.writeFileSync(join(staging, 'domiro.behavior.d.ts'), declarations, { flag: 'wx' });

    if (existing) {
      // Windows cannot rename over an existing directory. rmdir is deliberately
      // non-recursive: if files appeared during staging, it must fail safely.
      fs.rmdirSync(projectRoot);
      removedEmptyDirectory = true;
    }
    fs.renameSync(staging, projectRoot);
    staging = undefined;
    return { projectRoot, projectId, source };
  } catch (error) {
    if (removedEmptyDirectory) {
      try {
        fs.mkdirSync(projectRoot);
      } catch (restoreError) {
        // Another writer may now own the path; do not disturb it.
        if ((restoreError as NodeJS.ErrnoException).code !== 'EEXIST') {
          throw Error(`${projectRoot}: ${String(error)}; could not restore the empty directory: ${String(restoreError)}`, { cause: error });
        }
      }
    }
    throw Error(`${projectRoot}: ${error instanceof Error ? error.message : String(error)}`, { cause: error });
  } finally {
    if (staging !== undefined) fs.rmSync(staging, { recursive: true, force: true });
  }
}
