// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {existsSync,mkdirSync,mkdtempSync,readFileSync,realpathSync,rmSync,writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import os from 'node:os';
import {compileScenePackage} from '../cli/app-pack';
const sha=(b:Uint8Array|string)=>createHash('sha256').update(b).digest('hex');
const [playerPath,rendererPath,probePath,godotDirectory,glslangDirectory]=process.argv.slice(2);
assert(process.platform==='win32' && playerPath && rendererPath && probePath && godotDirectory && glslangDirectory,
  'usage (Windows): bun scripts/spatial-coverage-smoke.ts PLAYER RENDERER PROBE GODOT_DIR GLSLANG_DIR');
const out=process.env.COVERAGE_PACK || mkdtempSync(join(os.tmpdir(),'domiro-coverage-'));
const prefix='shader_type spatial; render_mode unshaded, cull_disabled';
const sourceFor=(mode:string,body:string)=>`${prefix}${mode ? ', '+mode : ''};\nvoid fragment(){${body}}`;
const shaderTools={godotDirectory:resolve(godotDirectory),glslangDirectory:resolve(glslangDirectory)};
const contents:Record<string,string>={
 backdrop:sourceFor('','ALBEDO=vec3(.36,.25,.16);'),
 stop:sourceFor('','ALBEDO=vec3(0,1,0);'),
 implicit:sourceFor('','ALBEDO=vec3(.16,.09,.25); ALPHA=.5;'),
 mix:sourceFor('blend_mix','ALBEDO=vec3(.16,.09,.25); ALPHA=.5;'),
 add:sourceFor('blend_add','ALBEDO=vec3(.16,.09,.25); ALPHA=.5;'),
 sub:sourceFor('blend_sub','ALBEDO=vec3(.16,.09,.25); ALPHA=.5;'),
 mul:sourceFor('blend_mul','ALBEDO=vec3(.16,.09,.25); ALPHA=.5;'),
 premul:sourceFor('blend_premul_alpha','ALBEDO=vec3(.16,.09,.25); ALPHA=.5; PREMUL_ALPHA_FACTOR=.25;'),
 scissor:sourceFor('','ALBEDO=vec3(1,0,0); ALPHA=UV.x<.5?.25:.75; ALPHA_SCISSOR_THRESHOLD=.5;'),
 hash:sourceFor('','ALBEDO=vec3(1,0,0); ALPHA=UV.x<.2?0.0:UV.x>.8?1.0:.45; ALPHA_HASH_SCALE=1.35;'),
 hair:sourceFor('alpha_to_coverage','ALBEDO=vec3(1,0,0); ALPHA=UV.x<.2?0.0:UV.x>.8?1.0:.5;'),
 hairone:sourceFor('alpha_to_coverage_and_one','ALBEDO=vec3(1,0,0); ALPHA=UV.x<.2?0.0:UV.x>.8?1.0:.5;'),
 edge:sourceFor('alpha_to_coverage_and_one','ALBEDO=vec3(1,0,0); ALPHA=UV.x; ALPHA_SCISSOR_THRESHOLD=.30; ALPHA_ANTIALIASING_EDGE=.1945; ALPHA_TEXTURE_COORDINATE=UV*32.0;'),
};
const project={format:'domiro.project/1',application:{id:'domiro.conformance.spatial-coverage',entryScene:'view.scene.json'},
  display:{surfaces:[{id:'main',viewport:'front',layer:'regular',extent:{mode:'fixed',unit:'dip',width:240,height:160}}]},
  cameras:[{id:'main',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:4,near:1,far:11}],
  viewports:[{id:'front',camera:'main'}]};
