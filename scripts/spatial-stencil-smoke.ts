// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,unlinkSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player,probe,godot,glslang,...backends]=process.argv.slice(2);
assert(player && probe && godot && glslang && backends.length &&
  backends.every(x => x==='vulkan' || x==='opengl'),
  'usage: bun scripts/spatial-stencil-smoke.ts PLAYER PROBE GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const width=180,height=120;
const out=mkdtempSync(join(os.tmpdir(),'domiro-spatial-stencil-'));
const source = join(out,'author');
mkdirSync(source);
const files:string[]=[];
const put=(name:string,value:object|string)=>{
  const path=join(source,name);
  writeFileSync(path,typeof value==='string'?value:fixtureBytes(value),{flag:'wx'});
  files.push(path);
};
const cleanup=()=>{while(files.length) unlinkSync(files.pop()!);};
const base='shader_type spatial; render_mode unshaded,cull_disabled;';
function mesh(name:string,text:string,extension:string,points:number[][],faces:number[][],translation:number[],layer=1) {
  const prefix=`stencil-${name}`;
  put(`${prefix}.${extension}`,text);
  put(`${prefix}.material.json`,{format:'domiro.material/1',shader:`${prefix}.${extension}`});
  put(`${prefix}.model.json`,{format:'domiro.model/1',meshes:[`${prefix}.mesh`]});
  put(`${prefix}.mesh`,{format:'domiro.mesh/1',vertices:points.map((position,i)=>({id:`v${i}`,position})),
    faces:faces.map((corners,i)=>({id:`f${i}`,material:`${prefix}.material.json`,
      corners:corners.map(v=>({vertex:`v${v}`,normal:[0,0,1],uv:[0,0]}))}))});
  return {id:name,model:`${prefix}.model.json`,renderLayers:layer,transform:{translation}};
}
const rect=(name:string,text:string,x:number,y:number,location:number[],extension='gdshader')=>
  mesh(name,text,extension,[[-x,-y,0],[x,-y,0],[x,y,0],[-x,y,0]],[[0,1,2],[0,2,3]],location);
const solid=(rgb:string)=>`${base} void fragment(){ALBEDO=vec3(${rgb});}`;
const emit=(dir:string,packed:ReturnType<typeof compileScenePackage>)=>{
  for (const [name,bytes] of packed.files) {
    assert(!/\.(gdshader|shader|gdshaderinc)$/.test(name));
    const dst=join(dir,name); mkdirSync(dirname(dst),{recursive:true}); writeFileSync(dst,bytes,{flag:'wx'});
  }
};
try {
  const marker={format:'domiro.project/1',application:{id:'domiro.conformance.spatial-stencil',entryScene:'stencil.scene.json'},
    display:{surfaces:[{id:'main',viewport:'front',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
    cameras:[{id:'main',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:4,cullMask:3}],
    viewports:[{id:'front',camera:'main'}]};
  put('domiro.project.json',marker);
  const background=rect('background',solid('0,0,1'),2.99,1.99,[0,0,-1]);
  const independent=rect('independent',solid('0,1,0'),.22,.28,[2.38,0,.45]);
  const blocker=rect('blocker',solid('0,1,1'),.11,.08,[-1.25,.2167,.5]);
  const fish=rect('fish',`${base} stencil_mode read, compare_equal, 201; void fragment(){ALBEDO=vec3(1,0,0); ALPHA=1.0;}`,
    2.3,.42,[0,0,1]);
  const star:number[][]=[[0,0,0]];
  for (let i=0;i<10;++i) {
    const angle=Math.PI/2+Math.PI*i/5, radius=i%2?.33:.72;
    star.push([Math.cos(angle)*radius,Math.sin(angle)*radius,0]);
  }
  const writer=mesh('star',`${base} stencil_mode write, 201;
    uniform float shift=0.0; void vertex(){VERTEX.x+=shift;}
    void fragment(){ALBEDO=vec3(1,1,0); ALPHA=0.0;}`,'shader',star,
    Array.from({length:10},(_,i)=>[0,i+1,(i+1)%10+1]),[-1.25,0,0],2);
  const ordinary=[background,independent,blocker];
  const scene={format:'domiro.scene/1',instances:[...ordinary,fish,writer]};
  put('stencil.scene.json',scene);
  const stencilDir=join(out,'stencil'), baselineDir=join(out,'baseline');
  emit(stencilDir,compileScenePackage(source,{shaderTools}));
  writeFileSync(join(source,'domiro.project.json'),JSON.stringify({...marker,rendering:{directionalShadows:true}}));
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/stencil.*directional|stencil.*shadow/i);
  writeFileSync(join(source,'domiro.project.json'),JSON.stringify(marker));
  writeFileSync(join(source,'stencil.scene.json'),JSON.stringify({...scene,instances:ordinary}));
  emit(baselineDir,compileScenePackage(source,{shaderTools}));
  cleanup();
  const sample=(bytes:Buffer,x:number,y:number)=>{
    const i=18+bytes[0]!+4*(y*width+x);
    return [bytes[i+2],bytes[i+1],bytes[i],bytes[i+3]];
  };
  for (const backend of backends) {
    const run=(dir:string,name:string)=>{
      const destination=join(out,`${backend}-${name}.tga`);
      const child=Bun.spawnSync([resolve(player),'--render-manifest',join(dir,'app.manifest.json'),'--backend','gpu',
        '--gpu-backend',backend,'--output',destination],{timeout:60_000});
      assert.equal(child.exitCode,0,`${child.stdout}\n${child.stderr}`);
      const status=child.stderr.toString();
      assert.match(status,new RegExp(`^backend=${backend}$`,'m'));
      assert.match(status,/^known_software=no$/m); assert.match(status,/^fallback_reason=$/m);
      const bytes=readFileSync(destination);
      assert.equal(bytes.readUInt16LE(12),width); assert.equal(bytes.readUInt16LE(14),height);
      assert.equal(bytes[16],32); assert(bytes[17]!&32);
      return bytes;
    };
    const first=run(stencilDir,'stencil'), baseline=run(baselineDir,'baseline');
    assert.deepEqual(sample(first,52,60),[255,0,0,255]);
    assert.deepEqual(sample(baseline,52,60),[0,0,255,255]);
    assert.deepEqual(sample(first,127,60),[0,0,255,255]);
    assert.deepEqual(sample(first,161,60),[0,255,0,255]);
    assert.deepEqual(sample(first,52,53),[0,255,255,255]);
    for (const [x,y] of [[127,60],[161,60],[52,53],[7,10],[110,60]] as const)
      assert.deepEqual(sample(first,x,y),sample(baseline,x,y));
    const retained=join(out,`${backend}-retained.tga`);
    const proof=Bun.spawnSync([resolve(probe),join(stencilDir,'app.manifest.json'),backend,retained],{timeout:60_000});
    assert.equal(proof.exitCode,0,`${proof.stdout}\n${proof.stderr}`);
    assert.deepEqual(readFileSync(retained),first);
    console.log(`${backend}: ${proof.stdout.toString().trim()}; source-free stock is byte-identical to retained start, no fallback`);
  }
} finally {
  cleanup();
  if (process.env.DOMIRO_KEEP_SPATIAL_STENCIL==='1') console.log(`Retained ${out}`);
  else rmSync(out,{recursive:true,force:true});
}
