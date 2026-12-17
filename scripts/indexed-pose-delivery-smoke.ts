// SPDX-License-Identifier: MIT
// Public build, legacy preview and release on the same mesh. No project code or grants.
import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, readFileSync, writeFileSync, rmSync } from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import { tmpdir } from 'node:os';
import { join, resolve, dirname } from 'node:path';

const cli=resolve(process.argv[2]!);
const exe=process.platform==='win32'?'.exe':'';
const root=mkdtempSync(join(tmpdir(),'domiro-indexed-pose-'));
const source=join(root,'source');
function run(args:string[], deny?:RegExp) {
  const r=Bun.spawnSync(args,{cwd:root,windowsHide:true,timeout:30000});
  if (deny) {assert.notEqual(r.exitCode,0);assert.match(r.stderr.toString(),deny);return;}
  assert.equal(r.exitCode,0,r.stderr.toString());
  return r.stdout.toString();
}
function put(name:string,value:unknown) {writeFileSync(join(source,name),fixtureBytes(value));}
const identity=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
try {
  mkdirSync(source);
  const instance={id:'patch',model:'patch.model.json'};
  const skin={instance:'patch',rig:'rig.json',skins:[{mesh:'patch.mesh',skin:'skin.json'}],clips:{rest:'rest.json'},restClip:'rest'};
  const instances=Array.from({length:32},(_,i)=>i?{...instance,id:`other-${i}`,transform:{translation:[10+i,0,0]}}:instance);
  put('domiro.project.json',{format:'domiro.project/1',application:{id:'domiro.indexed.pose',entryScene:'scene.json'},
    display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:192,height:128}}]},
    cameras:[{id:'stage',projection:'orthographic',eye:[0,0,5],target:[0,0,0],up:[0,1,0],orthoHeight:3}],
    viewports:[{id:'view',camera:'stage'}],deformation:[skin,{...skin,instance:'other-1'}]});
  put('scene.json',{format:'domiro.scene/1',instances,lights:[{id:'front',type:'directional',direction:[0,0,1],intensity:1,color:[1,1,1]}]});
  put('patch.model.json',{format:'domiro.model/1',meshes:['patch.mesh']});
  put('rig.json',{format:'domiro.rig/1',id:'patch',joints:[{id:'root',parent:null}]});
  put('skin.json',{format:'domiro.skin/1',mesh:'patch.mesh',rig:'patch',modelFromRig:identity,inverseBind:{root:identity}});
  const corners=(ids:number[],normal:number[])=>ids.map((i,j)=>({vertex:`v${i}`,normal,uv:[[0,0],[1,0],[1,1]][j]}));
  put('patch.mesh',{format:'domiro.mesh/1',vertices:[[-1,-1,0],[1,-1,0],[1,1,0],[-1,1,0]].map((position,i)=>({id:`v${i}`,position,
    weights:{root:1},morphs:{tilt:[0,0,0]},morphNormals:{tilt:[1,0,-1.25]}})),faces:[
    {id:'front',corners:corners([0,1,2],[0,0,1])},{id:'seam',corners:corners([0,2,3],[.8,0,.6])}]});
  const weightFrames=[];
  for(const value of [0,.5,1]) {
    const dir=join(root,`release-${value}`);
    put('rest.json',{format:'domiro.clip/1',rig:'patch',duration:0,tracks:[],morphWeights:{tilt:[{time:0,value}]}});
    run([cli,'build','--project',source,'--output',dir]);
    const player=join(dir,`domiro-player${exe}`),manifest=join(dir,'app.manifest.json');
    const geometry=join(dir,'scene.tri'), data=readFileSync(geometry);
    const bindings=JSON.parse(readFileSync(manifest,'utf8')).deformation;
    assert.equal(bindings[0].resource,bindings[1].resource);
    assert.equal(bindings[1].triangleOffset,2);
    const pose=join(dir,bindings[0].resource);
    const sampled=JSON.parse(run([join(dirname(cli),`domiro-pose${exe}`),'--asset',pose,'--geometry',geometry])!);
    assert.equal(sampled.positions.length,6,'seam must retain distinct vertex data');
    for(const backend of ['vulkan','opengl']) {
      const before=join(root,`${value}-${backend}.tga`),after=before+'.tga';
      run([cli,'scene','render','--project',source,'--gpu-backend',backend,'--output',before]);
      run([player,'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',after]);
      const bytes=readFileSync(after);
      assert(bytes.equals(readFileSync(before)),'indexed pose changed appearance');
      if(backend==='vulkan') weightFrames.push(bytes[18+(89*192+120)*4+2]!);
    }
    const check=[player,'--check-manifest',manifest];
    for(const bad of [data.subarray(0,19),data.subarray(0,-1),Buffer.concat([data,Buffer.from([1])])]) {
      writeFileSync(geometry,bad);run(check,/indexed/);
    }
    const changed=Buffer.from(data);changed[44]^=1;
    writeFileSync(geometry,changed);run(check,/digest mismatch|SHA-256 mismatch/);
    writeFileSync(geometry,data);writeFileSync(pose,Buffer.concat([readFileSync(pose),Buffer.from(' ')]));
    run(check,/pose SHA-256 mismatch/);
  }
  assert(weightFrames[0]!>weightFrames[1]! && weightFrames[1]!>weightFrames[2]!,JSON.stringify(weightFrames));
  console.log(JSON.stringify({weightFrames,matched:['vulkan','opengl'],corruptRejected:true}));
} finally { rmSync(root,{recursive:true,force:true}); }
