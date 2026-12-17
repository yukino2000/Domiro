// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {existsSync,mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';
import {inspectScene} from '../cli/assets';

const [player,probe,godot,glslang]=process.argv.slice(2);
assert(player&&probe&&godot&&glslang,'usage: bun scripts/spatial-model-points-smoke.ts PLAYER OWNERSHIP_PROBE GODOT_DIR GLSLANG_DIR');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const temp=mkdtempSync(join(os.tmpdir(),'domiro-model-points-')),source=join(temp,'source');
const put=(name:string,value:object|string)=>writeFileSync(join(source,name),typeof value==='string'?value:fixtureBytes(value));
const shader=`shader_type spatial;
render_mode unshaded;
void vertex() { POINT_SIZE = VERTEX.x < -1.0 ? 25.0 : 9.0; }
void fragment() {
  if (POINT_COORD.x > 0.72 && POINT_COORD.y > 0.72) discard;
  ALBEDO = vec3(step(0.5, POINT_COORD.x), step(0.5, POINT_COORD.y), 1.0);
}`;
const pointVertices=[[-2,1,0],[-.5,1,0],[-.5,-.5,0],[-2,-.5,0]].map((position,i)=>
  ({id:`v${i}`,position,...(i===0?{weights:{root:1}}:{})}));
const faces=[{id:'seam-a',corners:[0,1,2].map(i=>({vertex:`v${i}`,uv:[0,0]}))},
  {id:'seam-b',corners:[0,2,3].map(i=>({vertex:`v${i}`,uv:[1,1]}))}];
const pointMesh={format:'domiro.mesh/1',primitive:'points',material:'point.material.json',vertices:pointVertices,faces};
const identity=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
const clip=(a:number[],b:number[])=>({format:'domiro.clip/1',rig:'fixture',duration:1,
  tracks:[{joint:'root',translation:[{time:0,value:a},{time:1,value:b}]}]});
