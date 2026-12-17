// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,unlinkSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

if (process.argv[2]==='--sealed') {
  const [packages,binary,witness,...gpu]=process.argv.slice(3);
  assert(packages && binary && witness && gpu.length && gpu.every(x=>x==='vulkan'||x==='opengl'),
    'usage: bun scripts/spatial-occlusion-smoke.ts --sealed PACKAGES PLAYER PROBE BACKEND...');
  replay(resolve(packages),gpu,binary,witness);
  process.exit(0);
}
const [player,probe,godot,glslang,...backends]=process.argv.slice(2);
assert(player && probe && godot && glslang && backends.length &&
  backends.every(x=>x==='vulkan'||x==='opengl'),
  'usage: bun scripts/spatial-occlusion-smoke.ts PLAYER PROBE GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const out=mkdtempSync(join(os.tmpdir(),'domiro-spatial-occlusion-'));
const source = join(out,'author');
mkdirSync(source);
const authored:string[]=[];
const encode=(value:string|object)=>typeof value==='string'?value:fixtureBytes(value);
function put(name:string,value:string|object){const p=join(source,name);writeFileSync(p,encode(value),{flag:'wx'});authored.push(p);}
function change(name:string,value:string|object){const p=join(source,name);assert(authored.includes(p));writeFileSync(p,encode(value));}
function cleanup(){while(authored.length)unlinkSync(authored.pop()!);}
const base='shader_type spatial; render_mode unshaded,cull_disabled';
const fragment=(rgb:string,alpha?:string)=>`void fragment(){ ALBEDO=vec3(${rgb}); ${alpha===undefined?'':`ALPHA=${alpha};`} }`;
const standard=(rgb:string,alpha?:string)=>`${base}; ${fragment(rgb,alpha)}`;
function quad(name:string,text:string,w:number,h:number,translation:number[],opts:{bits?:true; suffix?:'shader'|'gdshader'; layer?:number; slope?:[number,number]}={}) {
  const p=`occ3-${name}`,shader=`${p}.${opts.suffix??'gdshader'}`;
  put(shader,text);
  put(`${p}.material.json`,{format:'domiro.material/1',shader,...(opts.bits?{stencilBits:true}:{})});
  const z=opts.slope??[0,0], pos=[[-w,-h,z[0]],[w,-h,z[1]],[w,h,z[1]],[-w,h,z[0]]],uv=[[0,0],[1,0],[1,1],[0,1]];
  put(`${p}.mesh`,{format:'domiro.mesh/1',vertices:pos.map((position,i)=>({id:`v${i}`,position})),
    faces:[[0,1,2],[0,2,3]].map((row,i)=>({id:`f${i}`,material:`${p}.material.json`,
      corners:row.map((j)=>({vertex:`v${j}`,normal:[0,0,1],uv:uv[j]}))}))});
  put(`${p}.model.json`,{format:'domiro.model/1',meshes:[`${p}.mesh`]});
  return {id:name,model:`${p}.model.json`,renderLayers:opts.layer??1,transform:{translation}};
}
const project={format:'domiro.project/1',application:{id:'domiro.conformance.occlusion',entryScene:'occ3.scene.json'},
  display:{surfaces:[{id:'main',viewport:'front',layer:'regular',extent:{mode:'fixed',unit:'dip',width:200,height:120}}]},
  cameras:[{id:'main',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:4,cullMask:7}],
  viewports:[{id:'front',camera:'main'}]};
const scene=(instances:object[])=>({format:'domiro.scene/1',instances});
function pack(name:string,instances:object[],profiles:readonly string[]=[]){
  change('occ3.scene.json',scene(instances));
  const result=compileScenePackage(source,{shaderTools}), dir=join(out,name);
  const wire=Buffer.from(result.files.get('scene.render')!).toString();
  assert.deepEqual([...wire.matchAll(/ OCCLUSION (\w+)/g)].map(m=>m[1]).sort(),[...profiles].sort());
  for(const [leaf,bytes] of result.files){assert(!/\.(gdshader|shader|gdshaderinc)$/.test(leaf));const dest=join(dir,leaf);mkdirSync(dirname(dest),{recursive:true});writeFileSync(dest,bytes);}
}
function replay(dir:string,onBackends:string[],player:string,probe:string) {
  const output=mkdtempSync(join(os.tmpdir(),'domiro-occlusion-replay-'));
  try {
    for(const backend of onBackends)for(const name of ['markers','wall','intersection','unmasked','prepass','gauze']){
      const manifest=join(dir,name,'app.manifest.json');
      const tga=join(output,`${backend}-${name}.tga`),proof=join(output,`${backend}-${name}-probe.tga`);
      const args=[resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',tga];
      const stock=Bun.spawnSync(args,{timeout:60_000});
      assert.equal(stock.exitCode,0,`${backend}/${name}: ${stock.stdout}\n${stock.stderr}`);
      assert.match(stock.stderr.toString(),new RegExp(`^backend=${backend}$`,'m'));
      assert.match(stock.stderr.toString(),/^known_software=no$/m);assert.match(stock.stderr.toString(),/^fallback_reason=$/m);
      const result=Bun.spawnSync([resolve(probe),manifest,backend,name,proof],{timeout:60_000});
      assert.equal(result.exitCode,0,`${backend}/${name}: ${result.stdout}\n${result.stderr}`);
      assert.deepEqual(readFileSync(tga),readFileSync(proof));
      console.log(`${backend}/${result.stdout.toString().trim()}; stock and retained match`);
    }
  } finally {rmSync(output,{recursive:true,force:true});}
}
try {
  put('domiro.project.json',project);put('occ3.scene.json',{});
  const wall=quad('wall',standard('.5'),1.45,.26,[0,0,1]);
  const inverse=quad('inverse',`${base},depth_test_inverted; ${fragment('1,0,0','1.0')}`,.42,.79,[-.8,0,0],{suffix:'shader'});
  const writer=quad('hidden-writer',`${base}; stencil_mode write_depth_fail, 201; ${fragment('1,1,1','0.0')}`,.42,.79,[.8,0,0]);
  const hidden=quad('hidden-reader',`${base},depth_test_disabled; stencil_mode read, compare_equal, 201; ${fragment('0,1,0','1.0')}`,.42,.79,[.8,0,0]);
  const records=[pack('markers',[wall,inverse,writer,hidden],['depth_fail','inverted','occluded_read']),pack('wall',[wall])];
  const back=quad('blue',standard('0,0,1'),3.3,1.98,[0,0,-3]);
  const mask=(name:string,bit:number,center:number,layer:number,suffix:'shader'|'gdshader')=>quad(name,`${base}; stencil_mode write, ${bit};
    uniform float shift_x=0.0; void vertex(){ VERTEX.x+=shift_x; } ${fragment('0','0.0')}`,.8,.62,[center,0,0],{bits:true,layer,suffix});
  const a=mask('mask-a',1,-.6,2,'shader'), b=mask('mask-b',2,.6,4,'gdshader');
  const fish=quad('fish',`${base}; stencil_mode read, compare_equal, 3; ${fragment('1,0,0','1.0')}`,1.5,.62,[0,0,.5],{bits:true});
  const fishPlain=quad('unmasked-fish',standard('1,0,0','1.0'),1.5,.62,[0,0,.5]);
  records.push(pack('intersection',[back,fish,a,b],['bits','bits','bits']),pack('unmasked',[back,fishPlain]));
  change('occ3.scene.json',scene([back,fish,a]));
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/no matching authored writer/);
  const black=quad('black',standard('0'),3.3,1.98,[0,0,-3]);
  const body=fragment('1,0,0','UV.x > 0.2 ? 1.0 : 0.5');
  const prepass=quad('shell',`${base},depth_prepass_alpha; ${body}`,2,.8,[0,0,0],{suffix:'shader'});
  const ordinary=quad('shell-off',`${base}; ${body}`,2,.8,[0,0,0]);
  const gauze=quad('gauze',standard('0,0,1','0.5'),2,.8,[0,0,0],{slope:[-2,4]});
  records.push(pack('prepass',[black,prepass,gauze],['alpha_prepass']),pack('gauze',[black,ordinary,gauze]));
  change('occ3.scene.json',scene([black,prepass,gauze]));
  change('domiro.project.json',{...project,rendering:{temporalAA:true}});
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/depth_prepass_alpha.*temporalAA/i);
  cleanup();
  if (process.env.DOMIRO_OCCLUSION_PACK_ONLY!=='1') replay(out,backends,player,probe);
} finally {
  cleanup();
  if(process.env.DOMIRO_KEEP_OCCLUSION==='1' || process.env.DOMIRO_OCCLUSION_PACK_ONLY==='1') console.log(`Retained ${out}`);
  else rmSync(out,{recursive:true,force:true});
}
