// SPDX-License-Identifier: MIT
// Build domiro-displaced-shadow-probe from scripts/shader-shadow-probe.
// Set DOMIRO_SHADOW_PLAYER to a matching Player for the stock parity check.
import assert from 'node:assert/strict';
import { fixtureBytes } from './fixture-bytes';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [probe, godot, glslang, ...backends] = process.argv.slice(2);
assert(probe && godot && glslang && backends.length &&
  backends.every(x => x === 'vulkan' || x === 'opengl'),
  'usage: bun scripts/shader-displaced-shadow-smoke.ts PROBE GODOT_DIR GLSLANG_DIR BACKEND...');
const output = mkdtempSync(join(os.tmpdir(), 'domiro-displaced-shadow-'));
const source = join(output,'author');
mkdirSync(source);
const written: string[] = [];
const serialize = (value: string | object) => typeof value === 'string' ? value : fixtureBytes(value);
const put = (name: string, value: string | object) => {
  const path = join(source, name);
  writeFileSync(path, serialize(value), {flag:'wx'});
  written.push(path);
};
const replaceFixture = (name: string, value: string | object) => {
  const path = join(source, name);
  assert(written.includes(path));
  writeFileSync(path, serialize(value));
};
const run = (...argv: string[]) => {
  const result = Bun.spawnSync(argv, {timeout:60_000});
  const stdout = result.stdout.toString();
  assert.equal(result.exitCode, 0, `${argv[0]}\n${stdout}\n${result.stderr}`);
  return stdout;
};
const shaderTools = {godotDirectory:resolve(godot), glslangDirectory:resolve(glslang)};
const marker = {format:'domiro.project/1', application:{id:'domiro.conformance.displaced-shadow', entryScene:'ds.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:240,height:160}}]},
  cameras:[{id:'front',projection:'orthographic',eye:[0,0,7],target:[0,0,0],up:[0,1,0],orthoHeight:4}],
  viewports:[{id:'view',camera:'front'}], rendering:{directionalShadows:true}};
const scene = (shader: boolean, x: number) => ({format:'domiro.scene/1',
  lights:[{id:'key',type:'directional',direction:[.8,0,.6],color:[1,1,1],intensity:1}],
  instances:[{id:'receiver',model:'ds-receiver.model.json',receiveShadow:true},
    {id:'caster',model:shader?'ds-shader.model.json':'ds-plain.model.json',castShadow:true,
    transform:{translation:[x,0,3.6],scale:[2,1,1]}}]});
const mesh = (halfX: number, halfY: number, material?: string) => {
  const vertices = [[-halfX,-halfY,0],[halfX,-halfY,0],[halfX,halfY,0],[-halfX,halfY,0]]
    .map((position,i) => ({id:`v${i}`,position}));
  const faces = [[0,1,2],[0,2,3]].map((ids,i) => ({id:`t${i}`, ...(material ? {material} : {}),
    corners:ids.map(index => ({vertex:vertices[index]!.id,uv:[0,0],normal:[0,0,1]}))}));
  return {format:'domiro.mesh/1',vertices,faces};
};
const pack = (variant: string) => {
  const {files,manifest} = compileScenePackage(source,{shaderTools});
  assert.equal(Boolean(manifest.shaderPrograms),variant==='authored');
  assert.equal(manifest.renderQuality?.directionalShadows,true);
  for (const [name,content] of files) {
    const path=join(output,variant,name);
    mkdirSync(dirname(path),{recursive:true});
    writeFileSync(path,content);
  }
};

try {
  put('domiro.project.json',marker);
  put('ds.scene.json',scene(true,4));
  for (const model of ['receiver','shader','plain'])
    put(`ds-${model}.model.json`,{format:'domiro.model/1',meshes:[`ds-${model}.mesh`]});
  put('ds-receiver.mesh',mesh(2.6,1.4));
  put('ds-shader.mesh',mesh(.4,.45,'ds.material.json'));
  put('ds-plain.mesh',mesh(.4,.45));
  put('ds.material.json',{format:'domiro.material/1',shader:'ds.gdshader'});
  put('ds.gdshader',`shader_type spatial;
render_mode unshaded, cull_front;
uniform float shift_x = 0.75;
void vertex() { VERTEX.x += shift_x; }
void fragment() { ALBEDO = vec3(1.0, 0.0, 1.0); }
`);
  // Camera right edge is x=3. Rest caster starts at x=3.2; both positive local
  // shifts keep it fully off camera. The light ray shifts the receiver footprint
  // by -(0.8/0.6)*3.6=-4.8 in world X. Its three centers: -.8, .7, 1.7.
  // The CCW plane is back-facing under the Godot CW convention, so cull_front keeps it.
  pack('authored');
  for (const [variant,x] of [['bind',4],['post',5.5],['moved',6.5]] as const) {
    replaceFixture('ds.scene.json',scene(false,x));
    pack(variant);
  }
  replaceFixture('ds.scene.json',scene(true,4));
  replaceFixture('ds.gdshader',`shader_type spatial;
render_mode unshaded, cull_disabled;
void vertex() { POSITION = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0); }
void fragment() { ALBEDO = vec3(1.0, 0.0, 1.0); }
`);
  assert.throws(() => compileScenePackage(source,{shaderTools}), /POSITION.*(?:shadow|world)|(?:shadow|world).*POSITION/i);
  for (const backend of backends) {
    console.log(run(resolve(probe),output,backend).trim());
    if (process.env.DOMIRO_SHADOW_PLAYER) {
      const tga=join(output,`${backend}-player.tga`);
      run(resolve(process.env.DOMIRO_SHADOW_PLAYER),'--render-manifest',join(output,'authored','app.manifest.json'),
        '--backend','gpu','--gpu-backend',backend,'--output',tga);
      assert(readFileSync(tga).equals(readFileSync(join(output,'authored-initial.tga'))),
        `${backend}: stock Player output differs from retained probe`);
    }
    console.log(run(resolve(probe),output,backend,'--taa').trim());
  }
} finally {
  for (const path of written.reverse()) unlinkSync(path);
  if (process.env.DOMIRO_SHADOW_SMOKE_KEEP_PACK === '1') console.error(`preserved shadow fixture: ${output}`);
  else rmSync(output,{recursive:true,force:true});
}
