// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';
import {bakeRoomReflection} from '../cli/room-reflection-bake';

const [player,probe,godot,glslang]=process.argv.slice(2).map(p=>resolve(p));
assert(player&&probe&&godot&&glslang,'usage: bun scripts/room-reflection-smoke.ts PLAYER PROBE GODOT_DIR GLSLANG_DIR');
const root=mkdtempSync(join(os.tmpdir(),'domiro-room-reflection-'));
const author=join(root,'author');
const save=(file:string,data:unknown)=>writeFileSync(join(author,file),typeof data==='string'?data:fixtureBytes(data));
const project={format:'domiro.project/1',application:{id:'domiro.conformance.room-reflection',entryScene:'view.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:128,height:128}}]},
  cameras:[{id:'camera',projection:'orthographic',eye:[-3,0,5],target:[-3,0,0],up:[0,1,0],orthoHeight:2}],
  viewports:[{id:'view',camera:'camera'}]};
const material=(id:string,shader:string,uniforms?:object)=>save(`${id}.material.json`,{format:'domiro.material/1',shader,...(uniforms?{uniforms}:{})});
function quad(id:string,position:number[],half:number) {
  const mesh=`${id}.mesh`,model=`${id}.model.json`;
  const vertices=[[-half,-half],[-half,half],[half,half],[half,-half]].map(([x,y],i)=>({id:`p${i}`,position:[x,y,0]}));
  save(mesh,{format:'domiro.mesh/1',vertices,faces:[{id:'quad',material:`${id}.material.json`,
    corners:vertices.map((v,i)=>({vertex:v.id,normal:[0,0,1],uv:[[0,1],[0,0],[1,0],[1,1]][i]}))}]});
  save(model,{format:'domiro.model/1',meshes:[mesh]});
  return {id,model,transform:{translation:position}};
}
function seal(id:string) {
  const {files}=compileScenePackage(author,{shaderTools:{godotDirectory:godot,glslangDirectory:glslang}});
  const dir=join(root,id);
  for(const [name,bytes] of files) {
    assert(!/\.(?:shader|gdshader|gdshaderinc)$/.test(name),'shader source leaked into package');
    const path=join(dir,name);mkdirSync(dirname(path),{recursive:true});writeFileSync(path,bytes);
  }
  const marker=join(dir,'app.manifest.json');
  return {dir,marker};
}
function run(args:string[],expected=0) {
  const result=Bun.spawnSync(args,{timeout:30000});
  const message=`${result.stdout.toString()}\n${result.stderr.toString()}`;
  if(expected===0) assert.equal(result.exitCode,0,message); else assert.notEqual(result.exitCode,0,message);
  return message;
}
try {
  mkdirSync(author);save('domiro.project.json',project);
  save('emitter.gdshader',`shader_type spatial; render_mode cull_disabled,ambient_light_disabled; uniform vec3 roomColor; void fragment(){ALBEDO=vec3(0.0); EMISSION=roomColor;}`);
  material('red','emitter.gdshader',{roomColor:[3.2,.05,.02]});material('blue','emitter.gdshader',{roomColor:[.02,.05,2.8]});
  save('view.scene.json',{format:'domiro.scene/1',instances:[quad('red',[-3,0,2],.38),quad('blue',[3,0,2],.38)],lights:[]});
  const bakeSource=seal('capture');
  rmSync(join(author,'emitter.gdshader'));
  for(const [name,x] of [['room-a',-3],['room-b',3]] as const){
    const output=join(author,`${name}.tga`);
    const baked=bakeRoomReflection({app:bakeSource.marker,output,origin:[x,0,0],player});
    console.log(`${name}: linear peak ${baked.maxRadiance}`);
    assert(baked.maxRadiance>2.5,'capture was clamped or tone-mapped before baking');
  }
  const packages=[];
  for(const suffix of ['shader','gdshader']){
    save(`reflect.${suffix}`,`shader_type spatial; render_mode cull_disabled,specular_disabled; uniform float width=0.0; void fragment(){ALBEDO=vec3(.8);METALLIC=1.0;ROUGHNESS=width;}`);
    save(`sky.${suffix}`,`shader_type sky; void sky(){ COLOR=vec3(.01,.65,.02); }`);
    save(`direct.${suffix}`,`shader_type spatial; render_mode cull_disabled,ambient_light_disabled,specular_disabled; void fragment(){ALBEDO=vec3(.4);}`);
    save(`person.${suffix}`,`shader_type spatial; render_mode cull_disabled,unshaded; void fragment(){ALBEDO=vec3(.9,.7,.05);}`);
    material('mirror',`reflect.${suffix}`);material('rough',`reflect.${suffix}`,{width:.72});
    material('direct',`direct.${suffix}`);material('person',`person.${suffix}`);
    const scene={format:'domiro.scene/1',instances:[quad('mirror',[-3,.375,0],.29),quad('rough',[-3,-.375,0],.29),
      quad('direct',[-3.68,0,0],.14),quad('person',[-2.32,0,1.7],.14)],
      lights:[{id:'key',type:'directional',direction:[0,0,1],intensity:.6}]};
    const sky={shader:`sky.${suffix}`};
    save('view.scene.json',{...scene,environment:{sky,reflectionProbes:[{id:'west',min:[-5,-1,-1],max:[0,1,1],radiance:'room-a.tga'},
      {id:'east',min:[-.5,-1,-1],max:[5,1,1],radiance:'room-b.tga'}]}});
    const withRooms=seal(suffix);
    save('view.scene.json',{...scene,environment:{sky}});
    packages.push({...withRooms,absent:seal(`${suffix}-absent`)});
  }
  rmSync(author,{recursive:true});
  let reference:Buffer|undefined;
  for(const {dir,marker,absent} of packages) {
    const stock=join(dir,'stock.tga'),retained=join(dir,'retained.tga');
    const log=run([player,'--render-manifest',marker,'--backend','gpu','--gpu-backend','vulkan','--output',stock]);
    assert.match(log,/^backend=vulkan\r?$/m);assert.match(log,/^known_software=no\r?$/m);assert.match(log,/^fallback_reason=\r?$/m);
    console.log(run([probe,marker,retained,absent.marker]).trim());
    const pixels=readFileSync(stock);
    assert.deepEqual(readFileSync(retained),pixels,'retained initial render must match stock Player');
    if(reference)assert.deepEqual(pixels,reference,'source suffix changes rendered result');else reference=pixels;
    assert.match(run([player,'--render-manifest',marker,'--backend','gpu','--gpu-backend','opengl','--output',join(dir,'gl.tga')],1),/reflection probes require Vulkan/);
    const scene=readFileSync(join(dir,'scene.render'),'utf8');
    assert.match(scene,/^DOMIRO_SCENE 15\r?$/m);
    const firstAtlas=scene.match(/^sealed_texture (texture-[0-9a-f]{64}\.tga)\r?$/m)?.[1];
    assert(firstAtlas,'expected atlas in the sealed texture inventory');
    const atlasPath=join(dir,firstAtlas), modified=readFileSync(atlasPath);
    modified[18]=modified[18]!^1;writeFileSync(atlasPath,modified);
    run([player,'--render-manifest',marker,'--backend','gpu','--gpu-backend','vulkan','--output',join(dir,'tampered.tga')],1);
  }
} finally {rmSync(root,{recursive:true,force:true});}
