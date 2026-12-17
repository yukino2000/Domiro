// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {copyFileSync,mkdirSync,mkdtempSync,readFileSync,readdirSync,rmSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [author,probe,frontend,glslang] = process.argv.slice(2).map(x=>resolve(x));
assert(author,'usage: bun scripts/baked-gi-smoke.ts MATCHED_CLI [MOTION_PROBE [GODOT_DIR GLSLANG_DIR]]');
const root=mkdtempSync(join(os.tmpdir(),'domiro-gi-proof-')), src=join(root,'author');
const ext=process.platform==='win32'?'.exe':'';
const put=(file:string,json:object)=>writeFileSync(join(src,file),fixtureBytes(json));
function sealCombined(name:string,scene:object) {
  put('domiro.project.json',project);put('scene.json',scene);
  const pkg=compileScenePackage(src,{shaderTools:{godotDirectory:frontend,glslangDirectory:glslang}});
  const out=join(root,name);
  for(const [file,bytes] of pkg.files){const p=join(out,file);mkdirSync(dirname(p),{recursive:true});writeFileSync(p,bytes);}
  const stock=`domiro-player${ext}`;
  copyFileSync(join(dirname(author),stock),join(out,stock));
  return out;
}
function run(args:string[],reject?:RegExp) {
  const v=Bun.spawnSync(args,{timeout:50_000});
  const text=v.stdout.toString()+v.stderr.toString();
  if(reject){assert.notEqual(v.exitCode,0,text);assert.match(text,reject);}
  else assert.equal(v.exitCode,0,text);
  return text;
}
function quad(id:string, points:number[][], normal:number[], material?:string, uv2=true) {
  put(`${id}.mesh`,{format:'domiro.mesh/1',vertices:points.map((position,i)=>({id:`v${i}`,position})),
    faces:[{id:'q',...(material?{material:`${material}.material.json`}:{}),corners:[[0,1],[1,1],[1,0],[0,0]].map((uv,i)=>({
      vertex:`v${i}`,uv,normal,...(uv2?{uv2:uv}:{})}))}]});
  put(`${id}.model.json`,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
}
const project={format:'domiro.project/1',application:{id:'domiro.test.baked-gi',entryScene:'scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:256,height:192}}]},
  cameras:[{id:'main',projection:'orthographic',eye:[0,0,8],target:[0,0,0],up:[0,1,0],orthoHeight:4,cullMask:1}],
  viewports:[{id:'view',camera:'main'}],rendering:{directionalShadows:true}};
const pack=(name:string,scene:object,config=project,reject?:RegExp)=>{
  put('domiro.project.json',config);put('scene.json',scene);
  const out=join(root,name);
  run([author,'build','--project',src,'--output',out],reject);
  return out;
};
function render(out:string,driver='vulkan',reject?:RegExp){
  const frame=join(out,`${driver}.tga`);
  const manifest=join(out,'app.manifest.json');
  const report=run([join(out,`domiro-player${ext}`),'--render-manifest',manifest,
    '--backend','gpu','--gpu-backend',driver,'--output',frame],reject);
  if(reject)return (x:number,y:number)=>[x,y];
  assert.match(report,/backend=vulkan/);assert.match(report,/known_software=no/);
  const bytes=readFileSync(frame);
  assert.equal(bytes.readUInt16LE(12),256);assert.equal(bytes.readUInt16LE(14),192);assert.equal(bytes[16],32);
  return (x:number,y:number)=>{
    const sx=Math.round(128+x*48),sy=Math.round(96-y*48);
    const p=18+bytes[0]!+4*((bytes[17]!&32?sy:191-sy)*256+sx);
    return [bytes[p+2]!,bytes[p+1]!,bytes[p]!,bytes[p+3]!];
  };
}
try {
  mkdirSync(src);
  quad('receiver',[[-.55,-.65,0],[.55,-.65,0],[.55,.45,0],[-.55,.45,0]],[0,0,1]);
  quad('bounce',[[1,-1.8,.1],[2,-1.8,1.1],[2,1.8,1.1],[1,1.8,.1]],[-.7071068,0,.7071068],'wall');
  quad('blocker',[[-.9,-1.4,2],[.9,-1.4,2],[.9,1.4,2],[-.9,1.4,2]],[0,0,1],undefined,false);
  quad('prop',[[-.18,-.13,0],[.18,-.13,0],[.18,.13,0],[-.18,.13,0]],[0,0,1],undefined,false);
  quad('legacy',[[-1.9,-.3,0],[-1.3,-.3,0],[-1.3,.3,0],[-1.9,.3,0]],[0,0,-1],'legacy');
  const legacy=Buffer.alloc(22);legacy.set([2],2);legacy.writeUInt16LE(1,12);legacy.writeUInt16LE(1,14);legacy.set([32,0x28],16);legacy.set([0,64,0,255],18);
  writeFileSync(join(src,'legacy.tga'),legacy);
  put('legacy.material.json',{format:'domiro.material/1',lightmap:'legacy.tga'});
  const wall=(color:number[])=>put('wall.material.json',{format:'domiro.material/1',baseColorFactor:[...color,1]});
  const rows=[{id:'receiver',model:'receiver.model.json',receiveShadow:true,bakedGI:'static'},
    {id:'wall',model:'bounce.model.json',bakedGI:'static'},
    {id:'blocker',model:'blocker.model.json',bakedGI:'occluder',castShadow:true,renderLayers:2},
    {id:'prop',model:'prop.model.json',bakedGI:'dynamic',receiveShadow:true,transform:{translation:[0,.9,.05]}},
    {id:'legacy',model:'legacy.model.json'}];
  const settings={resolution:32,probes:{min:[-.65,.55,-.15],max:[.65,1.25,.3],dimensions:[3,3,3]}};
  const scene={format:'domiro.scene/1',instances:rows,bakedGI:settings,
    lights:[{id:'main',type:'directional',direction:[0,0,1],color:[1,1,1],intensity:1,shadows:true}]};
  wall([1,0,0]);const red=pack('red',scene);
  const moved=pack('moved',{...scene,instances:rows.map(row=>row.id==='prop'?{...row,transform:{translation:[0,-.9,.05]}}:row)});
  const noGI=pack('legacy',{...scene,bakedGI:undefined,instances:rows.map(({bakedGI:_,...row})=>row)});
  pack('bad-grid',{...scene,bakedGI:{...settings,probes:undefined}},project,/requires dynamic receivers and vice versa/);
  wall([0,0,1]);const blue=pack('blue',scene);
  wall([1,0,0]);const hidden=pack('hidden',{...scene,instances:rows.map(row=>row.id==='wall'?{...row,bakedGI:'occluder'}:row)});
  const unchanged=pack('red-repeat',scene);
  const hdr=pack('hdr',{...scene,lights:scene.lights.map(l=>({...l,intensity:32}))},
    {...project,cameras:project.cameras.map(c=>({...c,exposure:1/32}))});
  let combined:string[]=[];
  if(frontend && glslang){
    quad('mirror',[[-.3,-.26,0],[-.3,.26,0],[.3,.26,0],[.3,-.26,0]],[0,0,1],'mirror');
    put('mirror.material.json',{format:'domiro.material/1',shader:'mirror.gdshader'});
    writeFileSync(join(src,'mirror.gdshader'),`shader_type spatial;
render_mode cull_disabled, specular_occlusion_disabled;
void fragment(){ ALBEDO=vec3(.8); METALLIC=1.0; ROUGHNESS=0.0; }`);
    const atlas=Buffer.alloc(18+64*512*4);
    atlas[2]=2;atlas.writeUInt16LE(64,12);atlas.writeUInt16LE(512,14);atlas[16]=32;atlas[17]=0x28;
    for(let i=18;i<atlas.length;i+=4){atlas[i+1]=128;atlas[i+3]=129;}
    writeFileSync(join(src,'room.tga'),atlas);
    const mirror={id:'mirror',model:'mirror.model.json',transform:{translation:[-2,-.9,0]}};
    const reflect={reflectionProbes:[{id:'room',min:[-3,-2,-1],max:[3,2,1],radiance:'room.tga'}]};
    combined=[
      sealCombined('both',{...scene,instances:[...rows,mirror],environment:reflect}),
      sealCombined('gi-only-with-mirror',{...scene,instances:[...rows,mirror]}),
      sealCombined('probe-only',{...scene,bakedGI:undefined,instances:[...rows.map(({bakedGI:_,...row})=>row),mirror],environment:reflect}),
    ];
  }
  assert(readFileSync(join(red,'scene.render')).equals(readFileSync(join(unchanged,'scene.render'))),'bake is deterministic');
  rmSync(src,{recursive:true});
  const r=render(red), b=render(blue), n=render(noGI), h=render(hidden), m=render(moved);
  const r0=r(.28,-.15),r1=r(-.30,-.15),b0=b(.28,-.15),dyn=r(0,.9),outside=m(0,-.9);
  assert(r0[0]!>40 && r0[1]===0 && r0[2]===0 && r0[3]===255,`white shadowed UV2 receiver has no red bounce: ${r0}`);
  assert(r0[0]!>r1[0]!+4,`lightmap must encode spatial diffuse response: ${r0} vs ${r1}`);
  assert(Math.abs(b0[2]!-r0[0]!)<=2 && b0[0]===0 && b0[3]===255,`baking blue wall should rotate bounced radiance: ${b0}`);
  for(const sample of [n(.28,-.15),h(.28,-.15),outside])assert.deepEqual(sample,[0,0,0,255]);
  assert(dyn[0]!>30 && dyn[1]===0 && dyn[2]===0 && dyn[3]===255,`movable receiver lacks spatial irradiance: ${dyn}`);
  assert.deepEqual(r(-1.6,0),n(-1.6,0),'unrelated supplied UV2 lightmap stays unchanged');
  assert(r(-1.6,0)[1]!>110,'legacy map control must have visible green');
  assert.deepEqual(render(hdr)(.28,-.15),r0,'32x radiance with reciprocal exposure must not be clamped at bake or material read');
  if(combined.length){
    const [both,giOnly,probeOnly]=combined.map(p=>render(p));
    assert.deepEqual(both!(.28,-.15),r0);
    assert.deepEqual(giOnly!(.28,-.15),r0);
    assert.deepEqual(probeOnly!(.28,-.15),[0,0,0,255]);
    const glossy=both!(-2,-.9);
    assert(glossy[1]!>100 && glossy[0]===0 && glossy[2]===0,`specular probe control must reflect green: ${glossy}`);
    assert.deepEqual(glossy,probeOnly!(-2,-.9),'diffuse GI must not bleed into independently resolved specular radiance');
    assert.deepEqual(giOnly!(-2,-.9),[0,0,0,255],'without probe the metallic control must remain unlit');
    console.log(JSON.stringify({reflectionIndependent:glossy}));
  }
  render(red,'opengl',/baked diffuse GI requires Vulkan/);
  const giAssets=[...readFileSync(join(red,'scene.render'),'utf8').matchAll(/^gi_texture (.*)$/gm)].map(x=>x[1]!);
  assert(giAssets.length>=2 && giAssets.every(name=>readdirSync(red).includes(name)));
  if(probe) console.log(run([probe,join(red,'scene.render')]).trim());
  const texture=join(red,giAssets[0]!);const corrupt=readFileSync(texture);corrupt[21]^=1;writeFileSync(texture,corrupt);
  run([join(red,`domiro-player${ext}`),'--check-manifest',join(red,'app.manifest.json')],/baked GI TGA SHA-256 mismatch/);
  console.log(JSON.stringify({shadowedUV2:r0,farther:r1,blueWall:b0,hidden:h(.28,-.15),off:n(.28,-.15),dynamic:dyn,outside,legacy:r(-1.6,0)}));
} finally {rmSync(root,{recursive:true,force:true});}
