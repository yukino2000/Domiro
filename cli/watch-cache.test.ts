import { expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { initProject } from './init';
import { decodeMesh, encodeMesh } from './mesh-codec';
import type { Mesh } from './mesh-edit';
import { watchCache, watchSourcePreview } from './watch-cache';

test('desktop watch rejects a cache nested under the source before building', async () => {
  const temp = mkdtempSync(join(tmpdir(), 'domiro-watch-nested-'));
  try {
    const root = join(temp, 'source');
    initProject(root);
    await expect(watchSourcePreview(root, join(root, 'cache'), 'not-a-player',
      new AbortController().signal, async () => { throw Error('unexpected revision'); }))
      .rejects.toThrow('watch cache must be outside the project');
  } finally {
    rmSync(temp, { recursive: true, force: true });
  }
});

test('watch rejects a broken mesh without switching current, then publishes the repaired revision', async () => {
  const temp = mkdtempSync(join(tmpdir(), 'domiro-watch-'));
  const root = join(temp, 'source'), cache = join(temp, 'cache');
  // Real OS file notifications + native player; deadline only releases the watcher on failure.
  const stop = new AbortController(), timer = setTimeout(() => stop.abort(), 12_000);
  try {
    initProject(root);
    const mesh = join(root, 'meshes', 'desk.mesh'), original = decodeMesh(readFileSync(mesh)) as Mesh;
    const player = resolve(import.meta.dir, '../dist', process.platform === 'win32' ? 'domiro-player.exe' : 'domiro-player');
    let first: string | undefined;
    const states: string[] = [];
    await watchCache(root, cache, player, stop.signal, async row => {
      const event = row as {state:string,revision?:string,lastPublished?:string};
      const current = JSON.parse(readFileSync(join(cache,'current.json'),'utf8')).revision;
      states.push(event.state);
      if (states.length === 1) {
        expect(event.state).toBe('published');
        expect(event.revision).toBe(current);
        first = current;
        writeFileSync(mesh, '{}');
      } else if (states.length === 2) {
        expect(event.state).toBe('rejected');
        expect(event.lastPublished).toBe(first);
        expect(current).toBe(first);
        writeFileSync(mesh, encodeMesh(original));
      } else if (states.length === 3) {
        expect(event.state).toBe('published');
        expect(current).toBe(first);
        original.vertices.forEach((v:{position:number[]}) => v.position[1] += .25);
        writeFileSync(mesh, encodeMesh(original));
      } else {
        expect(event.revision).toBe(current);
        expect(current).not.toBe(first);
        stop.abort();
      }
    });
    expect(states).toEqual(['published','rejected','published','published']);
  } finally { clearTimeout(timer); stop.abort(); rmSync(temp,{recursive:true,force:true}); }
}, 16_000);
