// SPDX-License-Identifier: MIT
// bun scripts/morph-normal-smoke.ts PLAYER POSE [OLD_PLAYER]
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {compileScenePackage,validatePlayerCapabilities} from '../cli/app-pack';
import {applyMeshOp} from '../cli/mesh-authoring';
import type {Mesh,Vec3} from '../cli/mesh-edit';

const [player,pose,older] = process.argv.slice(2).map(p => resolve(p));
assert(player && pose && process.argv.length <= 5,'usage: bun scripts/morph-normal-smoke.ts PLAYER POSE [OLD_PLAYER]');
const root = mkdtempSync(join(tmpdir(),'domiro-morph-normal-'));
const source = join(root,'author');
const width=192, height=128;
const put=(file:string,data:unknown)=>writeFileSync(join(source,file),fixtureBytes(data));
const positions:Vec3[]=[[-1,-1,0],[1,-1,0],[1,1,0],[-1,1,0]];
const vertices:Mesh['vertices']=positions.map((position,i)=>({id:`v${i}`,position,weights:{root:1},
  morphs:{tilt:[0,0,0]},morphNormals:{tilt:[1,0,-1.25]}}));
const uv: [number,number][] = [[0,0],[1,0],[1,1]];
const corners=(ids:number[],normal:Vec3)=>ids.map((i,j)=>({vertex:`v${i}`,normal,uv:uv[j]}));
// Same plane and source vertex IDs; lower/right and upper/left deliberately disagree on crease normals.
const mesh:Mesh={format:'domiro.mesh/1',vertices,faces:[
  {id:'front',corners:corners([0,1,2],[0,0,1])},
  {id:'seam',corners:corners([0,2,3],[.8,0,.6])},
]};
const identity=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
const project={format:'domiro.project/1',application:{id:'domiro.conformance.morph-normal',entryScene:'scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
  cameras:[{id:'stage',projection:'orthographic',eye:[0,0,5],target:[0,0,0],up:[0,1,0],orthoHeight:3}],
  viewports:[{id:'view',camera:'stage'}],deformation:[{instance:'patch',rig:'rig.json',skins:[{mesh:'patch.mesh',skin:'skin.json'}],
    clips:{rest:'rest.json'},restClip:'rest'}]};
function run(exe:string,args:string[],error?:RegExp){
  const result=Bun.spawnSync([exe,...args],{timeout:30000,windowsHide:true});
  const message=`${result.stdout}\n${result.stderr}`;
  if(error){assert.notEqual(result.exitCode,0,message);assert.match(message,error);}
  else assert.equal(result.exitCode,0,message);
  return {output:result.stdout.toString(),message};
}
function pixel(bytes:Buffer,x:number,y:number){
  assert.equal(bytes.readUInt16LE(12),width);assert.equal(bytes.readUInt16LE(14),height);assert.equal(bytes[16],32);
  const row=bytes[17]!&32?y:height-1-y;
  const at=18+bytes[0]!+4*(row*width+x);
  return [bytes[at+2],bytes[at+1],bytes[at],bytes[at+3]] as [number,number,number,number];
}
try {
  mkdirSync(source);
  put('domiro.project.json',project);
  put('scene.json',{format:'domiro.scene/1',instances:[{id:'patch',model:'patch.model.json'}],
    lights:[{id:'front',type:'directional',direction:[0,0,1],intensity:1,color:[1,1,1]}]});
  put('patch.model.json',{format:'domiro.model/1',meshes:['patch.mesh']});
  put('rig.json',{format:'domiro.rig/1',id:'patch',joints:[{id:'root',parent:null}]});
  put('skin.json',{format:'domiro.skin/1',mesh:'patch.mesh',rig:'patch',modelFromRig:identity,inverseBind:{root:identity}});
  for(const [mutate,diagnostic] of [
    [(j:Mesh)=>{j.vertices[0].morphNormals={ghost:[0,0,1]};},/matching target/],
    [(j:Mesh)=>{j.vertices[0].morphNormals={tilt:[0,1e30,0]};},/safe numeric range/],
    [(j:Mesh)=>{delete j.faces[0].corners[0].normal;},/authored base normal/],
    [(j:Mesh)=>{j.primitive='points';},/require triangle mesh corner normals/],
  ] as const){const j=structuredClone(mesh);mutate(j);put('patch.mesh',j);assert.throws(()=>compileScenePackage(source),diagnostic);}
  const edit=(rows:unknown[])=>applyMeshOp(mesh,{op:'mesh.set_morphs',rows});
  const edited=edit([{vertex:'v0',morphs:{another:[0,0,0]},morphNormals:{another:[0,1,0]}},
    {vertex:'v2',morphNormals:{tilt:[0,0,2]}}]);
  const split=applyMeshOp(edited,{op:'mesh.split_edge',edge:['v0','v2'],at:.5,newVertex:'seam-mid'});
  assert.deepEqual(split.vertices.at(-1)?.morphNormals,{tilt:[.5,0,.375],another:[0,.5,0]});
  const mirrored=applyMeshOp(mesh,{op:'mesh.mirror',faces:['front','seam'],axis:'x',at:-2,prefix:'mirror'});
  assert.deepEqual(mirrored.vertices.find(v=>v.id==='mirror:v0')?.morphNormals,{tilt:[-1,0,-1.25]});
  assert.equal(edit([{vertex:'v0',morphs:{tilt:null}}]).vertices[0].morphNormals,undefined);
  assert.throws(()=>edit([{vertex:'v0',morphNormals:{ghost:[0,0,1]}}]),/matching target/);
  const legacy=structuredClone(mesh);
  for(const v of legacy.vertices)delete v.morphNormals;
  const packs = (['base','half','tilted','legacy'] as const).map((label,i)=>{
    put('patch.mesh',label==='legacy'?legacy:mesh);
    put('rest.json',{format:'domiro.clip/1',rig:'patch',duration:0,tracks:[],morphWeights:{tilt:[{time:0,value:Math.min(i,2)/2}]}});
    const {manifest,files}=compileScenePackage(source);
    assert.equal(manifest.deformation?.[0]?.morphNormals,label==='legacy'?undefined:true);
    const resource=manifest.deformation![0].resource;
    assert.equal(JSON.parse(String(files.get(resource))).format,label==='legacy'?'domiro.pose/1':'domiro.pose/2');
    const destination=join(root,label);
    mkdirSync(destination);
    for(const [path,content] of files)writeFileSync(join(destination,path),content);
    return {manifest,path:join(destination,'app.manifest.json'),asset:join(destination,resource),label};
  });
  rmSync(source,{recursive:true});
  const evidence=packs.map(({manifest,path,asset,label})=>{
    const caps=run(player,['--check-manifest',path]).output;
    validatePlayerCapabilities(caps,manifest,player);
    if(label==='tilted'){
      assert.throws(()=>validatePlayerCapabilities(JSON.stringify({...JSON.parse(caps),morphNormals:undefined}),manifest,'old capability'),/packaged morph normals/);
      if(older)run(older,['--check-manifest',path],/domiro.pose\/1/);
    }
    const sampled=JSON.parse(run(pose,['--asset',asset]).output);
    const output=join(root,`${label}.tga`);
    const device=run(player,['--render-manifest',path,'--backend','gpu','--gpu-backend','vulkan','--output',output]).message;
    assert.match(device,/^backend=vulkan\r?$/m);
    assert.match(device,/^known_software=no\r?$/m);
    const bytes=readFileSync(output);
    const front=pixel(bytes,120,89), seam=pixel(bytes,70,37);
    assert.equal(front[3],255);assert.equal(seam[3],255);
    return {label,sampled,front,seam,device:device.trim(),bytes};
  });
  const [a,b,c,d]=evidence;
  for(const row of evidence.slice(1))assert.deepEqual(row.sampled.positions,a.sampled.positions);
  assert(a.front[0] > b.front[0]+3 && b.front[0] > c.front[0]+3, JSON.stringify(evidence.map(({front,seam})=>({front,seam}))));
  assert(a.front[0] > a.seam[0]+3, 'base normals lost the seam');
  assert(b.front[0] > b.seam[0]+3, 'morph normals lost the seam');
  assert.deepEqual(a.bytes,d.bytes,'legacy omission changed the zero-weight frame');
  console.log(JSON.stringify({device:a.device,frames:evidence.map(({label,front,seam})=>({label,front,seam})),legacyByteIdentical:true}));
} finally {rmSync(root,{recursive:true,force:true});}
