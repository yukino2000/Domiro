// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player,probe,godot,glslang]=process.argv.slice(2).map(p=>resolve(p));
assert(player&&probe&&godot&&glslang,'usage: bun scripts/spatial-light-inputs-smoke.ts PLAYER PROBE GODOT_DIR GLSLANG_DIR');
const shaderTools={godotDirectory:godot,glslangDirectory:glslang};
const root=mkdtempSync(join(os.tmpdir(),'domiro-light-inputs-'));
const author=join(root,'author');
const put=(path:string,data:unknown)=>writeFileSync(join(author,path),typeof data==='string'?data:fixtureBytes(data));
function card(id:string,x:number,z:number,half:number){
  const vertices=[[-half,-half],[-half,half],[half,half],[half,-half]].map(([u,v],i)=>({id:`p${i}`,position:[x+u!,v,z]}));
  const mesh=`${id}.mesh`,model=`${id}.model.json`;
  put(model,{format:'domiro.model/1',meshes:[mesh]});
  put(mesh,{format:'domiro.mesh/1',vertices,faces:[{id:'quad',...(id==='caster'?{}:{material:`${id}.material.json`}),
    corners:vertices.map((v,i)=>({vertex:v.id,normal:[0,0,1],uv:[[0,1],[0,0],[1,0],[1,1]][i]}))}]});
  return {id,model};
}
const standard='ambient_light_disabled,specular_disabled';
const color='ALBEDO=vec3(0.25,0.5,0.8);';
const fragment=(code:string,mode=standard)=>`shader_type spatial; render_mode ${mode}; void fragment(){${color}${code}}`;
const shift=`shader_type spatial; render_mode ${standard};
uniform float shift_enabled=1.0;
uniform float side=1.0;
void fragment(){ ALBEDO=vec3(0.55); if(shift_enabled>0.5) LIGHT_VERTEX=vec3(side*0.35,0.0,LIGHT_VERTEX.z); }
void light(){ DIFFUSE_LIGHT += LIGHT_COLOR*ATTENUATION*max(dot(NORMAL,LIGHT),0.0)*max(VIEW.z,0.0)/PI; }`;
const materials=[fragment('RIM += 0.0; BACKLIGHT += vec3(RIM_TINT);'),fragment('RIM += 0.18;'),
  fragment('RIM += 0.18; RIM_TINT += 1.0;'),fragment('BACKLIGHT += vec3(0.4,0.1,0.0);'),
  fragment('BACKLIGHT += vec3(0.4,0.1,0.0);')+'void light(){ DIFFUSE_LIGHT += BACKLIGHT*LIGHT_COLOR*ATTENUATION/PI; }',
  fragment('RIM=1.0; RIM_TINT=1.0; BACKLIGHT=vec3(1.0); LIGHT_VERTEX=vec3(25.0,0.0,-1.0);','unshaded'),shift,shift];
const project={format:'domiro.project/1',application:{id:'domiro.conformance.spatial-light-inputs',entryScene:'view.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:320,height:80}}]},
  cameras:[{id:'camera',projection:'orthographic',eye:[0,0,7],target:[0,0,0],up:[0,1,0],orthoHeight:2,cullMask:1}],
  viewports:[{id:'view',camera:'camera'}]};
function run(args:string[]){
  const result=Bun.spawnSync(args,{timeout:30000});
  const log=`${result.stdout.toString()}\n${result.stderr.toString()}`;
  assert.equal(result.exitCode,0,log);return log;
}
try{
  mkdirSync(author);
  const seals=[];
  for(const suffix of ['shader','gdshader']) {
    const instances=materials.map((text,i)=>{
      const id=`card-${i}`, shader=`${id}.${suffix}`;
      put(shader,text);
      put(`${id}.material.json`,{format:'domiro.material/1',shader,...(i>=6?{uniforms:{side:i===6?-1:1}}:{})});
      return {...card(id,i-3.5,0,.39),receiveShadow:i>=6};
    });
    put('view.scene.json',{format:'domiro.scene/1',instances:[...instances,{...card('caster',-.175,.5,.16),renderLayers:2,castShadow:true}],
      lights:[{id:'sun',type:'directional',direction:[0,0,-1],intensity:.5}]});
    put('domiro.project.json',{...project,rendering:{directionalShadows:true}});
    assert.throws(()=>compileScenePackage(author,{shaderTools}),/LIGHT_VERTEX writes cannot receive directional shadows/);
    put('domiro.project.json',project);
    const {files,manifest}=compileScenePackage(author,{shaderTools});
    assert(manifest.renderScene);
    const sealed=join(root,suffix);
    for(const [name,bytes] of files){
      assert(!/\.(?:shader|gdshader|gdshaderinc)$/.test(name),'source leaked into archive');
      const dest=join(sealed,name);mkdirSync(dirname(dest),{recursive:true});writeFileSync(dest,bytes);
    }
    const marker=join(sealed,'app.manifest.json');
    seals.push({sealed,marker});
  }
  rmSync(author,{recursive:true});
  let reference:Buffer|undefined;
  for(const {sealed,marker} of seals)for(const backend of ['vulkan','opengl']){
    const stock=join(sealed,`${backend}-stock.tga`), output=join(sealed,`${backend}-probe.tga`);
    const log=run([player,'--render-manifest',marker,'--backend','gpu','--gpu-backend',backend,'--output',stock]);
    assert.match(log,new RegExp(`^backend=${backend}\\r?$`,'m'));assert.match(log,/^known_software=no\r?$/m);assert.match(log,/^fallback_reason=\r?$/m);
    console.log(run([probe,marker,backend,output]).trim());
    const picture=readFileSync(stock);
    assert.deepEqual(picture,readFileSync(output),'retained ownership probe differs from stock Player');
    if(reference) assert.deepEqual(picture,reference,'backend or suffix changed the stock picture');else reference=picture;
  }
} finally {rmSync(root,{recursive:true,force:true});}
