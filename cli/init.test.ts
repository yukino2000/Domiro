import { expect, spyOn, test } from 'bun:test';
import fs from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { decodeMesh } from './mesh-codec';
import { initProject } from './init';

function withParent(run: (parent: string) => void): void {
  const parent = fs.mkdtempSync(join(tmpdir(), 'domiro-init-test-'));
  try {
    run(parent);
  } finally {
    fs.rmSync(parent, { recursive: true, force: true });
  }
}

const json = <T>(file: string): T => file.endsWith('.mesh')
  ? decodeMesh(fs.readFileSync(file)) as T : JSON.parse(fs.readFileSync(file, 'utf8'));
type Point = [number, number, number];

for (const existing of [false, true]) {
  const target = existing ? 'an existing empty' : 'a fresh';
  test(`init writes a closed, counterclockwise editable mesh in ${target} directory`, () => {
    withParent(parent => {
      const root = join(parent, '桌面项目');
      if (existing) fs.mkdirSync(root);
      const result = initProject(root);
      const project = json<{ format: string; application: { id: string; entryScene: string } }>(result.source);
      expect(result).toEqual({ projectRoot: root, projectId: project.application.id, source: join(root, 'domiro.project.json') });
      expect(project.format).toBe('domiro.project/1');
      expect(project.application.id.trim()).not.toBe('');

      const scene = json<{ format: string; instances: { id: string; model: string }[] }>(join(root, project.application.entryScene));
      expect(scene).toEqual({ format: 'domiro.scene/1', instances: [{ id: 'desk-01', model: 'models/desk.model.json' }] });
      const model = json<{ format: string; meshes: string[] }>(join(root, scene.instances[0]!.model));
      expect(model).toEqual({ format: 'domiro.model/1', meshes: ['meshes/desk.mesh'] });
      const mesh = json<{
        format: string;
        vertices: { id: string; position: Point }[];
        faces: { id: string; corners: { vertex: string; uv: [number, number] }[] }[];
      }>(join(root, model.meshes[0]!));
      expect(mesh.format).toBe('domiro.mesh/1');
      const positions = new Map(mesh.vertices.map(vertex => [vertex.id, vertex.position]));
      expect(positions.size).toBe(mesh.vertices.length);
      for (const position of positions.values()) {
        expect(position).toHaveLength(3);
        expect(position.every(value => Number.isFinite(value) && Math.abs(value) <= 0.8)).toBe(true);
      }

      const edges = new Map<string, number>();
      for (const face of mesh.faces) {
        const points = face.corners.map(corner => {
          const position = positions.get(corner.vertex);
          if (!position) throw Error(`missing vertex ${corner.vertex}`);
          expect(corner.uv).toHaveLength(2);
          expect(corner.uv.every(value => Number.isFinite(value) && value >= 0 && value <= 1)).toBe(true);
          return position;
        });
        for (let i = 0; i < face.corners.length; ++i) {
          const start = face.corners[i]!.vertex;
          const end = face.corners[(i + 1) % face.corners.length]!.vertex;
          const key = [start, end].sort().join(':');
          edges.set(key, (edges.get(key) ?? 0) + 1);
        }
        const [a, b, c] = points;
        if (!a || !b || !c) throw Error(`missing corners for face ${face.id}`);
        const ab: Point = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
        const ac: Point = [c[0] - a[0], c[1] - a[1], c[2] - a[2]];
        const normal: Point = [ab[1] * ac[2] - ab[2] * ac[1], ab[2] * ac[0] - ab[0] * ac[2], ab[0] * ac[1] - ab[1] * ac[0]];
        // The origin is inside the starter mesh: outward normals point away from it.
        expect(normal[0] * a[0] + normal[1] * a[1] + normal[2] * a[2]).toBeGreaterThan(0);
        if (face.id === 'front') expect(normal[2]).toBeGreaterThan(0);
      }
      expect(mesh.faces.some(face => face.id === 'front')).toBe(true);
      expect([...edges.values()].every(uses => uses === 2)).toBe(true);
      expect(fs.readdirSync(parent)).toEqual(['桌面项目']);
    });
  });

  test(`init rolls back ${target} directory when publication fails`, () => {
    withParent(parent => {
      const root = join(parent, 'desk');
      if (existing) fs.mkdirSync(root);
      const rename = spyOn(fs, 'renameSync').mockImplementation(() => { throw new Error('publication interrupted'); });
      try {
        expect(() => initProject(root)).toThrow('publication interrupted');
      } finally {
        rename.mockRestore();
      }
      expect(fs.readdirSync(parent)).toEqual(existing ? ['desk'] : []);
      if (existing) expect(fs.readdirSync(root)).toEqual([]);
    });
  });
}

test('init refuses a nonempty directory (including dotfiles) and leaves it unchanged', () => {
  withParent(parent => {
    const root = join(parent, 'desk');
    fs.mkdirSync(root);
    const sentinel = join(root, '.keep');
    fs.writeFileSync(sentinel, 'original contents');
    expect(() => initProject(root)).toThrow('expected a new or empty directory');
    expect(fs.readdirSync(root)).toEqual(['.keep']);
    expect(fs.readFileSync(sentinel, 'utf8')).toBe('original contents');
    expect(fs.readdirSync(parent)).toEqual(['desk']);
  });
});

test('init does not overwrite a concurrent writer at the publication path', () => {
  withParent(parent => {
    const root = join(parent, 'desk');
    fs.mkdirSync(root);
    const sentinel = join(root, 'keep.txt');
    const renameSync = fs.renameSync.bind(fs);
    const rename = spyOn(fs, 'renameSync').mockImplementation((from, to) => {
      fs.mkdirSync(root);
      fs.writeFileSync(sentinel, 'concurrent contents');
      renameSync(from, to);
    });
    try {
      expect(() => initProject(root)).toThrow();
    } finally {
      rename.mockRestore();
    }
    expect(fs.readdirSync(parent)).toEqual(['desk']);
    expect(fs.readdirSync(root)).toEqual(['keep.txt']);
    expect(fs.readFileSync(sentinel, 'utf8')).toBe('concurrent contents');
  });
});
