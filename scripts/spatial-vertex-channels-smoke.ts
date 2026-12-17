// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,unlinkSync,writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player,probe,godot,glslang,...backends]=process.argv.slice(2);
assert(player && probe && godot && glslang && backends.length &&
  backends.every(x=>x==='vulkan' || x==='opengl'),
'usage: bun scripts/spatial-vertex-channels-smoke.ts PLAYER|- PROBE|- GODOT_DIR GLSLANG_DIR BACKEND...');
const out=mkdtempSync(join(os.tmpdir(),'domiro-spatial-vertex-channels-'));
const source = join(out,'author');
mkdirSync(source);
const writes:string[]=[];
const text=(value:object|string)=>typeof value==='string'?value:fixtureBytes(value);
function put(name:string,value:object|string) {
  const path=join(source,name); writeFileSync(path,text(value),{flag:'wx'}); writes.push(path);
}
function cleanup() { while(writes.length) unlinkSync(writes.pop()!); }
const header='shader_type spatial;\nrender_mode unshaded, cull_disabled;\n';
// Reuse the same no-reader controls and exact seam/pick replay in both modes.
const bones=process.env.DOMIRO_TEST_SPATIAL_BONES==='1';
const shader=header+`void vertex() {
  COLOR.r *= COLOR.a;
  COLOR.g = CUSTOM0.x;
  COLOR.b = CUSTOM1.z;
  vec2 expected = COLOR.a == 1.0 ? vec2(0.0) : vec2(-2.0,3.0);
  if (any(notEqual(vec2(CUSTOM2.y,CUSTOM3.w),expected))) { COLOR.rgb = vec3(1.0,1.0,0.0); }
  ${bones ? `bool painted = COLOR.a < 1.0;
  uvec4 want_indices = painted ? uvec4(2,1,0,0) : uvec4(0);
  vec4 want_weights = painted ? vec4(49151,16383,0,0) / 65535.0 : vec4(0.0);
  if (any(notEqual(BONE_INDICES,want_indices)) || any(greaterThan(abs(BONE_WEIGHTS-want_weights),vec4(0.000004)))) {
    COLOR.rgb = vec3(1.0,1.0,0.0);
  }` : ''}
}
void fragment() { ALBEDO = COLOR.rgb; }
`;
const fragmentOnly=header+'void fragment() { if (COLOR.a < 0.25) { discard; } ALBEDO=COLOR.rgb; }\n';
const ordinary=header+'void fragment() { ALBEDO=vec3(0.0,0.25,1.0); }\n';
const width=240,height=160;
const rigJoints=[{id:'root',parent:null}];
if (bones) rigJoints.unshift({id:'unrelated',parent:null});
const joints=bones?[...rigJoints,{id:'tip',parent:'root'}]:rigJoints;
const skin=(id:string)=>({instance:id,rig:'svc.rig.json',
  skins:[{mesh:`svc-${id}.mesh`,skin:`svc-${id}.skin.json`}],clips:{rise:'svc-rise.clip.json'}});
