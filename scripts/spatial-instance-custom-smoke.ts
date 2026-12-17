// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,realpathSync,rmSync,unlinkSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player,probe,godot,glslang,...backends]=process.argv.slice(2);
assert(player && probe && godot && glslang && backends.length &&
  backends.every(x=>x==='vulkan'||x==='opengl'),
'usage: bun scripts/spatial-instance-custom-smoke.ts PLAYER|- PROBE|- GODOT_DIR GLSLANG_DIR BACKEND...');
const sealed=process.env.DOMIRO_INSTANCE_CUSTOM_SEALED;
const out=sealed?realpathSync.native(sealed):mkdtempSync(join(os.tmpdir(),'domiro-spatial-instance-custom-'));
const source = sealed ? '' : join(out,'author');
if (!sealed) mkdirSync(source);
const suffixes=['shader','gdshader','control'];
const own:string[]=[];
const text=(value:object|string)=>typeof value==='string'?value:fixtureBytes(value);
const put=(name:string,value:object|string)=>{
  const path=join(source,name); writeFileSync(path,text(value),{flag:'wx'}); own.push(path);
};
const rewrite=(name:string,value:object|string)=>writeFileSync(join(source,name),text(value));
const cleanup=()=>{while(own.length)unlinkSync(own.pop()!);};
const width=240,height=160;
const camera=(id:string,x:number)=>({id,projection:'orthographic',eye:[x,0,5],target:[x,0,0],up:[0,1,0],orthoHeight:4});
const marker={format:'domiro.project/1',application:{id:'domiro.conformance.instance-custom',entryScene:'sic.scene.json'},
  display:{surfaces:['main','alternate'].map(id=>({id,viewport:id,layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}))},
  cameras:[camera('front',0),camera('offset',.75)],viewports:[{id:'main',camera:'front'},{id:'alternate',camera:'offset'}],
  deformation:[{instance:'left',rig:'sic.rig.json',skins:[{mesh:'sic.mesh',skin:'sic.skin.json'}],clips:{rise:'sic.clip.json'}}]};
const copies=[{id:'left',instanceCustom:[.25,.5,.15,-.25]}, {id:'right',instanceCustom:[.5,.25,-.15,.25]}, {id:'neutral'}]
  .map((o,i)=>({...o,model:'sic.model.json',transform:{translation:[1.5*(i-1),-.7,0]}}));
const scene={format:'domiro.scene/1',instances:copies};
const shader=`shader_type spatial;
render_mode unshaded, cull_disabled;
uniform float bias = 0.125;
void vertex() {
  VERTEX.x += INSTANCE_CUSTOM.z;
  COLOR = vec4(fract(INSTANCE_CUSTOM.x + TIME*0.125) + bias, CUSTOM0.x, INSTANCE_CUSTOM.y+INSTANCE_CUSTOM.w, 1.0);
}
void fragment() { ALBEDO = COLOR.rgb; }
`;
const material=(shader:string)=>({format:'domiro.material/1',shader});
const identity=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
const spawn=(binary:string,...args:string[])=>Bun.spawnSync([resolve(binary),...args],{timeout:60_000});
function prepare() {

  put('domiro.project.json',marker);
  put('sic.scene.json',scene);
  put('sic.model.json',{format:'domiro.model/1',meshes:['sic.mesh']});
  put('sic.mesh',{format:'domiro.mesh/1',vertices:[[-.48,-.4],[.48,-.4],[.48,.4],[-.48,.4]].map(([x,y],i)=>
    ({id:`v${i}`,position:[x,y,0],custom0:[.25,0,0,0],weights:{root:1}})),
    faces:[[0,1,2],[0,2,3]].map((face,i)=>({id:`f${i}`,material:'sic.material.json',
      corners:face.map(n=>({vertex:`v${n}`,normal:[0,0,1],uv:[0,0]}))}))});
  put('sic.rig.json',{format:'domiro.rig/1',id:'sic',joints:[{id:'root',parent:null}]});
  put('sic.skin.json',{format:'domiro.skin/1',mesh:'sic.mesh',rig:'sic',modelFromRig:identity,inverseBind:{root:identity}});
  put('sic.clip.json',{format:'domiro.clip/1',rig:'sic',duration:1,
    tracks:[{joint:'root',translation:[{time:0,value:[0,0,0]},{time:1,value:[0,1,0]}]}]});
  put('sic.shader',shader); put('sic.gdshader',shader);
  put('sic-control.gdshader',shader.replaceAll(/INSTANCE_CUSTOM\.[xyzw]/g,'0.0'));
  put('sic.material.json',material('sic.shader'));
  const pack=()=>compileScenePackage(source,{shaderTools:{godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)}});
  for (const suffix of suffixes) {
    rewrite('sic.material.json',material(suffix==='control'?'sic-control.gdshader':`sic.${suffix}`));
    const {files}=pack();
    const folder=join(out,suffix); mkdirSync(folder);
    for (const [name,bytes] of files) {
      assert(!/\.(?:shader|gdshader|gdshaderinc)$/i.test(name),`source leaked into ${name}`);
      const path=join(folder,name); mkdirSync(dirname(path),{recursive:true}); writeFileSync(path,bytes,{flag:'wx'});
    }
    const wire=readFileSync(join(folder,'scene.render'),'utf8');
    assert.equal(wire.match(/ INSTANCE_CUSTOM(?: |$)/gm)?.length??0,suffix==='control'?0:3);
  }
  for (const [bad,diagnostic] of [[[.2,0,0],/instanceCustom.*4 finite numbers/],[[0,0,1e40,0],/instanceCustom.*binary32/],
      [[0,0,1e-80,0],/instanceCustom.*binary32/]] as const) {
    rewrite('sic.scene.json',{...scene,instances:[{...copies[0],instanceCustom:bad},...copies.slice(1)]});
    assert.throws(pack,diagnostic);
  }
  cleanup();
}

