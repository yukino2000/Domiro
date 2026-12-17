// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player, probe, godot, glslang] = process.argv.slice(2).map(p=>resolve(p));
assert(player && probe && godot && glslang, 'usage: bun scripts/shadow-receiver-smoke.ts PLAYER PROBE GODOT_DIR GLSLANG_DIR');
const root=mkdtempSync(join(os.tmpdir(),'domiro-shadow-receiver-'));
const source=join(root,'source');
const shaderTools={godotDirectory:godot, glslangDirectory:glslang};
const put=(name:string,value:object)=>writeFileSync(join(source,name),fixtureBytes(value));
function run(args:string[], reject?:RegExp) {
  const child=Bun.spawnSync(args,{timeout:120_000});
  const report=child.stdout.toString()+child.stderr.toString();
  if(reject){assert.notEqual(child.exitCode,0,report);assert.match(report,reject);}
  else assert.equal(child.exitCode,0,`${args.join(' ')}\n${report}`);
  return report;
}
const project={format:'domiro.project/1',application:{id:'domiro.test.shadow.receiver',entryScene:'scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'overlay',transparent:true,borderless:true,resizable:false,
    extent:{mode:'fixed',unit:'dip',width:240,height:160}}]},
  cameras:[{id:'front',projection:'orthographic',eye:[0,0,7],target:[0,0,0],up:[0,1,0],orthoHeight:4}],
  viewports:[{id:'view',camera:'front'}],rendering:{directionalShadows:true}};
const key={type:'directional',id:'key',direction:[.8,0,.6],color:[1,1,1],intensity:1};
const fill={...key,id:'fill',direction:[0,0,1],intensity:.2};
const omni={type:'omni',id:'omni',position:[8,0,7.2],range:18,decay:2,color:[1,1,1],intensity:1,shadows:true};
const instances=[{id:'floor',model:'floor.model.json',receiveShadow:true},
  {id:'caster',model:'caster.model.json',castShadow:true,transform:{translation:[4,0,3.6]}},
  {id:'other',model:'other.model.json',transform:{translation:[0,1,-.1]}}];