const move=[.65,.45,0];
const tag={format:'domiro.project/1',application:{id:'domiro.conformance.model-points',entryScene:'fixture.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:240,height:200}}]},
  cameras:[{id:'camera',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:5}],
  viewports:[{id:'view',camera:'camera'}]};
function model(id:string,vertices:number[][],points=false) {
  const material=`${id}.material.json`,mesh=`${id}.mesh`,name=`${id}.model.json`;
  if(!points) {
    put(material,{format:'domiro.material/1',shader:`${id}.gdshader`});
    put(`${id}.gdshader`,'shader_type spatial; render_mode unshaded, cull_disabled; void fragment(){ALBEDO=vec3(1.0,0.0,0.0);}');
    put(mesh,{format:'domiro.mesh/1',vertices:vertices.map((position,i)=>({id:`v${i}`,position})),
      faces:[{id:'f',material,corners:vertices.map((_,i)=>({vertex:`v${i}`,uv:[0,0]}))}]});
  }
  put(name,{format:'domiro.model/1',meshes:[mesh]});
  return {id,model:name};
}
function seal(name:string) {
  const dir=join(temp,name);
  const {files}=compileScenePackage(source,{shaderTools});
  for(const [path,bytes] of files) {
    assert(!/\.(?:gdshader(?:inc)?|shader)$/.test(path));
    const file=join(dir,path);mkdirSync(dirname(file),{recursive:true});writeFileSync(file,bytes,{flag:'wx'});
  }
  const manifest=join(dir,'app.manifest.json');
  const scene=readFileSync(join(dir,JSON.parse(readFileSync(manifest,'utf8')).renderScene),'utf8');
  assert.deepEqual([...scene.matchAll(/^points (\d+) /gm)].map(m=>+m[1]!),[3,1]);
  assert.equal([...scene.matchAll(/^triangle /gm)].length,3);
  return manifest;
}
function run(backend:string,args:string[]) {
  const result=Bun.spawnSync(args,{timeout:60_000});
  const log=`${result.stdout}\n${result.stderr}`;
  assert.equal(result.exitCode,0,log);
  assert.match(log,new RegExp(`^backend=${backend}\\r?$`,'m'));
  assert.match(log,new RegExp(`^interface=${backend==='opengl'?'WGL':'vulkan-1\\.dll'}\\r?$`,'m'));
  assert.match(log,/^known_software=no\r?$/m);assert.match(log,/^fallback_reason=\r?$/m);
  return /^renderer=[^\r\n]+/m.exec(log)?.[0]??'';
}
try {
  mkdirSync(source);
  put('point.gdshader',shader);
  put('point.material.json',{format:'domiro.material/1',shader:'point.gdshader'});
  put('posed.mesh',pointMesh);
  put('fixture.scene.json',{format:'domiro.scene/1',instances:[model('posed',[],true),
    model('occluder',[[-.77,-.75,1],[-.23,-.75,1],[-.5,-.22,1]]),
    model('control',[[1,-.6,0],[2.4,-.6,0],[1.7,.9,0]]),
    // A covered pixel stays point-owned even when a farther face is drawn later.
    model('far',[[-.62,.87,-1],[-.38,.87,-1],[-.5,1.13,-1]])]});
  put('fixture.rig.json',{format:'domiro.rig/1',id:'fixture',joints:[{id:'root',parent:null}]});
  put('fixture.skin.json',{format:'domiro.skin/1',rig:'fixture',mesh:'posed.mesh',modelFromRig:identity,inverseBind:{root:identity}});
  put('rise.clip.json',clip([0,0,0],move));
  put('moved.clip.json',clip(move,move));
  const marker=(moved:boolean)=>({...tag,deformation:[{instance:'posed',rig:'fixture.rig.json',
    skins:[{mesh:'posed.mesh',skin:'fixture.skin.json'}],clips:{rise:'rise.clip.json',moved:'moved.clip.json'},
    ...(moved?{restClip:'moved'}:{})}]});
  put('domiro.project.json',marker(false));
  const inspected=inspectScene(source,undefined,shaderTools).meshes[0];
  assert.deepEqual(inspected.vertices.map(v=>v.sourceVertexId),['v0','v1','v2','v3']);
  assert.equal(inspected.triangles.length,0);
  const rest=seal('rest');
  put('domiro.project.json',marker(true));const moved=seal('moved');
  const {primitive:_points,material:_material,...flat}=pointMesh;
  put('posed.mesh',{...flat,faces:faces.map(f=>({...f,material:'point.material.json'}))});
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/POINT_SIZE and POINT_COORD require a point mesh/);
  rmSync(source,{recursive:true});assert(!existsSync(source));
  for(const backend of ['vulkan','opengl']) {
    const output=join(temp,backend);mkdirSync(output);
    for(const [name,manifest] of [['rest',rest],['moved',moved]] as const) {
      const file=join(output,`${name}.tga`);
      run(backend,[resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,
        '--output',file]);
      const bytes=readFileSync(file);
      assert.equal(bytes.readUInt16LE(12),240);assert.equal(bytes.readUInt16LE(14),200);assert(bytes[17]!&32);
      const pixel=(x:number,y:number)=>{const j=18+bytes[0]!+4*(y*240+x);return [bytes[j+2],bytes[j+1],bytes[j],bytes[j+3]];};
      const at=name==='rest'?[40,60]:[66,42];
      const [x,y]=at;
      const checks=[[x-6,y-6,[0,0,255,255]],[x+6,y-6,[255,0,255,255]],
        [x-6,y+6,[0,255,255,255]],[x+9,y+9,[0,0,0,0]],[x-15,y,[0,0,0,0]],
        [100,60,[255,255,255,255]],[108,60,[0,0,0,0]],[70,90,[0,0,0,0]],
        [100,120,[255,0,0,255]],[188,102,[255,0,0,255]]] as const;
      for(const [a,b,expect] of checks) assert.deepEqual(pixel(a,b),[...expect],`${backend}/${name} ${a},${b}`);
    }
    const device=run(backend,[resolve(probe),rest,backend,output]);
    for(const name of ['rest','moved']) {
      assert(readFileSync(join(output,`${name}.tga`)).equals(readFileSync(join(output,`${name}-native.tga`))),
        `${backend}: stock vs native ${name}`);
    }
    console.log(`${backend}: ${device}; source-free stock color at rest and skinned pose, native depth/coverage ownership, no fallback`);
  }
} finally {
if(process.env.DOMIRO_KEEP_MODEL_POINTS==='1') console.log(`Retained ${temp}`);
  else rmSync(temp,{recursive:true,force:true});
}
