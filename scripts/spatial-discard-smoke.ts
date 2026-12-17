// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';
import {createShaderInspector, createShaderPacker} from '../cli/render-shader';

const [probe,player,godot,glslang,...backends]=process.argv.slice(2);
assert(probe && player && godot && glslang && backends.length &&
  backends.every(x=>x==='vulkan'||x==='opengl'),
  'usage: bun scripts/spatial-discard-smoke.ts PROBE PLAYER GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const written: string[]=[];
const cleanSource=()=> { while(written.length) unlinkSync(written.pop()!); };
const put=(name: string,value: string|object)=> {
  const path=join(source,name);
  writeFileSync(path,typeof value==='string'||Buffer.isBuffer(value) ? value : fixtureBytes(value),{flag:'wx'});
  written.push(path);
};
const output=mkdtempSync(join(os.tmpdir(),'domiro-spatial-discard-'));
const source = join(output,'author');
mkdirSync(source);
const good=join(output,'sealed'),bad=join(output,'altered');
const seal=(dir: string,files: ReadonlyMap<string,string|Uint8Array>)=> {
  for (const [name,content] of files) {
    assert(!/\.(gdshader|shader)$/i.test(name),`release contains shader source ${name}`);
    const target=join(dir,name);
    mkdirSync(dirname(target),{recursive:true});
    writeFileSync(target,content,{flag:'wx'});
  }
};
const spawn=(...args: string[])=> {
  const p=Bun.spawnSync(args,{timeout:60_000});
  return {exitCode:p.exitCode,stderr:p.stderr.toString(),stdout:p.stdout.toString()};
};
const render=(directory: string,backend: string,tga: string)=>spawn(resolve(player),
  '--render-manifest',join(directory,'app.manifest.json'),'--backend','gpu','--gpu-backend',backend,
  '--output',tga);
const rejectBeforeDrawing=(directory: string,backend: string,tga: string,reason: RegExp)=> {
  const attempt=render(directory,backend,tga);
  assert(attempt.exitCode!==null && attempt.exitCode!==0,`expected Player to reject ${directory}`);
  assert.match(attempt.stderr,reason);
  assert(!existsSync(tga) && !/^backend=/m.test(attempt.stderr),`${backend}: rejected release reached rendering`);
};

type Triangle={positions: number[][],u: number,material?: string};
const addModel=(name: string,triangles: Triangle[])=> {
  const id=`sd-${name}`;
  const vertices=triangles.flatMap((face,i)=>face.positions.map((position,j)=>({id:`v${i}_${j}`,position})));
  const faces=triangles.map(({u,material},i)=>({id:`f${i}`,...(material ? {material} : {}),
    corners:vertices.slice(i*3,i*3+3).map(({id})=>({vertex:id,uv:[u,.5],normal:[0,0,1]}))}));
  put(`${id}.model.json`,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
  put(`${id}.mesh`,{format:'domiro.mesh/1',vertices,faces});
  return `${id}.model.json`;
};
const width=256,height=160;
const varyingCutout=process.env.DOMIRO_TEST_SPATIAL_VARYING_CUTOUT==='1';
const coverageUv=varyingCutout?'cutout_uv':'UV';
const shader=`shader_type spatial;
render_mode unshaded, cull_disabled;
uniform sampler2D cutout_mask : filter_nearest, repeat_enable;
uniform float shift_uv = 0.5;
${varyingCutout?'varying smooth vec2 cutout_uv;\n':''}void vertex() { VERTEX.x += 0.38; UV.x += shift_uv;${varyingCutout?' cutout_uv = UV;':''} }
void fragment() {
  if (texture(cutout_mask, ${coverageUv}).r < 0.5) discard;
  ALBEDO = vec3(1.0, 0.0, 1.0);
}
`;
try {
  put('domiro.project.json',{format:'domiro.project/1',
    application:{id:'domiro.conformance.spatial-discard',entryScene:'sd.scene.json'},
    display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
    cameras:[{id:'front',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:4}],
    viewports:[{id:'view',camera:'front'}],rendering:{directionalShadows:true}});
  // Top-down, 32-bit BGRA: two distinct red values, both texture alpha=255.
  // Consequently this can only be a shader discard, not texture-alpha MASK.
  const texture=Buffer.alloc(26);
  texture[2]=2; texture.writeUInt16LE(2,12); texture.writeUInt16LE(1,14); texture[16]=32; texture[17]=0x28;
  texture.set([0,0,0,255, 0,0,255,255],18);
  put('sd-coverage.tga',texture);
  const receiver=addModel('receiver',[{positions:[[-6,-3,0],[6,-3,0],[0,5,0]],u:0}]);
  const instances: {id:string,model:string,castShadow?:boolean,receiveShadow?:boolean,transform?: {translation:number[]}}[]=
    [{id:'receiver',model:receiver,receiveShadow:true}];
  for (const [extension,y] of [['shader',.95],['gdshader',-.95]] as const) {
    put(`sd-witness.${extension}`,shader);
    const material=`sd-${extension}.material.json`;
    put(material,{format:'domiro.material/1',shader:`sd-witness.${extension}`,uniforms:{cutout_mask:'sd-coverage.tga'}});
    const model=addModel(extension,[1,2].map((center,side)=>{
      // Move .38 world units by the vertex stage. The light ray moves the floor
      // footprint an additional -(.8/.6)*1.5 = -2 world units, detached from the caster.
      const x=center-.38;
      return {positions:[[x-.4,-.25,0],[x+.4,-.25,0],[x,.5,0]],u:side?.75:.25,material};
    }));
    instances.push({id:extension,model,castShadow:true,transform:{translation:[0,y,1.5]}});
  }
  put('sd.scene.json',{format:'domiro.scene/1',
    lights:[{id:'key',type:'directional',direction:[.8,0,.6],color:[1,1,1],intensity:1}],instances});
  const {manifest,files}=compileScenePackage(source,{shaderTools});
  const inspect=createShaderInspector(source,shaderTools), pack=createShaderPacker(source,shaderTools);
  const rejected=[
    ['view',shader.replace(`texture(cutout_mask, ${coverageUv})`,`texture(cutout_mask, ${coverageUv} + VIEW.xy * 0.1)`),/view|VIEW/],
    ['lit',shader.replace('unshaded','ambient_light_disabled'),/unshaded|lit|lighting/],
    ['position',shader.replace(' UV.x += shift_uv;',
      ' UV.x += shift_uv; POSITION = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0);'),/POSITION/],
  ] as const;
  for (const [kind,code,policy] of rejected) {
    const path=`sd-negative-${kind}.gdshader`;
    put(path,code);
    assert.throws(()=>pack(inspect({path,absolute:join(source,path)},'spatial'),'spatial'),(err: Error)=> {
      // Exclude the source filename: each diagnostic must describe the actual capability gate.
      const diagnostic=err.message.replace(path,'');
      return /discard/i.test(diagnostic) && policy.test(diagnostic);
    });
  }
  const textures=manifest.shaderPrograms?.textures;
  assert.equal(textures?.length,1,'expected one sealed coverage texture');
  seal(good,files); seal(bad,files);
  const altered=join(bad,textures![0]!);
  const payload=readFileSync(altered), firstPixel=18+payload[0]!;
  assert(payload.length>firstPixel);
  payload[firstPixel]=payload[firstPixel]!^1;
  writeFileSync(altered,payload);
  cleanSource();
  for (const backend of backends) {
    rejectBeforeDrawing(bad,backend,join(output,`${backend}-tampered.tga`),/shader texture SHA-256 mismatch/);
    const r32Tga=join(output,`${backend}-probe.tga`);
    const checked=spawn(resolve(probe),join(good,'app.manifest.json'),backend,r32Tga);
    assert.equal(checked.exitCode,0,`${checked.stdout}\n${checked.stderr}`);
    console.log(checked.stdout.trim());
    const tga=join(output,`${backend}-player.tga`);
    const stock=render(good,backend,tga);
    assert.equal(stock.exitCode,0,`${stock.stdout}\n${stock.stderr}`);
    assert.match(stock.stderr,new RegExp(`^backend=${backend}$`,'m'));
    assert.match(stock.stderr,/^known_software=no$/m);
    assert.match(stock.stderr,/^fallback_reason=$/m);
    assert(readFileSync(tga).equals(readFileSync(r32Tga)),`${backend}: source-free stock Player differs from R32 probe color`);
    console.log(`${backend}: source-free stock frame matches; tampered texture rejected before rendering`);
  }
} finally {
  cleanSource();
  if (process.env.DOMIRO_SPATIAL_DISCARD_KEEP_PACK==='1') console.error(`preserved fixture: ${output}`);
  else rmSync(output,{recursive:true,force:true});
}