function model(id:string,hx:number,hy:number,material?:string) {
  const vertices=[[-hx,-hy,0],[hx,-hy,0],[hx,hy,0],[-hx,hy,0]].map((position,i)=>({id:`v${i}`,position}));
  const faces=[[0,1,2],[0,2,3]].map((indices,i)=>({id:`face${i}`, ...(material?{material}:{}),
    corners:indices.map(index=>({vertex:`v${index}`,uv:[0,0],normal:[0,0,1]}))}));
  put(`${id}.mesh`,{format:'domiro.mesh/1',vertices,faces});
  put(`${id}.model.json`,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
}
type Packed = {release:string; manifestPath:string};
function pack(name:string,lights:object[],rows:object[]=instances,authored=project):Packed {
  put('domiro.project.json',authored);
  put('scene.json',{format:'domiro.scene/1',lights,instances:rows});
  const release=join(root,name);
  const {files}=compileScenePackage(source,{shaderTools});
  for(const [file,content] of files){const path=join(release,file);mkdirSync(dirname(path),{recursive:true});writeFileSync(path,content);}
  const manifestPath=join(release,'app.manifest.json');
  return {release,manifestPath};
}
function render({release,manifestPath}:Packed, driver='vulkan',reject?:RegExp){
  const image=join(release,`${driver}.tga`);
  const report=run([player,'--render-manifest',manifestPath,'--backend','gpu','--gpu-backend',driver,'--output',image],reject);
  if(reject){assert(!existsSync(image));return ()=>[];}
  assert.match(report,/backend=vulkan/);assert.match(report,/known_software=no/);
  const bytes=readFileSync(image);
  assert.equal(bytes.readUInt16LE(12),240);assert.equal(bytes.readUInt16LE(14),160);assert.equal(bytes[16],32);
  return (x:number,y=0)=>{
    const row=Math.trunc(80-y*40),column=Math.trunc(120+x*40);
    const p=18+bytes[0]!+4*((bytes[17]!&32?row:159-row)*240+column);
    return [bytes[p+2]!,bytes[p+1]!,bytes[p]!,bytes[p+3]!];
  };
}
try {
  mkdirSync(source);
  model('floor',2.8,1.6,'floor.material.json');model('caster',.4,.45);model('other',.25,.25,'other.material.json');
  put('other.material.json',{format:'domiro.material/1',baseColorFactor:[0,1,0,1],
    fragment:{nodes:[{id:'c',op:'baseColor'}],output:'c'}});
  const floor=(options:object)=>put('floor.material.json',{format:'domiro.material/1',...options});
  const moved=[instances[0]!,{...instances[1]!,transform:{translation:[5.6,0,3.6]}},instances[2]!];
  floor({shadowOnly:true});
  const before=pack('before',[key]);const after=pack('after',[key],moved);
  const multiple=pack('multiple',[key,fill]);
  const absent=pack('absent',[]);const noCaster=pack('no-caster',[key],[instances[0]!,instances[2]!]);
  const noShadow=pack('disabled',[key],instances,{...project,rendering:{directionalShadows:false}});
  const local=pack('local',[omni]);
  const localOff=pack('local-disabled',[{...omni,shadows:false}]);
  assert.throws(()=>pack('rejected',[key],[{...instances[0]!,receiveShadow:false},...instances.slice(1)]),/requires triangle mesh with receiveShadow/);
  floor({shadowOnly:true,alphaMode:'blend'});
  assert.throws(()=>pack('conflict',[key]),/shadowOnly cannot be combined/);
  floor({});const ordinary=pack('ordinary',[key]);
  floor({shader:'receiver.gdshader'});
  const shader=join(source,'receiver.gdshader');
  writeFileSync(shader,`shader_type spatial; render_mode shadow_to_opacity,cull_disabled,specular_disabled;
void fragment() { ALBEDO = vec3(1.0); ALPHA = 0.65; }`);
  const litProject={...project,environment:{ambient:{source:'color',color:[.25,0,0]}}};
  const godotShadow=pack('godot-shadow',[key],instances,litProject);
  const godotFill=pack('godot-fill',[key,fill],instances,litProject);
  const godotAbsent=pack('godot-absent',[],instances,litProject);
  writeFileSync(shader,`shader_type spatial; render_mode shadow_to_opacity; void fragment() { ALBEDO = vec3(1.0); }`);
  assert.throws(()=>pack('missing-alpha',[key],instances,litProject),/shadow_to_opacity requires fragment ALPHA/);
  rmSync(source,{recursive:true});
  const clear=[0,0,0,0];
  const first=render(before), second=render(after), mixed=render(multiple), close=render(local);
  for(const [read,shade,empty] of [[first,-.8,.8],[second,.8,-.8],[mixed,-.8,.8],[close,0,1.6]] as const){
    assert.deepEqual(read(shade),[0,0,0,255]);assert.deepEqual(read(empty),clear);assert.deepEqual(read(0,1),[0,255,0,255]);
  }
  for(const p of [absent,noCaster,noShadow,localOff]){const read=render(p);assert.deepEqual(read(-.8),clear);assert.deepEqual(read(0),clear);}
  const ordinaryFrame=render(ordinary);
  assert.equal(ordinaryFrame(-.8)[3],255);assert.equal(ordinaryFrame(.8)[3],255);
  assert(ordinaryFrame(.8)[0]!>ordinaryFrame(-.8)[0]!+40);
  const optical=render(godotShadow), optFill=render(godotFill), optAbsent=render(godotAbsent);
  assert.deepEqual(optical(.8),clear);
  for(const p of [optical(-.8),optAbsent(.8)])assert(Math.abs(p[3]!-64)<=2,`Godot ambient opacity cap: ${p}`);
  assert.deepEqual(optFill(-.8),clear,'second unoccluded directional light clears opacity in Godot, not in shadowOnly');
  render(before,'opengl',/shadow compositing requires Vulkan/);
  render(godotShadow,'opengl',/ambient environment and camera exposure require Vulkan|shadow compositing requires Vulkan/);
  console.log(run([probe,join(before.release,'scene.render')]).trim());
  if (process.platform==='win32' && process.argv[6] && process.argv[7])
    console.log(run([resolve(process.argv[6]),resolve(process.argv[7]),player,before.manifestPath]).trim());
  console.log(JSON.stringify({shadow:first(-.8),moved:second(.8),old:second(-.8),local:close(0),registered:optical(-.8),registeredWithFill:optFill(-.8),registeredWithoutLights:optAbsent(.8)}));
} finally {rmSync(root,{recursive:true,force:true});}
