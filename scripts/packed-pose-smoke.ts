// SPDX-License-Identifier: MIT
// bun scripts/packed-pose-smoke.ts DOMIRO_POSE DOMIRO_POSE_ASSETS_TESTS
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {mkdtempSync,rmSync,writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {packPose} from '../cli/packed-pose';

const [pose,parity] = process.argv.slice(2).map(path=>resolve(path));
assert(pose && parity && process.argv.length===4,'usage: packed-pose-smoke.ts DOMIRO_POSE DOMIRO_POSE_ASSETS_TESTS');
const root = mkdtempSync(join(tmpdir(),'domiro-packed-pose-'));
const file = (name:string, bytes:string|Buffer) => {
  const path=join(root,name);
  writeFileSync(path,bytes);
  return path;
};
function run(exe:string, args:string[], error?:RegExp){
  const r=Bun.spawnSync([exe,...args],{timeout:30000,windowsHide:true});
  if(error){assert.notEqual(r.exitCode,0);assert.match(r.stderr.toString(),error);}
  else assert.equal(r.exitCode,0,`${r.stdout}\n${r.stderr}`);
  return r.stdout.toString();
}

const identity = [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
const n=2400; // Cross the writer's binary block boundary and the one-byte dictionary range.
const rootJoint='\u{10001}', other='\uE000'; // UTF-8 order differs from UTF-16.
const mesh = {path:'strip.mesh.json', vertices:Array.from({length:n},(_,i)=>({
  sourceVertexId:`v${i === 3 ? 0 : i}`, position:[i===3?0:i*0.12345678901234567,i%3,0],
  normal:i===3?[0,1,0]:[0,0,1], uv:[i/7,i/9],
  ...(i%11 ? {weights:{[rootJoint]:0.33333333333333337,[other]:0.6666666666666666}} : {weights:{[other]:1}}),
  ...(i%19===0 || i===3 ? {morphs:{edge:[.22345678901234567,0,.193], [other]: [0,0,0], [rootJoint]:[.282,0,0]},
    morphNormals:{edge:[.5,-.25,0], [other]:[0,1,-1]}} : i%5===0 ? {morphs:{[`shift${i}`]:[0,0,0]}} : {}),
})),triangles:[{indices:[0,1,2]},{indices:[3,2,1]}]};
const pose2={format:'domiro.pose/2',mesh,
  rig:{format:'domiro.rig/1',id:'strip',joints:[{id:rootJoint,parent:null},{id:other,parent:rootJoint}]},
  skin:{format:'domiro.skin/1',mesh:mesh.path,rig:'strip',modelFromRig:identity,inverseBind:{[rootJoint]:identity,[other]:identity}},
  clips:{rest:{format:'domiro.clip/1',rig:'strip',duration:0,tracks:[],morphWeights:{edge:[{time:0,value:.25}]}},
    move:{format:'domiro.clip/1',rig:'strip',duration:1,tracks:[{joint:other,
      rotation:[{time:0,value:[0,0,0,1]},{time:1,value:[0,0,.7071067811865476,.7071067811865476]}],
      translation:[{time:0,value:[0,0,0]},{time:1,value:[.645324156789,.5,0]}]}],
    morphWeights:{edge:[{time:0,value:.2},{time:1,value:1.25}],[other]:[{time:0,value:.5}]}}},restClip:'rest'};
// Geometry made independently of the pose encoder; all position, normal and UV fields use binary64.
const prefix=Buffer.from('DOMIRO_TRIANGLES 2\n');
const geom=Buffer.alloc(prefix.length+8+16+n*64+12+104);
prefix.copy(geom);
let offset=prefix.length;
const u32=(v:number)=>{geom.writeUInt32LE(v,offset);offset+=4;};
const f64=(v:number)=>{geom.writeDoubleLE(v,offset);offset+=8;};
u32(1);u32(1);u32(n);u32(2);u32(59);u32(0);
for(const v of mesh.vertices)for(const value of [...v.position,...v.normal,...v.uv])f64(value);
for(const tri of mesh.triangles)for(const idx of tri.indices){geom.writeUInt16LE(idx,offset);offset+=2;}
u32(0);u32(1);
for(const value of identity.slice(0,12))f64(value);
assert.equal(offset,geom.length);
const digest=createHash('sha256').update(geom).digest('hex');
function stripMorphNormals(vertex: {morphNormals?: Record<string, number[]>}) {
  delete vertex.morphNormals;
}
try{
  const geometry=file('scene.tri',geom);
  const sizes=[];
  for(const version of [1,2]) {
    const doc = structuredClone(pose2);
    doc.format=`domiro.pose/${version}`;
    if(version===1)for(const v of doc.mesh.vertices) if('morphNormals' in v) stripMorphNormals(v);
    const legacy=JSON.stringify(doc);
    const packed=packPose(legacy,digest,0);
    const old=file(`legacy${version}.json`,legacy), shared=file(`packed${version}.json`,packed);
    const decoded=JSON.parse(packed);
    assert.equal(decoded.format,'domiro.pose/3');
    assert.deepEqual(Object.keys(decoded.mesh).sort(),['geometrySha256','meshIndex','morphIds','path','sourceVertexIds','vertexData'].sort());
    assert.deepEqual(decoded.clips,doc.clips);
    assert(Buffer.byteLength(packed)<Buffer.byteLength(legacy)*.5);
    run(parity,[old,shared,geometry]);
    run(pose,['--asset',shared],/requires explicit shared geometry/);
    for(const time of ['0','.4','1'])assert.equal(
      run(pose,['--asset',old,'--clip','move','--time',time]),
      run(pose,['--asset',shared,'--geometry',geometry,'--clip','move','--time',time]));
    sizes.push([version,Buffer.byteLength(legacy),Buffer.byteLength(packed)]);
  }
  const pose3=JSON.parse(packPose(JSON.stringify(pose2),digest,0));
  const reject=(mutate:(doc:typeof pose3)=>void, error:RegExp)=>{
    const doc=structuredClone(pose3);mutate(doc);
    run(pose,['--asset',file('bad.json',JSON.stringify(doc)),'--geometry',geometry],error);
  };
  reject(doc=>doc.mesh.geometrySha256='a'.repeat(64),/digest mismatch/);
  reject(doc=>doc.mesh.meshIndex=1,/outside shared geometry mesh array/);
  reject(doc=>doc.mesh.meshIndex=-1,/expected uint32/);
  reject(doc=>doc.mesh.vertexData='*'+doc.mesh.vertexData.slice(1),/base64 character/);
  reject(doc=>doc.mesh.vertexData=doc.mesh.vertexData.slice(0,7),/base64 size/);
  reject(doc=>doc.mesh.sourceVertexIds.push(doc.mesh.sourceVertexIds[0]),/duplicate ID/);
  reject(doc=>{
    const bytes=Buffer.from(doc.mesh.vertexData,'base64');bytes[0]=1;doc.mesh.vertexData=bytes.toString('base64');
  },/invalid source ID index/);
  reject(doc=>{
    const bytes=Buffer.from(doc.mesh.vertexData,'base64');bytes.writeDoubleLE(NaN,30);doc.mesh.vertexData=bytes.toString('base64');
  },/nonfinite binary64/);
  console.log(JSON.stringify({vertices:n,sizes,exactNativePositionNormalUvAndMorphParity:true,badBindingsRejected:true}));
}finally{
  rmSync(root,{recursive:true,force:true});
}
