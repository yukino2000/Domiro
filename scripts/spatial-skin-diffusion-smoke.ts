// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import {dirname,join,resolve} from 'node:path';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {compileScenePackage} from '../cli/app-pack';

const [player,godotDirectory,glslangDirectory]=process.argv.slice(2).map(p=>resolve(p));
assert(player&&godotDirectory&&glslangDirectory,
  'usage: bun scripts/spatial-skin-diffusion-smoke.ts PLAYER GODOT_DIR GLSLANG_DIR');
const work=mkdtempSync(join(os.tmpdir(),'domiro-skin-')), author=join(work,'author');
const save=(name:string,data:unknown)=>writeFileSync(join(author,name),typeof data==='string'?data:fixtureBytes(data));
const width=512, height=256;
const project={format:'domiro.project/1',application:{id:'domiro.test.skin-diffusion',entryScene:'scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
  cameras:[{id:'front',projection:'orthographic',eye:[0,0,7],target:[0,0,0],up:[0,1,0],near:.1,far:20,orthoHeight:3.2}],
  viewports:[{id:'view',camera:'front'}],rendering:{msaa:1,directionalShadows:true}};
function model(id:string,hx:number,hy:number,material?:string) {
  const vertices=[[-hx,-hy,0],[-hx,hy,0],[hx,hy,0],[hx,-hy,0]].map((position,i)=>({id:`v${i}`,position}));
  save(`${id}.mesh`,{format:'domiro.mesh/1',vertices,faces:[{id:'quad',...(material?{material:`${material}.material.json`}:{}),
    corners:vertices.map(({id:vertex},i)=>({vertex,normal:[0,0,1],uv:[[0,0],[0,1],[1,1],[1,0]][i]}))}]});
  save(`${id}.model.json`,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
}
function pack(id:string, source:string, fog:boolean, suffix='gdshader') {
  save(`skin.${suffix}`,source);
  save('skin.material.json',{format:'domiro.material/1',shader:`skin.${suffix}`});
  save('scene.json',{format:'domiro.scene/1', lights:[{id:'sun',type:'directional',direction:[.8,0,.6],color:[1,.7,0],intensity:.9}],
    instances:[{id:'receiver',model:'receiver.model.json',receiveShadow:true},
      ...(id==='no-caster'?[]:[{id:'caster',model:'caster.model.json',castShadow:true,transform:{translation:[3.8,0,2.85]}}]),
      {id:'eye',model:'eye.model.json',transform:{translation:[.43,.42,.14]}},
      {id:'diffuse-control',model:'control.model.json',receiveShadow:true,transform:{translation:[0,-1.12,0]}}],
    ...(fog?{fogVolumes:[{id:'air',shape:'box',position:[0,0,1.5],size:[6.4,3.2,1.8],shader:'air.gdshader'}]}:{})});
  const {files}=compileScenePackage(author,{shaderTools:{godotDirectory,glslangDirectory}});
  const dir=join(work,id);
  for(const [name,bytes] of files){
    assert(!/\.(?:gdshader|shader|gdshaderinc)$/.test(name));
    const path=join(dir,name);mkdirSync(dirname(path),{recursive:true});writeFileSync(path,bytes);
  }
  const manifest=join(dir,'app.manifest.json');
  return {dir,manifest};
}
function render(p:ReturnType<typeof pack>,driver='vulkan',rejected?:RegExp) {
  const path=join(p.dir,`${driver}.tga`);
  const r=Bun.spawnSync([player,'--render-manifest',p.manifest,'--backend','gpu','--gpu-backend',driver,'--output',path],{timeout:45000});
  const log=r.stdout.toString()+r.stderr.toString();
  if(rejected){assert.notEqual(r.exitCode,0);assert.match(log,rejected);return Buffer.alloc(0);}
  assert.equal(r.exitCode,0,log);assert.match(log,/backend=vulkan\r?\n/);assert.match(log,/known_software=no/);
  const bytes=readFileSync(path);
  assert.deepEqual([bytes.readUInt16LE(12),bytes.readUInt16LE(14),bytes[16],bytes[17]],[width,height,32,0x28]);
  return bytes;
}
const pixel=(im:Buffer,x:number,y:number)=>[...im.subarray(18+(y*width+x)*4,22+(y*width+x)*4)];
const skin=(strength?:string,extra='')=>`shader_type spatial;
render_mode cull_disabled,ambient_light_disabled,specular_disabled${strength===undefined?'':',sss_mode_skin'}${extra};
void fragment(){ ALBEDO=vec3(0.8,0.65,0.1); EMISSION=vec3(0,0,UV.x<0.5?0.14:0.32);
${strength===undefined?'':`SSS_STRENGTH=${strength};`} }`;
try {
  mkdirSync(author); save('domiro.project.json',project);
  model('receiver',2.45,.73,'skin');model('caster',.48,.95);model('eye',.16,.12,'eye');model('control',1.42,.21,'plain');
  save('eye.gdshader','shader_type spatial; render_mode unshaded,cull_disabled,fog_disabled; void fragment(){ ALBEDO=vec3(.0,.08,.65); }');
  save('plain.gdshader',skin());
  for(const [id,shader] of [['eye','eye.gdshader'],['plain','plain.gdshader']])
    save(`${id}.material.json`,{format:'domiro.material/1',shader});
  save('air.gdshader','shader_type fog; void fog(){ DENSITY=.31; ALBEDO=vec3(0.0); EMISSION=vec3(0.08,0.12,0.02); }');
  assert.throws(()=>pack('conflict',skin('1.0',',fog_disabled'),false),/sss_mode_skin needs/);
  const off=pack('original',skin(),false),zero=pack('zero',skin('0.0'),false);
  const noCaster=pack('no-caster',skin(),false);
  const on=pack('skin',skin('1.0'),false), spell=pack('suffix',skin('1.0'),false,'shader');
  const half=pack('half',skin('0.5'),false), fogZero=pack('fog-zero',skin('0.0'),true), fogOn=pack('fog-skin',skin('1.0'),true);
  rmSync(author,{recursive:true});
  const a=render(off),z=render(zero),b=render(on),mid=render(half), fz=render(fogZero),fb=render(fogOn);
  assert.deepEqual(z,a,'strength zero must match an unmodified material byte-for-byte');
  const fullyLit=render(noCaster);
  assert.deepEqual(render(spell),b,'authored suffix must not affect runtime output');
  render(on,'opengl',/skin diffusion requires Vulkan/i);
  const row=128;
  const jumps=[];
  for (let x=90;x<420;x++) {
    const n=Math.abs(pixel(a,x,row)[2]!-pixel(a,x-1,row)[2]!);
    if(n>0 && pixel(a,x,row)[3]===255 && pixel(a,x-1,row)[3]===255) jumps.push({x,n});
  }
  jumps.sort((a,b)=>b.n-a.n);
  assert(jumps.length>=2&&jumps[0]!.n>8,JSON.stringify({reason:'expected physical shadow edges',jumps:jumps.slice(0,12),
    unfiltered:[140,215,256,298,375].map(x=>pixel(a,x,row)),filtered:[140,215,256,298,375].map(x=>pixel(b,x,row))}));
  assert(pixel(fullyLit,256,row)[2]!>pixel(a,256,row)[2]!+45,'actual caster must remove light inside its projected silhouette');
  let affected=0;
  for(let y=0;y<height;y++)for(let x=0;x<width;x++) {
    const old=pixel(a,x,y),changed=pixel(b,x,y);
    assert.equal(changed[3],old[3],'diffusion changed opaque ownership');
    assert.equal(changed[0],old[0],'diffusion blurred independent blue emission');
    if(old[1]!==changed[1]||old[2]!==changed[2]) ++affected;
    if(y<68||y>187||x<60||x>452) assert.deepEqual(old,changed,'unrelated geometry or background changed');
  }
  const edge=jumps[0]!.x;
  const coordinates=Array.from({length:13},(_,i)=>edge+i-6);
  const band=(im:Buffer)=>coordinates.map(x=>pixel(im,x,row)[2]);
  const variation=(im:Buffer)=>coordinates.reduce((n,x)=>n+Math.abs(pixel(im,x,row)[2]!-pixel(a,x,row)[2]!),0);
  assert(affected>100 && variation(b)>variation(mid) && variation(mid)>0,'authored strength must scale visible shadow diffusion');
  assert(Math.abs(pixel(b,edge,row)[2]!-pixel(b,edge-1,row)[2]!)<jumps[0]!.n,'shadow discontinuity did not soften');
  const eye=[290,94] as const;
  assert.deepEqual(pixel(b,...eye),pixel(a,...eye));assert.deepEqual(pixel(fb,...eye),pixel(a,...eye),'per-material fog opt-out lost');
  assert.notDeepEqual(pixel(fz,135,128),pixel(a,135,128),'the fog volume must affect ordinary skin');
  let fogChanged=0;
  for(const x of coordinates) if(pixel(fz,x,row).join()!=pixel(fb,x,row).join()) ++fogChanged;
  assert(fogChanged>2,'skin diffusion was lost before fog composite');
  console.log(JSON.stringify({backend:'vulkan',sourceFree:true,affected,edge,without:band(a),half:band(mid),skin:band(b),
    fogBefore:band(fz),fogAfter:band(fb),eye:pixel(fb,...eye),background:pixel(b,12,12),emissionPreserved:true}));
} finally {rmSync(work,{recursive:true,force:true});}