const marker={format:'domiro.project/1', application:{id:bones?'domiro.conformance.mesh-bones':'domiro.conformance.vertex-channels',entryScene:'svc.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
  cameras:[{id:'camera',projection:'orthographic',eye:[0,0,5],target:[0,0,0],up:[0,1,0],orthoHeight:4}],
  viewports:[{id:'view',camera:'camera'}],deformation:bones?[skin('tail'),skin('right')]:[skin('tail')]};
const i4=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
const mat=(id:string)=>`svc-${id}.material.json`;
const mesh=(id:string)=>`svc-${id}.mesh`;
const model=(id:string)=>`svc-${id}.model.json`;
function quad(id:string,material:string,painted:boolean,cutout=false) {
  const vertices=[[-.6,-.45],[.6,-.45],[.6,.45],[-.6,.45]].map(([x,y],i)=>({id:`v${i}`,position:[x,y,0],
    ...(id==='tail' || (bones && id==='right')?{weights:bones?{root:1,tip:3}:{root:1}}:{}), ...(painted ? {color:[x!<0?0:1,0,0,.5],
      custom0:[.5,-4,0,0],custom1:[0,0,.25,0],custom2:[0,-2,0,0],custom3:[0,0,0,3]}:{})}));
  const faces=[[0,1,2],[0,2,3]].map((vertices,i)=>({id:`f${i}`,material,
    corners:vertices.map(index=>({vertex:`v${index}`,uv:[0,0],normal:[0,0,1],
      ...(cutout ? {color:[.25,.5,0,i===0?0:1]} : (painted && i===1 ? {custom1:[0,0,.75,0]} : {}))}))}));
  const document={format:'domiro.mesh/1',vertices,faces};
  put(mesh(id),document); put(model(id),{format:'domiro.model/1',meshes:[mesh(id)]});
  return document;
}
const instance=(id:string,x:number,y:number)=>({id,model:model(id),transform:{translation:[x,y,0]}});
try {
  put('domiro.project.json',marker);
  put('svc-mixed.shader',shader); put('svc-mixed.gdshader',shader);
  put('svc-fragment.gdshader',fragmentOnly); put('svc-ordinary.shader',ordinary);
  for (const [id,path] of [['left','svc-mixed.shader'],['right','svc-mixed.gdshader'],
    ['cut','svc-fragment.gdshader'],['ordinary','svc-ordinary.shader']])
    put(mat(id!),{format:'domiro.material/1',shader:path});
  const tail=quad('tail',mat('left'),true);
  quad('right',mat('right'),true); quad('absent',mat('left'),false);
  quad('paintIgnored',mat('ordinary'),true); quad('plain',mat('ordinary'),false);
  quad('cut',mat('cut'),false,true);
  put('svc.scene.json',{format:'domiro.scene/1',instances:[instance('tail',-1.65,-.7),instance('right',0,-.7),
    instance('absent',1.65,-.7),instance('paintIgnored',-1.65,1.15),instance('plain',0,1.15),instance('cut',1.65,1.15)]});
  put('svc.rig.json',{format:'domiro.rig/1',id:'svc-rig',joints});
  for (const id of bones ? ['tail','right'] : ['tail'])
    put(`svc-${id}.skin.json`,{format:'domiro.skin/1',mesh:mesh(id),rig:'svc-rig',modelFromRig:i4,
      inverseBind:Object.fromEntries(joints.map(({id})=>[id,i4]))});
  put('svc-rise.clip.json',{format:'domiro.clip/1',rig:'svc-rig',duration:1,
    tracks:[{joint:bones?'tip':'root',translation:[{time:0,value:[0,0,0]},{time:1,value:[0,bones?4/3:1,0]}]}]});
  const pack=()=>compileScenePackage(source,{shaderTools:{godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)}});
  const {files}=pack();
  for (const [field,bad,error] of [
    ['color',[1,0,0],/color.*4/], ['color',[1.01,0,0,1],/color.*\[0,1\]/],
    ['custom1',[0,0,'wet',0],/custom1.*finite/], ['custom3',[0,0,0,5e38],/custom3.*binary32/],
    ['custom0',[1e-80,0,0,0],/custom0.*binary32/],
  ] as const) {
    const invalid={...tail,vertices:tail.vertices.map((v,i)=>i===0?{...v,[field]:bad}:v)};
    assert.throws(()=>{
      writeFileSync(join(source,mesh('tail')),text(invalid));
      pack();
    },error);
  }
  if (bones) {
    const withWeights=(weights:Record<string,number>)=>({...tail,vertices:tail.vertices.map((v,i)=>i===0?{...v,weights}:v)});
    writeFileSync(join(source,mesh('tail')),text(withWeights({root:1,tip:1e-9})));
    assert.throws(pack,/cannot represent this influence in UINT16\/UNORM16/);
    writeFileSync(join(source,mesh('tail')),text(withWeights({root:1,tip:1,unrelated:1,other:1,last:1})));
    const five=[...joints,{id:'other',parent:'root'},{id:'last',parent:'root'}];
    writeFileSync(join(source,'svc.rig.json'),text({format:'domiro.rig/1',id:'svc-rig',joints:five}));
    for (const id of ['tail','right']) writeFileSync(join(source,`svc-${id}.skin.json`),text({
      format:'domiro.skin/1',mesh:mesh(id),rig:'svc-rig',modelFromRig:i4,inverseBind:Object.fromEntries(five.map(({id})=>[id,i4]))}));
    assert.throws(pack,/one to four positive influences/);
    writeFileSync(join(source,mesh('tail')),text(tail));
    writeFileSync(join(source,'domiro.project.json'),text({...marker,deformation:[skin('right')]}));
    assert.throws(pack,/require an exact deformation skin binding for named weights/);
  }
  for (const [name,bytes] of files) {
    assert(!/\.(?:gdshaderinc|gdshader|shader)$/i.test(name),`author source leaked: ${name}`);
    const path=join(out,name); mkdirSync(dirname(path),{recursive:true}); writeFileSync(path,bytes,{flag:'wx'});
  }
  cleanup();
  const sceneBytes=readFileSync(join(out,'scene.render'),'utf8');
  assert.equal(sceneBytes.split(/\r?\n/,1)[0],`DOMIRO_SCENE ${bones?16:13}`);
  if (bones) assert.equal(sceneBytes.split(/\r?\n/).filter(line=>line.includes(' ATTRS 127 ')).length,4);
  assert.equal(sceneBytes.split(/\r?\n/).filter(line=>line.includes(' ATTRS ')).length,6,
    'only painted corners consumed by the shader may be sealed as attribute rows');
  const manifest=join(out,'app.manifest.json');
  console.log(`sealed both suffixes; rejected wrong length, color range, nonnumeric and out-of-binary32 channels`);
  for (const backend of backends) {
    const spawn=(binary:string,...args:string[])=>Bun.spawnSync([resolve(binary),...args],{timeout:60_000});
    if (player!=='-') {
      const image=join(out,`${backend}.tga`);
      const args=['--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',image];
      const proc=spawn(player,...args);
      const stderr=proc.stderr.toString();
      assert.equal(proc.exitCode,0,`${proc.stdout}\n${stderr}`);
      assert.match(stderr,new RegExp(`^backend=${backend}$`,'m'));
      assert.match(stderr,/^known_software=no$/m); assert.match(stderr,/^fallback_reason=$/m);
      console.log(stderr.trim()); verifyStock(readFileSync(image));
      const damaged=image.replace('.tga','-tampered.tga');
      writeFileSync(join(out,'scene.render'),bones
        ? sceneBytes.replace(/ 49151 16383 0 0/,' 49150 16383 0 0') : sceneBytes.replace(/ ATTRS 31 /,' ATTRS 30 '));
      try {
        const rejected=spawn(player,...args.slice(0,-1),damaged);
        assert.notEqual(rejected.exitCode,0);
        assert.match(rejected.stderr.toString(),/shader scene SHA-256 mismatch/);
      } finally { writeFileSync(join(out,'scene.render'),sceneBytes); }
    }
    if (probe!=='-') {
      const proc=spawn(probe,manifest,backend);
      assert.equal(proc.exitCode,0,`${proc.stdout}\n${proc.stderr}`); console.log(proc.stdout.toString().trim());
    }
  }
} finally {
  cleanup();
  if (process.env.DOMIRO_KEEP_SPATIAL_CHANNELS==='1') console.log(`Retained ${out}`);
  else rmSync(out,{recursive:true,force:true});
}
function verifyStock(frame:Buffer) {
  assert.equal(frame[2],2); assert.equal(frame[16],32); assert(frame[17]!&32);
  assert.equal(frame.readUInt16LE(12),width); assert.equal(frame.readUInt16LE(14),height);
  const srgb=(n:number)=>Math.round(255*(n<=.0031308?12.92*n:1.055*n**(1/2.4)-.055));
  const check=(name:string,x:number,y:number,rgba:number[])=>{
    const i=18+frame[0]!+4*(y*width+x);
    const actual=[frame[i+2]!,frame[i+1]!,frame[i]!,frame[i+3]!];
    assert(actual.every((v,k)=>Math.abs(v-rgba[k]!)<=1),`${name} ${x},${y}: expected ${rgba}; got ${actual}`);
    console.log(`${name} ${x},${y}: ${actual.join('/')}`);
  };
  for (const [suffix,center] of [['.shader',54],['.gdshader',120]] as const) {
    for (const [dx,dy,wet] of [[-12,10,.25],[10,10,.25],[0,-10,.75]] as const)
      check(`${suffix} painted gradient/independent masks`,center+dx,108+dy,
        [srgb(((dx+.5)/40+.6)/1.2*.5),srgb(.5),srgb(wet),255]);
  }
  check('same shader/missing lanes',186,108,[255,0,0,255]);
  check('paint ignored by non-reader',54,34,[0,srgb(.25),255,255]);
  check('unpainted non-reader',120,34,[0,srgb(.25),255,255]);
  check('fragment-only COLOR survives',186,24,[srgb(.25),srgb(.5),0,255]);
  check('fragment-only COLOR alpha discards',186,44,[0,0,0,0]);
}