try {
  if (!sealed) prepare();
  const packed=suffixes.map(suffix=>{
    const folder=join(out,suffix), wire=readFileSync(join(folder,'scene.render'),'utf8');
    return {folder,suffix,wire};
  });
  for (const backend of backends) for (const {folder,suffix,wire} of packed) {
    const manifest=join(folder,'app.manifest.json');
    const control=suffix==='control';
    if (player!=='-') for (const [surface,shift] of [['main',0],['alternate',30]] as const) {
      const image=join(folder,`${backend}-${surface}.tga`);
      const args=['--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--surface',surface,'--output',image];
      const run=()=>spawn(player,...args);
      if (surface==='main' && !control) {
        const scenePath=join(folder,'scene.render');
        writeFileSync(scenePath,wire.replace(/ INSTANCE_CUSTOM 0\.25 /,' INSTANCE_CUSTOM 0.125 '));
        try {
          const changed=run();
          assert.notEqual(changed.exitCode,0); assert.match(changed.stderr.toString(),/shader scene SHA-256 mismatch/);
        } finally {writeFileSync(scenePath,wire);}
      }
      const result=run(), stderr=result.stderr.toString();
      assert.equal(result.exitCode,0,`${result.stdout}\n${stderr}`);
      assert.match(stderr,new RegExp(`^backend=${backend}$`,'m'));
      assert.match(stderr,/^known_software=no$/m); assert.match(stderr,/^fallback_reason=$/m);
      const frame=readFileSync(image);
      const samples=verify(frame,shift,control);
      console.log(`${backend}/${stderr.match(/^renderer=(.*)$/m)?.[1]} ${suffix} ${surface}: ${samples}`);
    }
    if (probe!=='-' && !control) {
      const result=spawn(probe,manifest,backend);
      assert.equal(result.exitCode,0,`${result.stdout}\n${result.stderr}`);
      console.log(result.stdout.toString().trim());
    }
  }
} finally {
  cleanup();
  if (!sealed && process.env.DOMIRO_KEEP_INSTANCE_CUSTOM==='1') console.log(`Retained ${out}`);
  else if (!sealed) rmSync(out,{recursive:true,force:true});
}

function verify(frame:Buffer,shift:number,control:boolean) {
  assert.equal(frame[2],2); assert.equal(frame[16],32); assert(frame[17]!&32);
  assert.equal(frame.readUInt16LE(12),width); assert.equal(frame.readUInt16LE(14),height);
  const srgb=(n:number)=>Math.round(255*(n<=.0031308?12.92*n:1.055*n**(1/2.4)-.055));
  return (control?[[60,.125,0],[120,.125,0],[180,.125,0]]:[[66,.375,.25],[114,.625,.5],[180,.125,0]])
    .map(([x,r,b])=>{
      const at=18+frame[0]!+4*(118*width+x!-shift);
      const actual=[frame[at+2]!,frame[at+1]!,frame[at]!,frame[at+3]!];
      const expected=[srgb(r!),srgb(.25),srgb(b!),255];
      assert(actual.every((n,i)=>Math.abs(n-expected[i]!)<=1),`pixel ${x!-shift},118: ${actual} vs ${expected}`);
      return actual.join('/');
    }).join(' ');
}
