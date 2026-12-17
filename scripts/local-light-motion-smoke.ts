// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player,probe] = process.argv.slice(2).map(path=>resolve(path));
assert(player&&probe,'usage: bun scripts/local-light-motion-smoke.ts PLAYER PROBE');
const root=mkdtempSync(join(tmpdir(),'domiro-light-motion-'));
const source=join(root,'author'), pack=join(root,'packed');
const width=192,height=96;
const points=[[32,24],[96,24],[160,24],[32,69],[96,69],[160,69],[160,48]] as const;
const put=(name:string,data:unknown)=>writeFileSync(join(source,name),fixtureBytes(data));
const start=[-2,.75,.55], end=[2,.75,.55];
const from=[-2,0,-1.2], to=[2,0,-1.2];
const props={id:'sweep',duration:2,tracks:[
  {target:{light:'red-lantern',property:'position'},keys:[{time:0,value:start},{time:2,value:end}]},
  {target:{light:'green-beam',property:'direction'},keys:[{time:0,value:from},{time:2,value:to}]},
]};
const project={format:'domiro.project/1',application:{id:'domiro.conformance.light-motion',entryScene:'view.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
  cameras:[{id:'camera',projection:'orthographic',eye:[0,0,5],target:[0,0,0],up:[0,1,0],orthoHeight:3}],
  viewports:[{id:'view',camera:'camera'}], actions:{sources:['change.action.json']},
  mcp:{tools:[{name:'change',action:'change',description:'Sweep two named lights.',inputSchema:{type:'object',properties:{},additionalProperties:false}}]},
  presentation:{bindings:[{action:'change',marker:'play',op:'property.play',clip:'sweep'}]},propertyClips:[props]};
const lights=[
  {id:'red-lantern',type:'omni',position:start,range:.90,decay:0,color:[1,0,0],intensity:.8},
  {id:'blue-control',type:'omni',position:[2,0,.40],range:.65,decay:0,color:[0,0,1],intensity:.8},
  {id:'green-beam',type:'spot',position:[0,-.65,1.2],direction:from,range:4,decay:0,spotAngleDegrees:14,
    spotAttenuation:1,color:[0,1,0],intensity:.8},
  {id:'sun',type:'directional',direction:[0,0,1],intensity:0},
];
function run(args:string[],diagnostic?:RegExp){
  const result=Bun.spawnSync(args,{timeout:30000});
  const message=`${result.stdout.toString()}\n${result.stderr.toString()}`;
  if(diagnostic){assert.notEqual(result.exitCode,0,message);assert.match(message,diagnostic);}
  else assert.equal(result.exitCode,0,message);
  return message;
}
function pixels(bytes:Buffer){
  assert.equal(bytes.readUInt16LE(12),width);assert.equal(bytes.readUInt16LE(14),height);assert.equal(bytes[16],32);
  return points.map(([x,y])=>{
    const row=bytes[17]!&32?y:height-1-y;
    const i=18+bytes[0]!+4*(row*width+x);
    assert.equal(bytes[i+3],255,`missing receiver at ${x},${y}`);
    return [bytes[i+2]!,bytes[i+1]!,bytes[i]!];
  });
}
try{
  mkdirSync(source);
  put('view.scene.json',{format:'domiro.scene/1',instances:[{id:'receiver',model:'receiver.model.json'}],lights});
  put('receiver.model.json',{format:'domiro.model/1',meshes:['receiver.mesh']});
  const vertices=[[-2.9,-1.4,0],[-2.9,1.4,0],[2.9,1.4,0],[2.9,-1.4,0]].map((position,i)=>({id:`v${i}`,position}));
  put('receiver.mesh',{format:'domiro.mesh/1',vertices,faces:[{id:'board',material:'receiver.material.json',
    corners:vertices.map(({id},i)=>({vertex:id,normal:[0,0,1],uv:[[0,1],[0,0],[1,0],[1,1]][i]}))}]});
  put('receiver.material.json',{format:'domiro.material/1',baseColorFactor:[.5,.5,.5,1]});
  put('change.action.json',{format:'domiro.action/1',id:'change',plan:{lane:'foreground',channels:[],root:{op:'emit',marker:'play'}}});
  for(const [edit,rejection] of [
    [(j:typeof project)=>{j.propertyClips[0]!.tracks[0]!.target.light='absent';},/unknown named 3D light/],
    [(j:typeof project)=>{j.propertyClips[0]!.tracks[0]!.target.light='sun';},/directional 3D light has no position/],
    [(j:typeof project)=>{j.propertyClips[0]!.tracks[1]!.target.light='red-lantern';},/omni 3D light has no direction/],
    [(j:typeof project)=>{j.propertyClips[0]!.tracks[1]!.keys[1]!.value=[0,0,0];},/nonzero finite direction/],
    [(j:typeof project)=>{j.propertyClips[0]!.tracks[1]!.keys[1]!.value=from.map(n=>-n);},/opposed light directions/],
  ] as const){const j=structuredClone(project);edit(j);put('domiro.project.json',j);assert.throws(()=>compileScenePackage(source),rejection);}
  put('domiro.project.json',project);
  const {files}=compileScenePackage(source);
  for(const [name,bytes] of files){
    const file=join(pack,name);mkdirSync(dirname(file),{recursive:true});writeFileSync(file,bytes);
  }
  rmSync(source,{recursive:true});
  const manifest=join(pack,'app.manifest.json');
  const raw=readFileSync(manifest);
  run([player,'--check-manifest',manifest]);
  const badManifest=JSON.parse(raw.toString('utf8'));
  badManifest.propertyClips[0].tracks[1].target.id='red-lantern';
  const invalid=join(pack,'invalid.manifest.json');writeFileSync(invalid,JSON.stringify(badManifest));
  run([player,'--check-manifest',invalid],/omni 3D light has no direction/);
  const both=[];
  for(const backend of ['vulkan','opengl']){
    const out=join(pack,backend);mkdirSync(out);
    const output=join(out,'stock.tga');
    const device=run([player,'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',output]);
    const playback=run([probe,manifest,backend,out,'--sample-light-motion']);
    for(const text of [device,playback]){
      assert.match(text,new RegExp(`^backend=${backend}\\r?$`,'m'));
      assert.match(text,/^known_software=no\r?$/m);assert.match(text,/^fallback_reason=\r?$/m);
    }
    const get=(name:string)=>readFileSync(join(out,`${name}.tga`));
    assert.deepEqual(get('stock'),get('rest'),'stock Player and snapshot playback disagree before the action');
    for(const name of ['first','replay','independent'])assert.deepEqual(get(name),get('rest'),`${name} differs from rest`);
    assert.deepEqual(get('held'),get('end'),'endpoints must hold');
    assert.deepEqual(get('queued'),get('half'),'an immutable queued frame consulted newer live values');
    const samples=['rest','half','end'].map(name=>pixels(get(name)));
    // RGB channel isolation checks position and direction independently.
    const control=samples[0]![6]![2]!;
    assert(control>64,'stationary sibling did not contribute');
    for(const [phase,sample] of samples.entries()){
      assert.deepEqual(sample[6],[0,0,control],'unrelated stationary sibling changed');
      for(let i=0;i<3;++i){
        assert(i===phase?sample[i]![0]!>65:sample[i]![0]===0,`red translation: ${phase} ${JSON.stringify(sample)}`);
        assert(i===phase?sample[i+3]![1]!>50:sample[i+3]![1]===0,`green beam direction: ${phase} ${JSON.stringify(sample)}`);
      }
    }
    both.push(samples);
    console.log(JSON.stringify({backend,device:playback.trim(),rest:samples[0],half:samples[1],end:samples[2]}));
  }
  for(const [phase,frame] of both[0]!.entries())for(const [i,pixel] of frame.entries())for(const [c,value] of pixel.entries())
    assert(Math.abs(value-both[1]![phase]![i]![c]!)<=3,`backend mismatch at ${phase}, ${i}, ${c}`);
}finally{rmSync(root,{recursive:true,force:true});}
