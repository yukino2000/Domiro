// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player, godot, glslang, ...backends] = process.argv.slice(2);
assert(player && godot && glslang && (player==='-' || backends.length) &&
  backends.every(x => x === 'vulkan' || x === 'opengl'),
  'usage: bun scripts/spatial-sampler-smoke.ts PLAYER|- GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const width=360, height=144, scale=height/4;
const samples=[
  {label:'center/transfer', uv:[.25,.25], x:-4.2},
  {label:'filter magnification', uv:[.55,.25], x:-2.8},
  {label:'positive repeat/clamp', uv:[1.25,.25], x:-1.4},
  {label:'negative repeat/clamp', uv:[-.25,.25], x:0},
  {label:'second row', uv:[.25,.75], x:1.4},
  {label:'bilinear X and Y', uv:[.42,.64], x:2.8},
  {label:'explicit mip level 1', uv:[.25,1.25], x:4.2},
] as const;
type Rgba = readonly [number,number,number,number];
const albedo: readonly Rgba[]=[[128,42,16,255],[64,91,89,255],[192,16,102,255],[224,195,55,255]];
const data: readonly Rgba[]=[[128,29,32,255],[224,39,160,255],[32,67,224,255],[96,81,64,255]];
const texture=(pixels: readonly Rgba[])=> {
  const tga=Buffer.alloc(18+2*2*4);
  tga[2]=2; tga.writeUInt16LE(2,12); tga.writeUInt16LE(2,14); tga[16]=32; tga[17]=0x28;
  for (const [i,[r,g,b,a]] of pixels.entries()) tga.set([b,g,r,a],18+i*4);
  return tga;
};
const linearToSrgb=(n: number)=>Math.round(255*(n<=.0031308 ? 12.92*n : 1.055*n**(1/2.4)-.055));
const expected=(u: number,v: number): Rgba=> {
  // A repeat+nearest sRGB texture sampled and re-encoded by standard output
  // preserves its texel byte. The data texture's gamma encoding happens only
  // after normalized-linear interpolation and clamp-to-edge addressing.
  const nearest=(n: number)=>Math.floor((n-Math.floor(n))*2);
  const clamp=(n: number)=>Math.min(1,Math.max(0,n*2-.5));
  const s=clamp(u), t=clamp(v);
  const dataChannel=(channel: 0 | 2)=>linearToSrgb(v>1
    ? data.reduce((sum,texel)=>sum+texel[channel],0)/(data.length*255)
    : ((1-t)*((1-s)*data[0]![channel]+s*data[1]![channel]) +
      t*((1-s)*data[2]![channel]+s*data[3]![channel]))/255);
  return [albedo[nearest(v)*2+nearest(u)]![0],dataChannel(0),dataChannel(2),255];
};
const pixel=(frame: Buffer,x: number,y: number): Rgba=> {
  const row=frame[17]!&0x20 ? y : height-1-y;
  const column=frame[17]!&0x10 ? width-1-x : x;
  const index=18+frame[0]!+4*(row*width+column);
  return [frame[index+2]!,frame[index+1]!,frame[index]!,frame[index+3]!];
};
const checkFrame=(frame: Buffer,label: string)=> {
  assert.equal(frame[2],2); assert.equal(frame[16],32);
  assert.equal(frame.readUInt16LE(12),width); assert.equal(frame.readUInt16LE(14),height);
  assert.equal(pixel(frame,width/2,height/2)[3],0,`${label}: uncovered background is not transparent`);
  for (const {label:probe,uv,x} of samples) {
    const want=expected(uv[0],uv[1]);
    const centerX=Math.round(width/2+x*scale);
    for (const [extension,y] of [['.shader',.85],['.gdshader',-.85]] as const) {
      const centerY=Math.round(height/2-y*scale);
      const actual=pixel(frame,centerX,centerY);
      for (let dy=-2;dy<=2;++dy) for (let dx=-2;dx<=2;++dx) {
        const got=pixel(frame,centerX+dx,centerY+dy);
        assert(got[3]===255 && got.every((c,i)=>Math.abs(c-want[i]!)<=2),
          `${label} ${extension} ${probe} UV=${uv}: RGBA ${got} expected ${want}`);
      }
      console.log(`${label} ${extension} ${probe}: ${actual.join('/')} (expected ${want.join('/')})`);
    }
  }
};

const written: string[]=[];
const cleanSource=()=> { while(written.length) unlinkSync(written.pop()!); };
const put=(name: string,value: string|object)=> {
  const path=join(source,name);
  writeFileSync(path,typeof value==='string'||Buffer.isBuffer(value) ? value : fixtureBytes(value),{flag:'wx'});
  written.push(path);
};
const output=mkdtempSync(join(os.tmpdir(),'domiro-spatial-sampler-'));
const source = join(output,'author');
mkdirSync(source);
const good=join(output,'sealed'), bad=join(output,'altered');
const seal=(dir: string,files: ReadonlyMap<string,string|Uint8Array>)=> {
  for (const [name,content] of files) {
    assert(!/\.(gdshader|shader)$/i.test(name),`release depends on shader source ${name}`);
    const target=join(dir,name);
    mkdirSync(dirname(target),{recursive:true});
    writeFileSync(target,content,{flag:'wx'});
  }
};
const spawnPlayer=(directory: string,backend: string,tga: string)=> {
  const p=Bun.spawnSync([resolve(player),'--render-manifest',join(directory,'app.manifest.json'),
    '--backend','gpu','--gpu-backend',backend,'--output',tga],{timeout:60_000});
  return {exitCode:p.exitCode,stderr:p.stderr.toString(),stdout:p.stdout.toString()};
};

try {
  put('domiro.project.json',{format:'domiro.project/1',
    application:{id:'domiro.conformance.spatial-sampler',entryScene:'ss.scene.json'},
    display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
    cameras:[{id:'orthographic',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:4}],
    viewports:[{id:'view',camera:'orthographic'}]});
  const shader=`shader_type spatial;
render_mode unshaded, cull_disabled;
uniform sampler2D albedo_map : source_color, filter_nearest, repeat_enable;
uniform sampler2D data_map : filter_linear, repeat_disable;
uniform sampler2D mip_map : filter_linear_mipmap, repeat_disable;
void fragment() {
    vec4 a = texture(albedo_map, UV);
    vec4 d = UV.y > 1.0
      ? textureLod(mip_map, vec2(UV.x, UV.y - 1.0), 1.0)
      : texture(data_map, UV);
    ALBEDO = vec3(a.r, d.r, d.b);
}
`;
  // Bind the same data asset with two independent sampler states.
  const textures={albedo_map:'ss-albedo.tga', data_map:'ss-data.tga', mip_map:'ss-data.tga'};
  put(textures.albedo_map,texture(albedo)); put(textures.data_map,texture(data));
  const material=(extension: string,uniforms: object)=>({format:'domiro.material/1',shader:`ss-sampler.${extension}`,uniforms});
  const instances=[];
  for (const [extension,y] of [['shader',.85],['gdshader',-.85]] as const) {
    const base=`ss-${extension}`, materialPath=`${base}.material.json`;
    put(`ss-sampler.${extension}`,shader);
    put(materialPath,material(extension,textures));
    put(`${base}.model.json`,{format:'domiro.model/1',meshes:[`${base}.mesh`]});
    const vertices: {id:string,position:number[]}[]=[];
    const faces=[];
    for (const {uv,x} of samples) {
      const offset=vertices.length;
      for (const [dx,dy] of [[-.58,-.45],[.58,-.45],[.58,.45],[-.58,.45]])
        vertices.push({id:`v${vertices.length}`,position:[x+dx,y+dy,0]});
      for (const indices of [[0,1,2],[0,2,3]])
        faces.push({id:`t${faces.length}`,material:materialPath,
          corners:indices.map(i=>({vertex:vertices[offset+i]!.id,uv,normal:[0,0,1]}))});
    }
    put(`${base}.mesh`,{format:'domiro.mesh/1',vertices,faces});
    instances.push({id:extension,model:`${base}.model.json`});
  }
  put('ss.scene.json',{format:'domiro.scene/1',instances});
  const {manifest,files}=compileScenePackage(source,{shaderTools});
  const archived=manifest.shaderPrograms?.textures;
  assert.equal(archived?.length,2,'expected two independent sealed texture artifacts');
  const overridePath=join(source,'ss-shader.material.json');
  for (const [badUniforms,diagnostic] of [
    [{albedo_map:textures.albedo_map,mip_map:textures.mip_map},/data_map/],
    [{...textures,unexpected:textures.data_map},/unexpected/],
    [{...textures,data_map:17},/data_map/],
  ] as const) {
    writeFileSync(overridePath,JSON.stringify(material('shader',badUniforms)));
    assert.throws(()=>compileScenePackage(source,{shaderTools}),diagnostic);
  }
  seal(good,files); seal(bad,files);
  const alteredTexture=join(bad,archived![0]!);
  const bytes=readFileSync(alteredTexture);
  const firstPixel=18+bytes[0]!;
  assert(bytes.length>firstPixel,'sealed texture fixture lacks a texel');
  bytes[firstPixel]=bytes[firstPixel]!^0x01;
  writeFileSync(alteredTexture,bytes);
  cleanSource();
  if (player==='-') console.log('Sealed two shader extensions; missing, extra, and non-path sampler bindings rejected (pack-only)');
  for (const backend of player==='-' ? [] : backends) {
    const denied=join(output,`${backend}-must-not-render.tga`);
    const rejected=spawnPlayer(bad,backend,denied);
    assert.notEqual(rejected.exitCode,0);
    assert.match(rejected.stderr,/shader texture SHA-256 mismatch/);
    assert(!existsSync(denied) && !/^backend=/m.test(rejected.stderr),`${backend}: tampered release reached rendering`);
    const tga=join(output,`${backend}.tga`);
    const rendered=spawnPlayer(good,backend,tga);
    assert.equal(rendered.exitCode,0,`${rendered.stdout}\n${rendered.stderr}`);
    assert.match(rendered.stderr,new RegExp(`^backend=${backend}$`,'m'));
    assert.match(rendered.stderr,/^known_software=no$/m);
    assert.match(rendered.stderr,/^fallback_reason=$/m);
    console.log(rendered.stderr.trim());
    checkFrame(readFileSync(tga),backend);
    console.log(`${backend}: altered sealed texture rejected before frame output`);
  }
} finally {
  cleanSource();
  if (process.env.DOMIRO_SPATIAL_SAMPLER_KEEP_PACK==='1') console.error(`preserved fixture: ${output}`);
  else rmSync(output,{recursive:true,force:true});
}
