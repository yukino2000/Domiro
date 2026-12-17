// SPDX-License-Identifier: MIT
// Uses a temporary author project or replays an existing sealed fixture.
import assert from 'node:assert/strict';
import {mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const args = process.argv.slice(2);
const sealed = args[0]==='--sealed';
const [player, godot, glslang, ...packBackends] = sealed ? [] : args;
const executable = sealed ? args[1] : player;
const backends = sealed ? args.slice(3) : packBackends;
assert(executable && (sealed ? args[2] && executable!=='-' : godot && glslang) &&
  backends.length && backends.every(x => x === 'vulkan' || x === 'opengl'),
  'usage: spatial-perspective-bindings-smoke.ts PLAYER|- GODOT_DIR GLSLANG_DIR BACKEND... or --sealed PLAYER MANIFEST BACKEND...');
const shaderTools = sealed ? undefined : {godotDirectory: resolve(godot!), glslangDirectory: resolve(glslang!)};

const width=321, height=199, fov=60, near=.5, far=25;
const eye=[2,-1,7];
const marker={format:'domiro.project/1',application:{id:'domiro.conformance.spatial-perspective',entryScene:'spb.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
  cameras:[{id:'front',projection:'perspective',eye,target:[2,-1,0],up:[0,1,0],fovYDegrees:fov,near,far,
    cullMask:0x80000001}],viewports:[{id:'view',camera:'front'}]};
const header=`shader_type spatial;
render_mode unshaded, cull_disabled;
`;
const frameShader=header+`void fragment() {
  vec4 object_origin = MODEL_MATRIX * vec4(0.0,0.0,0.0,1.0);
  vec4 view_origin = VIEW_MATRIX * object_origin;
  vec4 world_again = INV_VIEW_MATRIX * view_origin;
  vec4 ndc = PROJECTION_MATRIX * view_origin;
  vec4 view_again = INV_PROJECTION_MATRIX * ndc;
  bool valid = distance(CAMERA_POSITION_WORLD,vec3(2,-1,7)) < 0.0001 &&
    distance(CAMERA_DIRECTION_WORLD,vec3(0,0,1)) < 0.0001 &&
    length(object_origin.xyz-NODE_POSITION_WORLD) < 0.0001 &&
    length(view_origin.xyz-NODE_POSITION_VIEW) < 0.0001 &&
    length(world_again-object_origin) < 0.0001 && length(view_again-view_origin) < 0.0001 &&
    abs(MODEL_MATRIX[0].x-1.25) < 0.0001 && abs(MODEL_NORMAL_MATRIX[0].x-0.8) < 0.0001 &&
    abs(FRAGCOORD.w+1.0/NODE_POSITION_VIEW.z)<0.00001 &&
    all(equal(VIEWPORT_SIZE,vec2(321.0,199.0))) &&
    length(FRAGCOORD.xy-SCREEN_UV*VIEWPORT_SIZE)<0.001 &&
    CAMERA_VISIBLE_LAYERS==0x80000001u && VIEW_INDEX==0 && VIEW_MONO_LEFT==0 && VIEW_RIGHT==1 &&
    !IS_MULTIVIEW && !OUTPUT_IS_SRGB && CLIP_SPACE_FAR==0.0 && length(EYE_OFFSET)==0.0;
  ALBEDO = valid ? vec3(SCREEN_UV,FRAGCOORD.z+1.5*FRAGCOORD.w+TIME*0.2) : vec3(1,0,1);
}
`;
const modelview=header+`void vertex() { MODELVIEW_MATRIX[3].x += 0.8+0.4*TIME; }
void fragment() { ALBEDO=vec3(1,0,0); }
`;
const projection=header+`void vertex() { PROJECTION_MATRIX[3].x += 0.65; }
void fragment() { ALBEDO=vec3(0,1,0); }
`;
const normal=header+`void vertex() { MODELVIEW_NORMAL_MATRIX[2] = vec3(0,1,0); }
void fragment() { ALBEDO=abs(NORMAL); }
`;
const cutout=header+`void vertex() { MODELVIEW_MATRIX[3].x += 0.85; }
void fragment() { if (UV.x<0.5) { discard; } ALBEDO=vec3(1,1,0); }
`;
const blue=header+`void fragment() { ALBEDO=vec3(0,0,1); }
`;
const out=mkdtempSync(join(os.tmpdir(),'domiro-spatial-perspective-'));
const source=join(out,'author');
if (!sealed) mkdirSync(source);
const written:string[]=[];
const put=(name:string,value:string|object) => {
  const path=join(source,name);
  writeFileSync(path,typeof value==='string'?value:fixtureBytes(value),{flag:'wx'});
  written.push(path);
};
const rewrite=(name:string,value:string|object) => writeFileSync(join(source,name),typeof value==='string'?value:fixtureBytes(value));
const cleanup=()=>{while(written.length)unlinkSync(written.pop()!);};
const focal=height/(2*Math.tan(fov*Math.PI/360));
const center=(x:number,y:number,depth:number)=>[Math.floor(width/2+focal*x/depth),Math.floor(height/2-focal*y/depth)] as const;
const transfer=(n:number)=>Math.round(255*(n<=.0031308?12.92*n:1.055*n**(1/2.4)-.055));
const scaleProj=width*.5*.65/4;
const projectOnlyX=Math.floor(width/2+focal*(-.8)/4+scaleProj);
const rowY=center(0,-1.35,4)[1];
const checks=[
  ...[[-2.25,.95,4],[2.1,1.25,5]].map(([x,y,z],i) => {
    const point=center(x!,y!,z!);
    const reversed=near*(far/z!-1)/(far-near);
    return {label:i===0?'.shader frame':'.gdshader frame',point,
      rgba:[transfer((point[0]+.5)/width),transfer((point[1]+.5)/height),transfer(reversed+1.5/z!),255]};
  }),
  {label:'MODELVIEW_MATRIX alone',point:center(-2,-1.35,4),rgba:[255,0,0,255]},
  {label:'modelview bind position vacated',point:center(-2.8,-1.35,4),rgba:[0,0,0,0]},
  {label:'PROJECTION_MATRIX alone',point:[projectOnlyX,rowY] as const,rgba:[0,255,0,255]},
  {label:'projection bind position vacated',point:center(-.8,-1.35,4),rgba:[0,0,0,0]},
  {label:'MODELVIEW_NORMAL_MATRIX alone',point:center(1.15,-1.35,4),rgba:[0,255,0,255]},
  {label:'matrix+discard hole shows farther geometry',point:center(2.7,-1.35,4),rgba:[0,0,255,255]},
  {label:'matrix+discard survives',point:center(3,-1.35,4),rgba:[255,255,0,255]},
  {label:'matrix+discard vacates original',point:center(2,-1.35,4),rgba:[0,0,0,0]},
];

try {
  if (!sealed) preparePackage();
  if (executable!=='-') renderPackage(sealed ? realpathSync.native(args[2]!) : join(out,'app.manifest.json'),executable);
} finally {
  cleanup();
  if (process.env.DOMIRO_KEEP_SPATIAL_PERSPECTIVE==='1') console.log(`Retained ${out}`);
  else rmSync(out,{recursive:true,force:true});
}

function preparePackage() {
  put('domiro.project.json',marker);
  const quad=(id:string,shader:string,xy:number[],depth:number,half=.26,scale?:number[])=> {
    const base=`spb-${id}`, mat=`${base}.material.json`, mesh=`${base}.mesh`;
    put(mat,{format:'domiro.material/1',shader});
    put(`${base}.model.json`,{format:'domiro.model/1',meshes:[mesh]});
    const uv=[[0,1],[1,1],[1,0],[0,0]];
    put(mesh,{format:'domiro.mesh/1',vertices:[[-half,-half],[half,-half],[half,half],[-half,half]].map(([x,y],i)=>
      ({id:`v${i}`,position:[x,y,0]})),faces:[[0,1,2],[0,2,3]].map((corners,i)=>({id:`f${i}`,material:mat,
      corners:corners.map(v=>({vertex:`v${v}`,uv:uv[v],normal:[0,0,1]}))}))});
    return {id,model:`${base}.model.json`,transform:{translation:[eye[0]!+xy[0]!,eye[1]!+xy[1]!,eye[2]!-depth],
      ...(scale?{scale}:{})}};
  };
  put('spb-frame.shader',frameShader); put('spb-frame.gdshader',frameShader);
  put('spb-modelview.shader',modelview); put('spb-projection.gdshader',projection);
  put('spb-normal.shader',normal); put('spb-cut.gdshader',cutout); put('spb-blue.shader',blue);
  const models=[quad('left','spb-frame.shader',[-2.25,.95],4,.38,[1.25,1,1]),
    quad('right','spb-frame.gdshader',[2.1,1.25],5,.38,[1.25,1,1]),
    quad('modelview','spb-modelview.shader',[-2.8,-1.35],4),quad('projection','spb-projection.gdshader',[-.8,-1.35],4),
    quad('normal','spb-normal.shader',[1.15,-1.35],4),quad('behind','spb-blue.shader',[2.85*1.05,-1.35*1.05],4.2,.44),
    quad('cut','spb-cut.gdshader',[2,-1.35],4,.32)];
  const scene={format:'domiro.scene/1',instances:models};
  put('spb.scene.json',scene);
  const pack=()=>compileScenePackage(source,{shaderTools});
  const files=pack().files;
  rewrite('spb.scene.json',{...scene,instances:[models[2]]});
  rewrite('spb-modelview.shader',modelview.replace('ALBEDO=vec3(1,0,0);','ALBEDO=vec3(1,0,0); ALPHA=0.5;'));
  assert.throws(pack,/matrix overrides cannot be combined with ALPHA/);
  rewrite('spb-modelview.shader',modelview);
  rewrite('domiro.project.json',{...marker,rendering:{directionalShadows:true}});
  assert.throws(pack,/pass-dependent inputs or vertex matrix overrides.*directionalShadows/);
  rewrite('spb-modelview.shader',header+`void vertex() { VERTEX.x += CAMERA_POSITION_WORLD.x*0.1; }
void fragment() { ALBEDO=vec3(1); }`);
  assert.throws(pack,/pass-dependent inputs.*directionalShadows/);
  rewrite('spb-modelview.shader',header+`void fragment() { if (FRAGCOORD.x < VIEWPORT_SIZE.x*0.5) { discard; } ALBEDO=vec3(1); }`);
  assert.throws(pack,/pass-dependent inputs.*directionalShadows/);
  rewrite('domiro.project.json',marker);
  // The viewport-dependent discard must still package when no directional
  // shadow is requested: it is well-defined on the normal camera path.
  pack();
  for (const [name,bytes] of files) {
    assert(!/\.(?:gdshaderinc|gdshader|shader)$/i.test(name),`source leaked: ${name}`);
    const path=join(out,name);
    mkdirSync(dirname(path),{recursive:true}); writeFileSync(path,bytes,{flag:'wx'});
  }
  cleanup();
  console.log('packed both suffixes; rejected matrix/ALPHA, matrix/shadow, camera-dependent vertex/shadow and screen-dependent discard/shadow');
}

function renderPackage(manifest:string, player:string) {
  for (const backend of backends) {
    const tga=join(out,`${backend}.tga`);
    const spawn=(exe:string,args:string[])=>Bun.spawnSync([resolve(exe),...args],{timeout:60_000});
    const args=['--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',tga];
    const p=spawn(player,[...args]);
    const stderr=p.stderr.toString();
    assert.equal(p.exitCode,0,`${p.stdout}\n${stderr}`);
    assert.match(stderr,new RegExp(`^backend=${backend}$`,'m'));
    assert.match(stderr,/^known_software=no$/m); assert.match(stderr,/^fallback_reason=$/m);
    const frame=readFileSync(tga);
    assert.equal(frame[2],2); assert.equal(frame[16],32); assert(frame[17]!&32);
    assert.equal(frame.readUInt16LE(12),width); assert.equal(frame.readUInt16LE(14),height);
    console.log(stderr.trim());
    for (const {label,point:[x,y],rgba} of checks) {
      const i=18+frame[0]!+4*(y*width+x);
      const actual=[frame[i+2]!,frame[i+1]!,frame[i]!,frame[i+3]!];
      assert(actual.every((n,k)=>Math.abs(n-rgba[k]!)<=1),`${backend} ${label} ${x},${y}: expected ${rgba}; got ${actual}`);
      console.log(`${label} @${x},${y}: ${actual.join('/')}`);
    }
    const probe=process.env.DOMIRO_SPATIAL_PERSPECTIVE_PROBE;
    if (probe) {
      const initial=join(out,`${backend}-retained.tga`);
      const p=spawn(probe,[manifest,backend,initial]);
      assert.equal(p.exitCode,0,`${p.stdout}\n${p.stderr}`);
      assert.deepEqual(readFileSync(initial),frame,'stock and retained frame at time 0 differ');
      console.log(p.stdout.toString().trim());
    }
  }
}
