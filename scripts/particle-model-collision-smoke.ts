// SPDX-License-Identifier: MIT
// Packs from a temporary author project; the native probe receives only the sealed package.
import assert from 'node:assert/strict';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [probe, godot, glslang, output, mode] = process.argv.slice(2);
assert(probe && godot && glslang && output,
  'usage: bun scripts/particle-model-collision-smoke.ts PROBE GODOT_DIR GLSLANG_DIR EVIDENCE [--pack-only|--render-only]');
const evidence=resolve(output);
let source='';
const written=new Set<string>();
const put=(name:string,value:string|object)=>{
  const path=join(source,name);
  writeFileSync(path,typeof value==='string'?value:fixtureBytes(value),{flag:written.has(path)?'w':'wx'});
  written.add(path);
};
const mesh='pc-witness.mesh', model='pc-witness.model.json', rig='pc-witness.rig.json', skin='pc-witness.skin.json';
const material='pc-witness.material.json', sceneFile='pc-witness.scene.json', fold='pc-witness.clip.json';
const proofWidth=320,proofHeight=160;
const yRotation=[0,Math.SQRT1_2,0,Math.SQRT1_2];
const lanes=[[-2.25,'rigid'],[-1.15,'rigid'],[-.67,'rigid'],[0,'none'],[.83,'folded'],[2.42,'bind'],[-2.84,'sphere'],[2.84,'box']] as const;
const packFixture=()=>{
  mkdirSync(evidence);
  source=mkdtempSync(join(os.tmpdir(),'domiro-particle-collision-author-'));
  try {
  put('domiro.project.json',{format:'domiro.project/1',application:{id:'proof.particle.mesh-contact',entryScene:sceneFile},
    display:{surfaces:[{id:'main',viewport:'witness',layer:'regular',extent:{mode:'fixed',width:proofWidth,height:proofHeight,unit:'dip'}}]},
    cameras:[{id:'front',projection:'orthographic',eye:[0,0,5],target:[0,0,0],up:[0,1,0],orthoHeight:3}],
    viewports:[{id:'witness',camera:'front'}], rendering:{msaa:1},
    deformation:['folded','bind'].map(instance=>({instance,rig,skins:[{mesh,skin}],clips:{fold}})),
    actions:{sources:['pc-witness.action.json']},
    presentation:{bindings:[{action:'change',marker:'go',op:'property.play',clip:'relocate'}]},
    mcp:{tools:[{name:'change',action:'particle.change',description:'Move the selected roof.',inputSchema:{type:'object',properties:{},additionalProperties:false}}]},
    propertyClips:[{id:'relocate',duration:.25,tracks:[{target:{model:'rigid',property:'transform.position'},keys:[{time:0,value:[0,0,0]},{time:.25,value:[1.10,0,0]}]},
      {target:{model:'rigid',property:'transform.rotation'},keys:[{time:0,value:[0,0,0,1]},{time:.25,value:yRotation}]}]}]});
  put('pc-witness.action.json',{format:'domiro.action/1',id:'particle.change',plan:{lane:'foreground',channels:[],root:{op:'emit',marker:'go'}}});
  const instances=[['rigid',-2.25],['unselected',0],['folded',1.16],['bind',2.09]].map(([id,x])=>({id,model,transform:{translation:[x,0,0]}}));
  const particles=lanes.map(([x,collider],i)=>({id:`rain${i}`,shader:'pc-witness.gdshader',amount:1,lifetime:.5,
    position:[x,.64,0],size:.085,collisionRadius:.13,
    ...(collider==='none'?{}:{colliders:[
      collider==='sphere'?{shape:'sphere',position:[x,-.18,0],radius:.18}:
      collider==='box'?{shape:'box',position:[x,-.15,0],halfExtents:[.15,.15,.15]}:
      {shape:'model',instance:collider,...(collider==='folded'?{deformed:true}:{})}]})}));
  put(sceneFile,{format:'domiro.scene/1',instances,particles});
  put(model,{format:'domiro.model/1',meshes:[mesh]});
  const vertices=[[-.60,0,-.18],[.60,0,-.18],[.60,0,.18],[-.60,0,.18]].map((position,i)=>({id:`v${i}`,position,weights:{root:1}}));
  put(mesh,{format:'domiro.mesh/1',vertices,faces:[{id:'roof',material,corners:vertices.map(({id})=>({vertex:id,uv:[0,0],normal:[0,1,0]}))}]});
  put(material,{format:'domiro.material/1',baseColorFactor:[.07,.08,.16,1]});
  put(rig,{format:'domiro.rig/1',id:'pc',joints:[{id:'root',parent:null}]});
  const identity=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
  put(skin,{format:'domiro.skin/1',rig:'pc',mesh,modelFromRig:identity,inverseBind:{root:identity}});
  put(fold,{format:'domiro.clip/1',rig:'pc',duration:.25,tracks:[{joint:'root',rotation:[
    {time:0,value:[0,0,0,1]},{time:.25,value:[0,0,Math.SQRT1_2,Math.SQRT1_2]}]}]});
  put('pc-witness.gdshader',`shader_type particles;
void start() {
    TRANSFORM=EMISSION_TRANSFORM;
    COLOR=vec4(1.0,0.0,0.0,1.0);
    VELOCITY=vec3(0.0,-3.0,0.0);
}
void process() {
    if (COLLIDED && COLOR.r>0.8) {
        COLOR=COLLISION_NORMAL.y>0.95 && COLLISION_DEPTH>0.01 && COLLISION_DEPTH<0.13
            ? vec4(0.0,1.0,0.0,1.0) : vec4(1.0,1.0,0.0,1.0);
        VELOCITY=vec3(0.0);
    }
}
`);
  const options={shaderTools:{godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)}};
  const {files}=compileScenePackage(source,options);
  for(const [name,bytes] of files) {
    assert(!/\.(?:gdshader|shader)$/i.test(name),name);
    const path=join(evidence,name);mkdirSync(dirname(path),{recursive:true});writeFileSync(path,bytes);
  }
  put(sceneFile,{format:'domiro.scene/1',instances,particles:[{...particles[0],colliders:[{shape:'model',instance:'missing'}]}]});
  assert.throws(()=>compileScenePackage(source,options),/unknown scene instance missing/);
  put(sceneFile,{format:'domiro.scene/1',instances,particles});
  put('pc-witness-deformed.gdshader','shader_type spatial; void vertex(){VERTEX.x += 0.3;} void fragment(){ALBEDO=vec3(1.0); }');
  put(material,{format:'domiro.material/1',shader:'pc-witness-deformed.gdshader'});
  assert.throws(()=>compileScenePackage(source,options),/GPU vertex deformation is not supported/);
} finally {
  rmSync(source,{recursive:true,force:true});
}
}
assert(mode===undefined || mode==='--pack-only' || mode==='--render-only');
if(mode!=='--render-only') packFixture();
if(mode==='--pack-only') process.exit(0);
const app=join(evidence,'app.manifest.json');
const r=Bun.spawnSync([resolve(probe),app,evidence,'model-collision'],{timeout:120_000});
assert.equal(r.exitCode,0,r.stderr.toString()+r.stdout.toString());
const device=r.stdout.toString();
assert.match(device,/^backend=vulkan\s*$/m);assert.match(device,/^known_software=no\s*$/m);assert.match(device,/^fallback_reason=\s*$/m);
const passed=(name:string,x:number,hit:boolean)=>{
  const tga=readFileSync(join(evidence,`model-${name}.tga`));
  assert.deepEqual([tga[2],tga.readUInt16LE(12),tga.readUInt16LE(14),tga[16],tga[17]],[2,proofWidth,proofHeight,32,0x28]);
  const cx=Math.floor(proofWidth/2+x*proofHeight/3);
  const green=[],red=[];
  for(let y=60;y<112;++y) for(let px=cx-2;px<=cx+2;++px){
    const i=18+4*(y*proofWidth+px);
    if(tga[i+1]!>220 && tga[i+2]!<10 && tga[i+3]===255)green.push(y);
    if(tga[i+2]!>220 && tga[i+1]!<10 && tga[i+3]===255)red.push(y);
  }
  assert(hit?green.length>=4 && red.length===0:red.length>=4 && green.length===0,
    `${name} lane ${x}: expected ${hit?'correct upward contact and positive penetration':'fall-through'}, green=${green.length}, red=${red.length}`);
  return {x,hit,y:[...(hit?green:red)].sort((a,b)=>a-b)[0]};
};
const rest=lanes.map(([x],i)=>passed('rest',x,[0,4,5,6,7].includes(i)));
const posed=lanes.map(([x],i)=>passed('posed',x,[1,5,6,7].includes(i)));
assert(readFileSync(join(evidence,'model-posed.tga')).equals(readFileSync(join(evidence,'model-same-tick.tga'))));
console.log(device.trim(),JSON.stringify({rest,posed}));
