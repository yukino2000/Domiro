// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player, godot, glslang, ...backends] = process.argv.slice(2);
assert(player && godot && glslang && backends.length &&
  backends.every(x => x === 'vulkan' || x === 'opengl'),
  'usage: bun scripts/spatial-bindings-smoke.ts PLAYER GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools = {godotDirectory:resolve(godot), glslangDirectory:resolve(glslang)};
const width=241, height=201, pixelsPerWorld=50;
const marker = {format:'domiro.project/1', application:{id:'domiro.conformance.spatial-bindings',entryScene:'sb.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
  cameras:[{id:'front',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],
    orthoHeight:height/pixelsPerWorld,cullMask:2147483649}],viewports:[{id:'view',camera:'front'}]};

const fragment = `shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
  vec3 origin = MODEL_MATRIX[3].xyz;
  bool proper = abs(NODE_POSITION_WORLD.x-origin.x)<0.0001 &&
    abs(NODE_POSITION_VIEW.z+6.0)<0.0001 && abs(CAMERA_POSITION_WORLD.z-6.0)<0.0001 &&
    CAMERA_DIRECTION_WORLD.z>0.999 && abs(MODEL_NORMAL_MATRIX[0].x-0.8)<0.0001 &&
    CAMERA_VISIBLE_LAYERS == 0x80000001u && TIME==0.0 && !OUTPUT_IS_SRGB && !IS_MULTIVIEW &&
    CLIP_SPACE_FAR==0.0 && VIEW_INDEX==VIEW_MONO_LEFT && VIEW_RIGHT==1 && length(EYE_OFFSET)==0.0 &&
    all(equal(VIEWPORT_SIZE,vec2(241.0,201.0))) &&
    length(FRAGCOORD.xy-SCREEN_UV*VIEWPORT_SIZE)<0.001 && FRAGCOORD.z>0.0 && FRAGCOORD.w==1.0;
  ALBEDO = proper ? vec3(SCREEN_UV, 0.5+origin.x*0.2) : vec3(1.0,0.0,1.0);
}`;
const relocated = `shader_type spatial;
render_mode unshaded, cull_disabled;
void vertex() {
  MODELVIEW_MATRIX[3].x += 0.8 - TIME * 1.2;
  PROJECTION_MATRIX[3].x += 0.4;
  MODELVIEW_NORMAL_MATRIX[2] = vec3(0.0,1.0,0.0);
  if (MAIN_CAM_INV_VIEW_MATRIX[3].z != CAMERA_POSITION_WORLD.z || VIEWPORT_SIZE.x != 241.0)
    VERTEX.y += 100.0;
}
void fragment() { ALBEDO = vec3(abs(NORMAL.x), abs(NORMAL.y), abs(NORMAL.z)); }`;
const backFace = `shader_type spatial;
render_mode unshaded, cull_front;
void fragment() { ALBEDO = vec3(0.0, (!FRONT_FACING && NORMAL.z < -0.999) ? 1.0 : 0.0, 1.0); }`;

const out=mkdtempSync(join(os.tmpdir(),'domiro-spatial-bindings-'));
const source = join(out,'author');
mkdirSync(source);
const written: string[]=[];
const put=(name:string,value:object|string) => {
  const path=join(source,name);
  writeFileSync(path,typeof value==='string'?value:fixtureBytes(value),{flag:'wx'});
  written.push(path);
};
const cleanup=()=>{while(written.length) unlinkSync(written.pop()!);};
const transfer=(n:number)=>Math.round(255*(n<=.0031308?12.92*n:1.055*n**(1/2.4)-.055));
function patch(name:string,shader:string,translation:number[], reversed=false, scale?: number[]) {
  put(`sb-${name}.material.json`,{format:'domiro.material/1',shader});
  put(`sb-${name}.model.json`,{format:'domiro.model/1',meshes:[`sb-${name}.mesh`]});
  const p=[[-.38,-.38,0],[.38,-.38,0],[.38,.38,0],[-.38,.38,0]];
  put(`sb-${name}.mesh`,{format:'domiro.mesh/1',vertices:p.map((position,i)=>({id:`v${i}`,position})),
    faces:[reversed?[2,1,0]:[0,1,2],reversed?[3,2,0]:[0,2,3]].map((corners,i)=>({id:`f${i}`,
      material:`sb-${name}.material.json`,corners:corners.map(v=>({vertex:`v${v}`,uv:[0,0],normal:[0,0,1]}))}))});
  return {id:name,model:`sb-${name}.model.json`,transform:{translation,...(scale?{scale}:{})}};
}
try {
  put('domiro.project.json',marker);
  put('sb-probe.shader',fragment); put('sb-probe.gdshader',fragment);
  put('sb-relocated.gdshader',relocated); put('sb-back.shader',backFace);
  const instances=[patch('left','sb-probe.shader',[-1.3,1,0],false,[1.25,1,1]),
    patch('right','sb-probe.gdshader',[1.3,1,0],false,[1.25,1,1]),
    patch('matrix','sb-relocated.gdshader',[-1.3,-1,0]),patch('back','sb-back.shader',[1.4,-1,0])];
  put('sb.scene.json',{format:'domiro.scene/1',instances});
  const {files}=compileScenePackage(source,{shaderTools});
  writeFileSync(join(source,'domiro.project.json'),JSON.stringify({...marker,rendering:{directionalShadows:true}}));
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/matrix overrides.*directionalShadows/);
  for (const [name,bytes] of files) {
    assert(!/\.(?:gdshaderinc|gdshader|shader)$/.test(name));
    const path=join(out,name); mkdirSync(dirname(path),{recursive:true}); writeFileSync(path,bytes,{flag:'wx'});
  }
  cleanup();
  for (const backend of backends) {
    const tga=join(out,`${backend}.tga`);
    const p=Bun.spawnSync([resolve(player),'--render-manifest',join(out,'app.manifest.json'),'--backend','gpu',
      '--gpu-backend',backend,'--output',tga],{timeout:60_000});
    const stderr=p.stderr.toString();
    assert.equal(p.exitCode,0,`${p.stdout}\n${stderr}`);
    assert.match(stderr,new RegExp(`^backend=${backend}$`,'m'));
    assert.match(stderr,/^known_software=no$/m); assert.match(stderr,/^fallback_reason=$/m);
    const frame=readFileSync(tga);
    assert.equal(frame.readUInt16LE(12),width); assert.equal(frame.readUInt16LE(14),height);
    assert.equal(frame[16],32); assert(frame[17]!&32);
    const sample=(x:number,y:number)=>{
      const i=18+frame[0]!+4*(y*width+x);
      return [frame[i+2]!,frame[i+1]!,frame[i]!,frame[i+3]!];
    };
    const checks=[[55,49,.24],[185,52,.76]].map(([x,y,b])=>({x,y,rgba:[transfer((x+.5)/width),transfer((y+.5)/height),transfer(b),255]}));
    checks.push({x:143,y:150,rgba:[0,255,0,255]},{x:55,y:150,rgba:[0,0,0,0]},
      {x:96,y:150,rgba:[0,0,0,0]},{x:189,y:150,rgba:[0,255,255,255]});
    for (const {x,y,rgba} of checks) {
      const actual=sample(x,y);
      assert(actual.every((n,i)=>Math.abs(n-rgba[i]!)<=1),`${backend} ${x},${y}: expected ${rgba}; got ${actual}`);
    }
    const probe=process.env.DOMIRO_SPATIAL_BINDINGS_PROBE;
    if (probe) {
      const expected=join(out,`${backend}-probe.tga`);
      const retained=Bun.spawnSync([resolve(probe),join(out,'app.manifest.json'),backend,expected],{timeout:60_000});
      assert.equal(retained.exitCode,0,`${retained.stdout}\n${retained.stderr}`);
      assert.deepEqual(readFileSync(expected),frame,'stock and retained initial frames must match');
      console.log(retained.stdout.toString().trim());
    }
    console.log(`${backend}: ${JSON.stringify(checks.map(({x,y})=>sample(x,y)))}; source-free, hardware, no fallback`);
  }
} finally {
  cleanup();
  if (process.env.DOMIRO_KEEP_SPATIAL_BINDINGS==='1') console.log(`Retained ${out}`);
  else rmSync(out,{recursive:true,force:true});
}
