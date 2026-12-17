// SPDX-License-Identifier: MIT
// Pack and discard authorship before sampling actual stock GPU output.
import assert from 'node:assert/strict';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player,godot,glslang]=process.argv.slice(2);
assert(player&&godot&&glslang,'usage: bun scripts/local-light-surface-smoke.ts PLAYER GODOT_TOOL_DIR GLSLANG_DIR');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const root=mkdtempSync(join(os.tmpdir(),'domiro-light-surface-'));
const source=join(root,'source');
const put=(name:string,data:unknown)=>writeFileSync(join(source,name),typeof data==='string'?data:fixtureBytes(data));
const width=288,height=96;
const zero=[0,0,0,255];
function board(id:string, x:number,y:number,z:number,material:string){
  const vertices=[[-.38,-.38],[-.38,.38],[.38,.38],[.38,-.38]].map(([u,v],i)=>({id:`p${i}`,position:[x+u!,y+v!,z]}));
  const model=`${id}.model.json`;
  put(model,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
  put(`${id}.mesh`,{format:'domiro.mesh/1',vertices,faces:[{id:'quad',material,
    corners:vertices.map((v,i)=>({vertex:v.id,normal:[0,0,1],uv:[[0,1],[0,0],[1,0],[1,1]][i]}))}]});
  return {id,model};
}
const direction=(z:number)=>({id:'sun',type:'directional',direction:[0,0,z]});
const data={id:'source',color:[1,1,1],intensity:.55,range:3,decay:1.5};
const omni=(z:number)=>({...data,type:'omni',position:[0,.5,z]});
const spot=(z:number)=>({...data,type:'spot',position:[0,.5,1.25],direction:[0,0,z],spotAngleDegrees:40,spotAttenuation:1.7});
const localBack={...data,position:[-1,-.5,-1.25],shadows:true};
const frames={back:[direction(-1)], front:[direction(1)], none:[], omni:[omni(1.25)], moved:[omni(5)],
  spot:[spot(-1)], reversed:[spot(1)], omniBack:[{...localBack,type:'omni'}],
  spotBack:[{...localBack,type:'spot',direction:[0,0,1],spotAngleDegrees:40,spotAttenuation:1.7}]};
type Frame=keyof typeof frames;
const srgb=(rgb:number)=>Math.round(255*(rgb<.0031308?12.92*rgb:1.055*rgb**(1/2.4)-.055));
function sample(bytes:Buffer,x:number,y:number){
  assert.equal(bytes.readUInt16LE(12),width);assert.equal(bytes.readUInt16LE(14),height);assert.equal(bytes[16],32);
  const row=bytes[17]!&32?y:height-1-y;
  const i=18+bytes[0]!+4*(row*width+x);
  return [bytes[i+2]!,bytes[i+1]!,bytes[i]!,bytes[i+3]!];
}
function verify(frame:Frame, samples:number[][]){
  for(const p of samples)assert.equal(p[3],255,'opaque silhouette was modified');
  // Upper strip: ordinary direct toon, authored default Lambert and authored light().
  const [plain,lambert,custom,thin,thick,disabled,ordinary]=samples as [number[],number[],number[],number[],number[],number[],number[]];
  if(frame==='none'||frame==='moved'||frame==='reversed'){
    for(const p of samples)assert.deepEqual(p,zero,`${frame} unexpectedly lit the material`);
    return;
  }
  if(frame==='back'){
    assert(thin[0]!>55&&thin[0]!>thin[1]!+30&&thin[1]!>thin[2]!+5,`back-lit thin receiver must warm: ${thin}`);
    assert(thick[0]!<5&&disabled[0]!<5,`thick and opt-out controls must not warm: ${thick},${disabled}`);
    assert(ordinary[0]!>ordinary[1]!+20,`ordinary tint did not transmit: ${ordinary}`);
    return;
  }
  if(frame==='omniBack'||frame==='spotBack'){
    assert(thin[0]!>40 && thin[0]!>thin[1]!+20,`${frame} local depth separation must warm the thin receiver: ${thin}`);
    assert(thick[0]!<6&&disabled[0]!<3,`${frame} thick/no-receive controls must not transmit: ${thick},${disabled}`);
    return;
  }
  if(frame==='front'){
    assert.deepEqual(thin,thick);assert.deepEqual(thick,disabled,'front direction must not add transmission');
    assert(custom[0]!>45&&custom[1]!<3,'light() must distinguish directional');
    return;
  }
  // Per-pixel camera at top-left center. The three samples have different X,
  // so evaluate the same pinned Godot Mobile range/angle function at each ray.
  for(const [i,p] of [plain,lambert,custom].entries()){
    const x=([-.5, .5,1.5][i]!) + .5/48, y=-.5/48;
    const d=Math.hypot(x,y,1.25), zcos=1.25/d;
    let att=(1-(d/3)**4)**2/d**1.5;
    if(frame==='spot'){
      const cos=Math.cos(40*Math.PI/180);
      att*=1-Math.max(.0001,Math.min(1,(1-Math.max(zcos,cos))/(1-cos)))**(1/1.7);
    }
    const expect=srgb(.4*.55*att*(i===0?(zcos>=.7?1:zcos>=.35?.65:.30):zcos));
    assert(Math.abs(p[i===2?1:0]!-expect)<=3,`${frame} swatch ${i}: expected ${expect}, saw ${p}`);
    if(i===2)assert(p[0]===0&&p[2]===0,`${frame} light() LIGHT_IS_DIRECTIONAL incorrect: ${p}`);
  }
}
try{
  mkdirSync(source);
  const seals=[];
  for(const suffix of ['shader','gdshader']){
    const materials=['plain','lambert','custom','thin','thick','disabled','ordinary','caster'];
    for(const kind of materials){
      const material={format:'domiro.material/1'};
      if(kind==='plain'||kind==='ordinary'||kind==='caster'){
        put(`${kind}.material.json`,{...material,baseColorFactor:kind==='caster'?[0,0,1,1]:[.4,.4,.4,1],
          ...(kind==='ordinary'?{transmittance:{color:[1,.22,.025],depth:1}}:{})});continue;
      }
      const shader=`${kind}.${suffix}`;
      const transmit=['thin','thick','disabled'].includes(kind);
      put(shader,`shader_type spatial;
render_mode ambient_light_disabled,specular_disabled;
void fragment(){ ALBEDO=vec3(0.4); ${transmit?'SSS_STRENGTH=1.0; SSS_TRANSMITTANCE_COLOR=vec4(1.0,0.22,0.025,1.0); SSS_TRANSMITTANCE_DEPTH=1.0;':''} }
${kind==='custom'?'void light(){ vec3 lane=LIGHT_IS_DIRECTIONAL ? vec3(1,0,0) : vec3(0,1,0); DIFFUSE_LIGHT += lane*LIGHT_COLOR*ATTENUATION*max(dot(NORMAL,LIGHT),0.0)/PI; }':''}`);
      put(`${kind}.material.json`,{...material,shader});
    }
    const mat=(name:string)=>`${name}.material.json`;
    const boardAt=(name:string,x:number,y:number,z=0)=>board(name,x,y,z,mat(name));
    const instances=[boardAt('plain',-.5,.5),boardAt('lambert',.5,.5),boardAt('custom',1.5,.5),
      ...(['thin','thick','disabled','ordinary'] as const).flatMap((name,i)=>{
        const x=i-1.5;
        return [{...boardAt(name,x,-.5),receiveShadow:name!=='disabled'},
          {...board(`rear-${name}`,x,-.5,name==='thick'?-.34:-.025,mat('caster')),castShadow:true}];
      })];
    for(const [frame,lights] of Object.entries(frames)){
      put('domiro.project.json',{format:'domiro.project/1',application:{id:'domiro.conformance.light-surface',entryScene:'view.scene.json'},
        display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
        cameras:[{id:'camera',projection:'orthographic',eye:[0,0,7],target:[0,0,0],up:[0,1,0],orthoHeight:2}],
        viewports:[{id:'view',camera:'camera'}], rendering:{directionalShadows:true}});
      put('view.scene.json',{format:'domiro.scene/1',instances,lights});
      const {files}=compileScenePackage(source,{shaderTools});
      const dir=join(root,`${suffix}-${frame}`);
      for(const [name,bytes] of files){
        assert(!/\.(?:gdshader|shader|gdshaderinc)$/.test(name),`author source leaked: ${name}`);
        const dest=join(dir,name);mkdirSync(dirname(dest),{recursive:true});writeFileSync(dest,bytes);
      }
      const manifest=join(dir,'app.manifest.json');
      seals.push({suffix,frame:frame as Frame,dir,manifest});
    }
  }
  rmSync(source,{recursive:true});
  const prior=new Map<string,number[][]>();
  for(const {suffix,frame,dir,manifest} of seals)for(const backend of ['vulkan','opengl']){
    const output=join(dir,`${backend}.tga`);
    const run=Bun.spawnSync([resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',output],{timeout:30000});
    const log=`${run.stdout.toString()}\n${run.stderr.toString()}`;
    assert.equal(run.exitCode,0,log);assert.match(log,new RegExp(`^backend=${backend}\\r?$`,'m'));assert.match(log,/^known_software=no\r?$/m);assert.match(log,/^fallback_reason=\r?$/m);
    const pixels=readFileSync(output);
    const probes=[[120,24],[168,24],[216,24],[72,72],[120,72],[168,72],[216,72]];
    const samples=probes.map(([x,y])=>sample(pixels,x!,y!));
    console.log(JSON.stringify({suffix,frame,backend,samples}));
    verify(frame,samples);
    const key=`${backend}/${frame}`;
    if(prior.has(key))assert.deepEqual(samples,prior.get(key),'same source across suffixes');else prior.set(key,samples);
    if(backend==='opengl')assert(prior.get(`vulkan/${frame}`)!.every((p,i)=>p.every((v,c)=>Math.abs(v-samples[i]![c]!)<=3)), 'backend pixel comparison');
  }
} finally {rmSync(root,{recursive:true,force:true});}
