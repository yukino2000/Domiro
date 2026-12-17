// SPDX-License-Identifier: MIT
import { expect, test } from 'bun:test';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { inspectScene, createMeshBuildSession } from './assets';
import { decodeMesh } from './mesh-codec';
import { initProject } from './init';
import { migrateProject } from '../scripts/migrate-mesh';

function cli(...args: string[]) {
  const result = spawnSync(process.execPath, [join(import.meta.dir,'domiro.ts'), ...args], {encoding:'utf8'});
  if (result.error || result.status !== 0) throw result.error ?? Error(result.stderr);
  return JSON.parse(result.stdout);
}

test('edit and split write only binary files; a bad update does not poison the cache', () => {
  const root = mkdtempSync(join(tmpdir(), 'mesh-cli-'));
  try {
    initProject(root);
    const path = join(root,'meshes/desk.mesh'), next = join(root,'edited.mesh');
    const session = createMeshBuildSession(root);
    const original = inspectScene(root,session);
    const doc = cli('mesh','inspect',path);
    expect(doc).toEqual(decodeMesh(readFileSync(path)));
    cli('mesh','split-edge',path,'a','b','0.5','mid','--output',next);
    const split = readFileSync(next);
    expect(cli('mesh','inspect',next).vertices).toHaveLength(doc.vertices.length+1);
    const op = JSON.stringify({op:'mesh.move',vertices:doc.vertices.map((v:{id:string})=>v.id),delta:[1,0,0]});
    expect(() => cli('mesh','edit',path,'--op',op,'--output',next)).toThrow();
    expect(readFileSync(next)).toEqual(split);
    const moved = join(root,'moved.mesh');
    cli('mesh','edit',path,'--op',op,'--output',moved);
    writeFileSync(path,readFileSync(moved));
    const updated = inspectScene(root,session);
    expect(updated.meshes[0].vertices[0].position[0]).toBeCloseTo(original.meshes[0].vertices[0].position[0]+1);
    writeFileSync(path,JSON.stringify(doc));
    expect(() => inspectScene(root,session)).toThrow(/Zstd/);
    expect(() => cli('mesh','inspect',path)).toThrow(/Zstd/);
    writeFileSync(path,readFileSync(moved));
    expect(inspectScene(root,session)).toEqual(updated);
  } finally { rmSync(root,{force:true,recursive:true}); }
}, 30000);

test('offline conversion requires a separate new destination and leaves the original intact', () => {
  const parent = mkdtempSync(join(tmpdir(),'mesh-migrate-'));
  try {
    const root = join(parent,'old'), target = join(parent,'new');
    mkdirSync(root);
    const original = {format:'domiro.mesh/1',primitive:'points',vertices:[{id:'dot',position:[0,0,0]}]};
    const legacy = join(root,'a.mesh.json');
    writeFileSync(legacy,JSON.stringify(original));
    writeFileSync(join(root,'domiro.project.json'),JSON.stringify({label:'a.mesh.json',mesh:'a.mesh.json'}));
    expect(() => migrateProject(root,join(root,'nested'))).toThrow();
    writeFileSync(join(root,'a.mesh'),'collision');
    expect(() => migrateProject(root,target)).toThrow();
    expect(existsSync(target)).toBe(false);
    rmSync(join(root,'a.mesh'));
    expect(migrateProject(root,target).meshes).toBe(1);
    expect(JSON.parse(readFileSync(join(target,'domiro.project.json'),'utf8'))).toEqual({label:'a.mesh.json',mesh:'a.mesh'});
    expect(decodeMesh(readFileSync(join(target,'a.mesh')))).toEqual(original);
    const move = JSON.stringify({op:'mesh.move',vertices:['dot'],delta:[1,0,0]});
    const edited = join(target,'after.mesh');
    cli('mesh','edit',join(target,'a.mesh'),'--op',move,'--output',edited);
    expect(decodeMesh(readFileSync(edited))).toMatchObject({primitive:'points',vertices:[{id:'dot',position:[1,0,0]}]});
    expect(existsSync(join(target,'a.mesh.json'))).toBe(false);
    expect(JSON.parse(readFileSync(legacy,'utf8'))).toEqual(original);
    expect(() => migrateProject(root,target)).toThrow();
  } finally { rmSync(parent,{force:true,recursive:true}); }
});