const names=['blend','cutout','a2c','a2c1','ordinary'];
function pack(){
  const source=realpathSync.native(mkdirSync(join(out,'author'),{recursive:true}) ?? join(out,'author'));
  const put=(name:string,data:object|string)=>writeFileSync(join(source,name),typeof data==='string'?data:fixtureBytes(data));
  try {
    const quad=(id:string,which:string,hx:number,hy:number,ext:string)=>{
      const pos=[[-hx,-hy,0],[hx,-hy,0],[hx,hy,0],[-hx,hy,0]],uv=[[0,0],[1,0],[1,1],[0,1]];
      if (which) put(`${id}.material.json`,{format:'domiro.material/1',shader:`${which}.${ext}`});
      put(`${id}.mesh`,{format:'domiro.mesh/1',vertices:pos.map((position,i)=>({id:`v${i}`,position})),
        faces:[[0,1,2],[0,2,3]].map((row,i)=>({id:`f${i}`,...(which?{material:`${id}.material.json`}:{}),corners:row.map(k=>({vertex:`v${k}`,normal:[0,0,1],uv:uv[k]}))}))});
      put(`${id}.model.json`,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
    };
    for(const [key,body] of Object.entries(contents))for(const ext of ['shader','gdshader'])put(`${key}.${ext}`,body);
    quad('backdrop','backdrop',2.99,1.99,'shader'); quad('stop','stop',.05,1.9,'shader');
    const instance=(id:string,x:number,y:number,z:number)=>({id,model:`${id}.model.json`,transform:{translation:[x,y,z]}});
    {
      quad('receiver','',2.99,1.99,'shader');
      quad('scissor','scissor',.70,.53,'gdshader');
      quad('hash','hash',.70,.53,'shader');
      for(const [name,on] of [['shadow-on',true],['shadow-off',false]] as const){
        put('domiro.project.json',{...project,rendering:{msaa:1,directionalShadows:true}});
        put('view.scene.json',{format:'domiro.scene/1',lights:[{id:'key',type:'directional',direction:[.8,0,.6],color:[1,1,1],intensity:1}],
          instances:[{...instance('receiver',0,0,0),receiveShadow:true},
            {...instance('scissor',0,.95,1.5),castShadow:on},{...instance('hash',0,-.95,1.5),castShadow:on}]});
        const {files}=compileScenePackage(source,{shaderTools});
        for(const [p,data] of files){const dest=join(out,name,p);mkdirSync(dirname(dest),{recursive:true});writeFileSync(dest,data);}
      }
    }
    const setup=(name:string)=>{
      const samples=name==='a2c'||name==='a2c1'?4:1;
      const modes=name==='blend'?['implicit','mix','add','sub','mul','premul']:
        name==='cutout'?['scissor','hash']:name==='a2c'?['hair','edge']:name==='a2c1'?['hairone','edge']:[];
      const objects=[instance('backdrop',0,0,-1)];
      for(const [i,mode] of modes.entries()) for(const [lane,ext] of ['shader','gdshader'].entries()){
        const id=`${mode}-${ext}`, x=name==='blend'?(i-2.5)*.95:i*2.5-1.25;
        quad(id,mode,name==='blend'?.41:1.12,.70,ext);
        objects.push(instance(id,x,lane===0?1:-1,0));
      }
      if(samples===4)objects.push(instance('stop',-1.02,0,1));
      put('domiro.project.json',{...project,rendering:{msaa:samples}});
      put('view.scene.json',{format:'domiro.scene/1',instances:objects});
    };
    for(const name of names){
      setup(name);
      const {files}=compileScenePackage(source,{shaderTools});
      assert.equal(String(files.get('scene.render')).includes(' SPATIAL_COVERAGE '),name!=='ordinary');
      for(const [p,data] of files){assert(!/\.(?:shader|gdshader)$/.test(p));const target=join(out,name,p);mkdirSync(dirname(target),{recursive:true});writeFileSync(target,data);}
    }
    setup('a2c');put('domiro.project.json',{...project,rendering:{msaa:1}});
    assert.throws(()=>compileScenePackage(source,{shaderTools}),/requires explicit MSAA/);
    setup('blend');put('implicit.shader',sourceFor('blend_add','ALPHA=.5; ALPHA_SCISSOR_THRESHOLD=.3;'));
    assert.throws(()=>compileScenePackage(source,{shaderTools}),/coverage requires ALPHA, default blend/);
  } finally {rmSync(source,{recursive:true,force:true});}
}
console.log(out);
if(!process.env.COVERAGE_PACK) pack();
if (process.env.COVERAGE_PACK_ONLY) process.exit(0);
assert(!existsSync(join(out,'author')));
const bbox=(a:Buffer,x:number,y:number)=>{const off=18+a[0]!+4*(x+240*((a[17]!&0x20)?y:159-y));return [a[off+2]!,a[off+1]!,a[off]!,a[off+3]!];};
const run=(args:string[],wanted?:RegExp)=>{
 const p=Bun.spawnSync(args,{timeout:60_000}), log=`${p.stdout}\n${p.stderr}`;
 if(wanted){assert.notEqual(p.exitCode,0);assert.match(log,wanted);}
 else {assert.equal(p.exitCode,0,log);assert.match(log,/known_software=no/);assert.match(log,/fallback_reason=\r?\n/);}
 return p;
};
const player=resolve(playerPath),renderer=resolve(rendererPath),probe=resolve(probePath);
for(const backend of process.env.COVERAGE_BACKEND?[process.env.COVERAGE_BACKEND]:['vulkan','opengl']) for(const name of [...names,'shadow-on','shadow-off']){
 const d=join(out,name), manifest=join(d,'app.manifest.json'),scene=join(d,'scene.render');
 const p=join(d,backend+'-player.tga'),r=join(d,backend+'-renderer.tga');
 rmSync(p,{force:true});rmSync(r,{force:true});
 const detached=[player,'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',p];
 const render=[renderer,'--gpu','--scene','--gpu-backend',backend];
 const args=[...render,scene,r,'240','160'];
 run([...detached]);
 const im=readFileSync(p);
 if(name.startsWith('shadow-'))continue;
 if(name==='a2c'||name==='a2c1')run(args,/requires.*MSAA/i);
 else {run(args);assert(im.equals(readFileSync(r)),`${backend} ${name} Player vs Renderer`);}
 if (name==='cutout'||name==='a2c'||name==='a2c1') {
   const witness=join(d,backend+'-probe.tga');
   const trace=run([probe,manifest,backend,name==='cutout'?'1':'4',name,witness]);
   assert(im.equals(readFileSync(witness)),`${backend} ${name} live ownership frame vs Player`);
   console.log(trace.stdout.toString().trim());
 }
 if(name==='blend') {
   const samples=Array.from({length:6},(_,i)=>bbox(im,Math.round(120+(i-2.5)*38),40));
   assert.deepEqual(samples,samples.map((_,i)=>bbox(im,Math.round(120+(i-2.5)*38),120)));
   assert.deepEqual(samples[0],samples[1]);
   const expected=[[139,115,125,255],[139,115,125,255],[160,133,131,255],[164,143,61,191],[95,60,80,128],[129,107,105,255]];
   assert(samples.every((s,i)=>s.every((channel,j)=>Math.abs(channel-expected[i]![j]!)<=1)), JSON.stringify(samples));
   console.log(backend,name,samples);
 } else if(name==='cutout') {
   assert.deepEqual(bbox(im,50,40),bbox(im,50,120)); assert.deepEqual(bbox(im,90,40),[255,0,0,255]);
   const count=(y:number)=>Array.from({length:36},(_,j)=>Array.from({length:36},(_,i)=>bbox(im,151+i,y+j)[0]===255).filter(Boolean).length).reduce((a,b)=>a+b,0);
   const sampleCount=count(22); assert(sampleCount>300&&sampleCount<1000);assert(Math.abs(sampleCount-count(102))<150);
   console.log(backend,name,'scissor',bbox(im,50,40),bbox(im,90,40),'hash',sampleCount,count(102));
 } else if(name==='a2c'||name==='a2c1') {
   const xValues=[40,69,79,94,105,168,169,170,205];
   const actual=xValues.map(x=>bbox(im,x,40));
   assert.deepEqual(actual,xValues.map(x=>bbox(im,x,120)));
   assert(actual[1]![0]!>actual[0]![0]! && actual[1]![0]!<actual[4]![0]!);assert.deepEqual(actual[2],[0,255,0,255]);
   assert(actual[5]![0]!<actual[6]![0]! && actual[6]![0]!<actual[7]![0]!,
     `${backend}: authored edge did not cover a strict subset of the pixel's samples: ${JSON.stringify(actual.slice(5,8))}`);
   console.log(backend,name,actual);
 } else console.log(backend,name,sha(im));
}
for(const backend of process.env.COVERAGE_BACKEND?[process.env.COVERAGE_BACKEND]:['vulkan','opengl']) {
 const [on,off]=['shadow-on','shadow-off'].map(n=>readFileSync(join(out,n,backend+'-player.tga')));
 for(const [name,top,bottom] of [['scissor',28,58],['hash',104,134]] as const) {
   let shadowed=0,lit=0;
   for(let y=top;y<bottom;y++)for(let x=10;x<230;x++){
     const a=bbox(on!,x,y)[1]!, b=bbox(off!,x,y)[1]!;
     if(b>20&&a<b-5)shadowed++; else if(b>20)lit++;
   }
   assert(shadowed>=100&&lit>100,`${backend} ${name} shadowed=${shadowed} lit=${lit}`);
   console.log(backend,name,'shadowed',shadowed,'lit',lit);
 }
}
