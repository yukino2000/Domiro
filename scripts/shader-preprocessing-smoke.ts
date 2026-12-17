// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import { fixtureBytes } from './fixture-bytes';
import {existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage, type CompiledScenePackage} from '../cli/app-pack';
import {createShaderInspector, createShaderPacker} from '../cli/render-shader';

const [player,godot,glslang,...backends]=process.argv.slice(2);
assert(player && godot && glslang && backends.length &&
  backends.every(x=>x==='vulkan'||x==='opengl'),
  'usage: bun scripts/shader-preprocessing-smoke.ts PLAYER GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const width=192,height=128;
const sha=(content: string|Uint8Array)=>createHash('sha256').update(content).digest('hex');
const written: string[]=[];
const output=mkdtempSync(join(os.tmpdir(),'domiro-shader-preprocessing-'));
const source = join(output,'author');
mkdirSync(source);
const put=(name: string,value: string|object)=> {
  const path=join(source,name);
  writeFileSync(path,typeof value==='string' ? value : fixtureBytes(value),{flag:'wx'});
  written.push(path);
};
const cleanSource=()=> { while(written.length) unlinkSync(written.pop()!); };
const seal=(dir: string,files: ReadonlyMap<string,string|Uint8Array>)=> {
  for (const [name,content] of files) {
    assert(!/\.(gdshaderinc|gdshader|shader)$/i.test(name),`release contains author source ${name}`);
    const target=join(dir,name);
    mkdirSync(dirname(target),{recursive:true});
    writeFileSync(target,content,{flag:'wx'});
  }
};
const stock=(dir: string,backend: string,tga: string)=> {
  const p=Bun.spawnSync([resolve(player),'--render-manifest',join(dir,'app.manifest.json'),
    '--backend','gpu','--gpu-backend',backend,'--output',tga],{timeout:60_000});
  return {exitCode:p.exitCode,stderr:p.stderr.toString(),stdout:p.stdout.toString()};
};
const deny=(dir: string,backend: string,label: string,reason: RegExp)=> {
  const tga=join(output,`${backend}-${label}.tga`);
  const p=stock(dir,backend,tga);
  assert(p.exitCode!==null && p.exitCode!==0,`${backend}: ${label} package unexpectedly admitted`);
  assert.match(p.stderr,reason);
  assert(!existsSync(tga) && !/^backend=/m.test(p.stderr),`${backend}: ${label} rejection reached frame output`);
};
type Rgba=readonly [number,number,number,number];
const sample=(frame: Buffer,x: number,y: number): Rgba=> {
  const row=frame[17]!&0x20 ? y : height-1-y;
  const column=frame[17]!&0x10 ? width-1-x : x;
  const index=18+frame[0]!+(row*width+column)*4;
  return [frame[index+2]!,frame[index+1]!,frame[index]!,frame[index+3]!];
};
const checkFrame=(frame: Buffer,backend: string,expected: Rgba)=> {
  assert.equal(frame[2],2); assert.equal(frame[16],32);
  assert.equal(frame.readUInt16LE(12),width); assert.equal(frame.readUInt16LE(14),height);
  assert.equal(sample(frame,96,64)[3],0,`${backend}: geometry control covers its gap`);
  for (const [suffix,x] of [['.shader',64],['.gdshader',128]] as const) {
    for (let dy=-2;dy<=2;++dy) for (let dx=-2;dx<=2;++dx)
      assert.deepEqual(sample(frame,x+dx,64+dy),expected,`${backend} ${suffix} condition/macro pixel`);
    console.log(`${backend} ${suffix}: RGBA ${sample(frame,x,64).join('/')}`);
  }
};
const programNames=(p: CompiledScenePackage)=> {
  const names=p.manifest.shaderPrograms?.programs;
  assert(names?.length,'expected actual compiled shader resources');
  for (const name of names) assert.equal(name,`shader-${sha(p.files.get(name)!)}.dsh`);
  return names;
};

try {
  put('domiro.project.json',{format:'domiro.project/1',
    application:{id:'domiro.conformance.shader-preprocessing',entryScene:'pp.scene.json'},
    display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
    cameras:[{id:'front',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:4}],
    viewports:[{id:'view',camera:'front'}]});
  const shader=`shader_type spatial;
render_mode unshaded, cull_disabled;
#define WITNESS_ROUTE 3
#include "res://pp-include.gdshaderinc"
#if WITNESS_ROUTE == 99
#include "res://../pp-outside-must-not-open.gdshaderinc"
#elif WITNESS_ROUTE == 3
void fragment() { ALBEDO = PP_RGB(PP_RED, PP_GREEN, 0.0); }
#else
#include "res://pp-missing-must-not-open.gdshaderinc"
#endif
`;
  put('pp-include.gdshaderinc',`#ifndef WITNESS_INCLUDED
#define WITNESS_INCLUDED
#include "pp-color.gdshaderinc"
#define PP_RGB(r,g,b) vec3(r,g,b)
#endif
`);
  const leaf='pp-color.gdshaderinc';
  const colorSource=(red: string,green: string)=>`#if WITNESS_ROUTE == 3
#define PP_RED ${red}
#define PP_GREEN ${green}
#else
#include "pp-inactive-nested-must-not-open.gdshaderinc"
#endif
`;
  put(leaf,colorSource('1.0','0.0'));
  assert(!existsSync(join(source,'pp-missing-must-not-open.gdshaderinc')) &&
    !existsSync(join(source,'pp-inactive-nested-must-not-open.gdshaderinc')),'inactive missing fixtures already exist');
  const instances=[];
  for (const [extension,x] of [['shader',-1],['gdshader',1]] as const) {
    const base=`pp-${extension}`;
    put(`pp-color.${extension}`,shader);
    put(`${base}.material.json`,{format:'domiro.material/1',shader:`pp-color.${extension}`});
    const vertices=[[-.55,-.45,0],[.55,-.45,0],[.55,.45,0],[-.55,.45,0]]
      .map((position,i)=>({id:`v${i}`,position}));
    put(`${base}.mesh`,{format:'domiro.mesh/1',vertices,faces:[[0,1,2],[0,2,3]].map((ids,i)=>({
      id:`t${i}`,material:`${base}.material.json`,
      corners:ids.map(j=>({vertex:vertices[j]!.id,uv:[0,0],normal:[0,0,1]})),
    }))});
    put(`${base}.model.json`,{format:'domiro.model/1',meshes:[`${base}.mesh`]});
    instances.push({id:extension,model:`${base}.model.json`,transform:{translation:[x,0,0]}});
  }
  put('pp.scene.json',{format:'domiro.scene/1',instances});
  const before=compileScenePackage(source,{shaderTools});
  const inspect=createShaderInspector(source,shaderTools), pack=createShaderPacker(source,shaderTools);
  const entry='pp-color.shader';
  const inspectEntry=()=>inspect({path:entry,absolute:join(source,entry)},'spatial');
  const stale=inspectEntry();
  const firstCached=pack(stale,'spatial');
  writeFileSync(join(source,leaf),colorSource('0.0','1.0'));
  assert.throws(()=>pack(stale,'spatial'),/active includes changed after inspection/);
  const refreshed=pack(inspectEntry(),'spatial');
  assert.notEqual(refreshed.path,firstCached.path,'reinspection reused the stale include cache');
  const after=compileScenePackage(source,{shaderTools});
  const firstPrograms=programNames(before), secondPrograms=programNames(after);
  assert(firstPrograms.includes(firstCached.path) && secondPrograms.includes(refreshed.path),
    'reinspection and normal scene compilation disagree on authenticated shader identity');
  assert(secondPrograms.every(name=>!firstPrograms.includes(name)), 'changing only the nested include did not replace every dependent shader');
  const firstDigest=sha(before.files.get('app.manifest.json')!),secondDigest=sha(after.files.get('app.manifest.json')!);
  assert.notEqual(firstDigest,secondDigest,'nested include edit did not change the package manifest digest');
  const first=join(output,'first'), second=join(output,'second'), tampered=join(output,'tampered');
  seal(first,before.files); seal(second,after.files); seal(tampered,after.files);
  const programPath=join(tampered,secondPrograms[0]!);
  const program=readFileSync(programPath);
  assert(program.length>32);
  program[32]=program[32]!^1;
  writeFileSync(programPath,program);
  cleanSource();
  for (const backend of backends) {
    deny(tampered,backend,'altered-program',/shader program SHA-256 mismatch/);
    for (const [label,dir,digest,expected] of [
      ['before',first,firstDigest,[255,0,0,255]],['after',second,secondDigest,[0,255,0,255]],
    ] as const) {
      const tga=join(output,`${backend}-${label}.tga`);
      const p=stock(dir,backend,tga);
      assert.equal(p.exitCode,0,`${p.stdout}\n${p.stderr}`);
      assert.match(p.stderr,new RegExp(`^backend=${backend}$`,'m'));
      assert.match(p.stderr,/^known_software=no$/m);
      assert.match(p.stderr,/^fallback_reason=$/m);
      console.log(`${label} ${digest}\n${p.stderr.trim()}`);
      checkFrame(readFileSync(tga),backend,expected);
    }
    console.log(`${backend}: mutated program rejected before drawing`);
  }
} finally {
  cleanSource();
  if (process.env.DOMIRO_SHADER_PREPROCESSING_KEEP_PACK==='1') console.error(`preserved fixture: ${output}`);
  else rmSync(output,{recursive:true,force:true});
}
