// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {existsSync,mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import {dirname,join,resolve} from 'node:path';
import {decodeMesh} from '../cli/mesh-codec';
import {compileScenePackage} from '../cli/app-pack';
import { fixtureBytes } from './fixture-bytes';

const [player,probe,godot,glslang]=process.argv.slice(2);
assert(player&&probe&&godot&&glslang,'usage: bun scripts/spatial-model-wireframe-smoke.ts PLAYER OWNERSHIP_PROBE GODOT_DIR GLSLANG_DIR');
const options={shaderTools:{godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)}};
const temp=mkdtempSync(join(os.tmpdir(),'domiro-model-wireframe-')),source=join(temp,'source');
const sha=(s:Uint8Array|string)=>createHash('sha256').update(s).digest('hex');
const put=(name:string,value:object|string)=>writeFileSync(join(source,name),typeof value==='string'?value:fixtureBytes(value));
const wire=`shader_type spatial;
render_mode unshaded, wireframe, cull_disabled;
void vertex(){ VERTEX.z += 0.05; }
void fragment(){ ALBEDO=vec3(0.0,1.0,0.0); }`;
const solid=wire.replace('wireframe, ','').replace('0.0,1.0,0.0','1.0,0.0,0.0');
const cull=`shader_type spatial;
render_mode unshaded, wireframe, cull_back;
void fragment(){ ALBEDO=vec3(0.0,0.0,1.0); }`;
const identity=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
const clip=(a:number[],b:number[])=>({format:'domiro.clip/1',rig:'wire',duration:1,
  tracks:[{joint:'root',translation:[{time:0,value:a},{time:1,value:b}]}]});
const move=[.5,.5,0];
const config={format:'domiro.project/1',application:{id:'domiro.conformance.model-wireframe',entryScene:'fixture.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:240,height:200}}]},
  cameras:[{id:'camera',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:5}],
  viewports:[{id:'view',camera:'camera'}]};
const face=(indices:number[],material:string,i:number)=>({id:`f${i}`,material,corners:indices.map(n=>({vertex:`v${n}`,uv:[0,0]}))});
function model(id:string,pixels:number[][],polygons:number[][],shader:string,skin=false) {
  const material=`${id}.material.json`,mesh=`${id}.mesh`,name=`${id}.model.json`;
  put(`${id}.gdshader`,shader);
  put(material,{format:'domiro.material/1',shader:`${id}.gdshader`});
  put(mesh,{format:'domiro.mesh/1',vertices:pixels.map(([x,y],i)=>({id:`v${i}`,
    position:[(x!+.5-120)/40,(100-y!-.5)/40,pixels[i]![2]??0],...(skin?{weights:{root:1}}:{})})),
    faces:polygons.map((indices,i)=>face(indices,material,i))});
  put(name,{format:'domiro.model/1',meshes:[mesh]});
  return {id,model:name};
}
function seal(name:string) {
  const dir=join(temp,name);
  const {files}=compileScenePackage(source,options);
  assert.match(String(files.get('scene.render')), /^DOMIRO_SCENE 14\n/);
  for(const [path,bytes] of files) {
    assert(!/\.(?:gdshader(?:inc)?|shader|mesh)$/.test(path));
    const file=join(dir,path);mkdirSync(dirname(file),{recursive:true});writeFileSync(file,bytes,{flag:'wx'});
  }
  const manifest=join(dir,'app.manifest.json');
  return manifest;
}
function run(backend:string,args:string[]) {
  const result=Bun.spawnSync(args,{timeout:60_000});
  const log=`${result.stdout}\n${result.stderr}`;
  assert.equal(result.exitCode,0,log);
  assert.match(log,new RegExp(`^backend=${backend}\\r?$`,'m'));
  assert.match(log,new RegExp(`^interface=${backend==='opengl'?'WGL':'vulkan-1\\.dll'}\\r?$`,'m'));
  assert.match(log,/^known_software=no\r?$/m);assert.match(log,/^fallback_reason=\r?$/m);
  return log.trim();
}
try {
  mkdirSync(source);
  const triangles=[[0,1,2],[0,2,3]];
  const instances=[model('posed',[[20,60],[100,60],[100,140],[20,140]],triangles,wire,true),
    model('filled',[[152,65],[216,65],[216,150],[152,150]],triangles,solid),
    model('cull',[[125,30],[153,30],[139,61],[169,30],[197,30],[183,61]],[[0,1,2],[3,5,4]],cull),
    model('near',[[45,85,1],[55,85,1],[55,95,1],[45,95,1]],triangles,solid),
    model('far',[[65,105,-1],[75,105,-1],[75,115,-1],[65,115,-1]],triangles,solid)];
  const scene={format:'domiro.scene/1',instances};
  put('fixture.scene.json',scene);
  put('fixture.rig.json',{format:'domiro.rig/1',id:'wire',joints:[{id:'root',parent:null}]});
  put('fixture.skin.json',{format:'domiro.skin/1',rig:'wire',mesh:'posed.mesh',modelFromRig:identity,inverseBind:{root:identity}});
  put('rise.clip.json',clip([0,0,0],move));
  put('moved.clip.json',clip(move,move));
  const marker=(moved:boolean)=>({...config,deformation:[{instance:'posed',rig:'fixture.rig.json',
    skins:[{mesh:'posed.mesh',skin:'fixture.skin.json'}],clips:{rise:'rise.clip.json',moved:'moved.clip.json'},
    ...(moved?{restClip:'moved'}:{})}]});
  put('domiro.project.json',marker(false));const rest=seal('rest');
  put('domiro.project.json',marker(true));const moved=seal('moved');
  put('fixture.scene.json',{...scene,instances:[{...instances[0],castShadow:true},...instances.slice(1)]});
  assert.throws(()=>compileScenePackage(source,options),/wireframe cannot cast triangle shadows/);
  put('fixture.scene.json',scene);
  put('posed.gdshader',wire.replace('ALBEDO=','ALPHA=0.6; ALBEDO='));
  assert.throws(()=>compileScenePackage(source,options),/wireframe requires opaque\/cutout triangle coverage/);
  put('posed.gdshader',wire.replace('VERTEX.z += 0.05','if (IN_SHADOW_PASS) VERTEX.z += 0.05'));
  assert.throws(()=>compileScenePackage(source,options),/wireframe.*IN_SHADOW_PASS/);
  put('posed.gdshader',wire);
  const mesh=decodeMesh(readFileSync(join(source,'posed.mesh')));
  put('posed.mesh',{...mesh,primitive:'points',material:'posed.material.json'});
  assert.throws(()=>compileScenePackage(source,options),/wireframe requires a triangle mesh, not points/);
  rmSync(source,{recursive:true});assert(!existsSync(source));
  for(const backend of ['vulkan','opengl']) {
    const out=join(temp,backend);mkdirSync(out);
    const log=run(backend,[resolve(probe),rest,backend,out]);
    for(const [name,manifest] of [['rest',rest],['moved',moved]] as const) {
      const frame=join(out,`${name}-stock.tga`);
      run(backend,[resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,
        '--output',frame]);
      const bytes=readFileSync(frame);
      assert(bytes.equals(readFileSync(join(out,`${name}-native.tga`))),`${backend}/${name}: stock image differs from probed image`);
      console.log(`${backend}/${name} stock-sha256=${sha(bytes)}`);
    }
    console.log(log);
  }
} finally {
if(process.env.DOMIRO_KEEP_WIREFRAME==='1') console.log(`Retained ${temp}`);
  else rmSync(temp,{recursive:true,force:true});
}
