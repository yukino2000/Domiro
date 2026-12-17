// SPDX-License-Identifier: MIT
// Stock offline Player conformance. No production profile or desktop access.
import assert from 'node:assert/strict';
import {existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player, godot, glslang] = process.argv.slice(2);
assert(player && godot && glslang, 'usage: bun scripts/surface-optics-smoke.ts PLAYER GODOT_TOOL_DIR GLSLANG_DIR');
const shaderTools = {godotDirectory:resolve(godot), glslangDirectory:resolve(glslang)};
const root = mkdtempSync(join(os.tmpdir(),'domiro-surface-optics-'));
const source = join(root,'source');
const modes = ['ordinary','authored'] as const;
const backends = ['vulkan','opengl'] as const;
const suffixes = ['shader','gdshader'] as const;
const lights = {
  positive:[.55,0,Math.sqrt(1-.55**2)], negative:[-.55,0,Math.sqrt(1-.55**2)],
  across:[0,.55,Math.sqrt(1-.55**2)], near:[.09,0,Math.sqrt(1-.09**2)],
} as const;
const names = ['bare','map','reflected','depth0','depthHalf','iso','flowX','flowY','coatHalf','coatFull','coatRough','coatFlowY'] as const;
type Name = typeof names[number];
type Tile = {name:Name; mode:typeof modes[number]; x:number; y:number; path:string};
const tiles:Tile[]=modes.flatMap((mode,k)=>names.map((name,i)=>({mode,name,
  x:i%6-2.5,y:1.5-k*2-Math.floor(i/6),path:`${mode}-${name}`})));
const width=288,height=192,pixelsPerUnit=48;
const values=(name:Name)=>({
  mapped: ['map','reflected','depth0','depthHalf'].includes(name),
  depth: name==='depth0' ? 0 : name==='depthHalf' ? .5 : 1,
  specular: names.indexOf(name)<names.indexOf('iso') ? 0 : .5,
  aniso: names.indexOf(name)>names.indexOf('iso') ? .8 : 0,
  flow: name==='flowY'||name==='coatFlowY' ? [0,1] : [1,0],
  coat: name==='coatHalf'||name==='coatFlowY' ? .5 : name.startsWith('coat') ? 1 : 0,
  coatRough: name==='coatRough' ? .95 : .30,
});
const albedo=.20;
const intensity={positive:.85,negative:.85,across:.85,near:.10} as const;
const put=(file:string, json:object)=>writeFileSync(join(source,file),fixtureBytes(json));
const f=(n:number)=>n.toFixed(6);

function buildFixtures() {
  put('domiro.project.json',{format:'domiro.project/1',application:{id:'domiro.conformance.surface-optics',entryScene:'view.scene.json'},
    display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
    // Keep view rays comparable even for backends computing VIEW from the eye position.
    cameras:[{id:'camera',projection:'orthographic',eye:[0,0,1024],target:[0,0,0],up:[0,1,0],orthoHeight:4,far:4096}],
    viewports:[{id:'view',camera:'camera'}]});
  put('swatches.model.json',{format:'domiro.model/1',meshes:['swatches.mesh']});
  const corners=[[-.37,-.37],[-.37,.37],[.37,.37],[.37,-.37]];
  const uvs=[[0,1],[0,0],[1,0],[1,1]];
  put('swatches.mesh',{format:'domiro.mesh/1',vertices:tiles.flatMap(({x,y,path})=>corners.map(([u,v],j)=>
    ({id:`${path}-${j}`,position:[x+u!,y+v!,0]}))),faces:tiles.map(({name,path})=>({id:path,
      material:`${path}.material.json`,corners:uvs.map(([u,v],j)=>({vertex:`${path}-${j}`,normal:[0,0,1],uv:[name==='reflected'?1-u!:u,v]}))}))});
  const tga=Buffer.alloc(18+16*4);
  tga[2]=2; tga.writeUInt16LE(4,12); tga.writeUInt16LE(4,14); tga[16]=32; tga[17]=0x28;
  // +X tilt; B deliberately zero. The shader reconstructs Z from RG, not the stored B.
  for(let i=18;i<tga.length;i+=4)tga.set([0,128,211,255],i);
  writeFileSync(join(source,'tilted.tga'),tga);
  return suffixes.flatMap(suffix=>{
    for(const {name,mode,path} of tiles){
      const v=values(name), format='domiro.material/1';
      if(mode==='ordinary'){
        put(`${path}.material.json`,{format,baseColorFactor:[albedo,albedo,albedo,1],
          ...(v.mapped?{normalTexture:'tilted.tga',...(v.depth!==1?{normalScale:v.depth}:{})}:{}),
          ...(v.aniso?{roughness:.46,anisotropy:v.aniso,anisotropyFlow:v.flow}:{}),
          ...(v.coat?{clearcoat:v.coat,clearcoatRoughness:v.coatRough}:{})});
      } else {
        const shader=`${path}.${suffix}`;
        writeFileSync(join(source,shader),`shader_type spatial;
render_mode ambient_light_disabled;
${v.mapped?'uniform sampler2D normal_image : hint_normal, filter_nearest, repeat_disable;':''}
void fragment() {
  ALBEDO = vec3(${f(albedo)});
  ROUGHNESS = 0.46;
  SPECULAR = ${f(v.specular)};
  ${v.mapped?`NORMAL_MAP = texture(normal_image, UV).rgb; NORMAL_MAP_DEPTH = ${f(v.depth)};`:''}
  ${v.aniso?`ANISOTROPY = ${f(v.aniso)}; ANISOTROPY_FLOW = vec2(${v.flow.map(f).join(',')});`:''}
  ${v.coat?`CLEARCOAT = ${f(v.coat)}; CLEARCOAT_ROUGHNESS = ${f(v.coatRough)};`:''}
}
`);
        put(`${path}.material.json`,{format,shader,...(v.mapped?{uniforms:{normal_image:'tilted.tga'}}:{})});
      }
    }
    return (Object.keys(lights) as (keyof typeof lights)[]).map(light=>{
      put('view.scene.json',{format:'domiro.scene/1',instances:[{id:'swatches',model:'swatches.model.json'}],
        lights:[{id:'key',type:'directional',direction:lights[light],color:[1,1,1],intensity:intensity[light]}]});
      const directory=join(root,`${suffix}-${light}`);
      const {files}=compileScenePackage(source,{shaderTools});
      for(const [name,bytes] of files){
        assert(!/\.(?:gdshader|shader|gdshaderinc)$/.test(name),`source leaked into seal: ${name}`);
        const dest=join(directory,name); mkdirSync(dirname(dest),{recursive:true}); writeFileSync(dest,bytes);
      }
      const manifest=join(directory,'app.manifest.json');
      return {light,suffix,manifest,directory};
    });
  });
}

type RGB=[number,number,number];
function rgb(data:Buffer,x:number,y:number):RGB {
  const row=data[17]!&32?y:height-1-y;
  const n=18+data[0]!+(row*width+x)*4;
  assert.equal(data[n+3],255,`missing interior pixel ${x},${y}`);
  const pixel:RGB=[data[n+2]!,data[n+1]!,data[n]!];
  assert(Math.max(...pixel)-Math.min(...pixel)<=1,`neutral BRDF was tinted: ${pixel}`);
  return pixel;
}
function measure(data:Buffer) {
  assert.equal(data[2],2,'uncompressed TGA required');
  assert.equal(data[16],32); assert.equal(data.readUInt16LE(12),width); assert.equal(data.readUInt16LE(14),height);
  return Object.fromEntries(tiles.map(({x,y,path})=>{
    // All five points are well inside a quad, away from its triangulation diagonal.
    const cx=Math.round(width/2+x*pixelsPerUnit)+5, cy=Math.round(height/2-y*pixelsPerUnit);
    const values=[[0,0],[-1,0],[1,0],[0,-1],[0,1]].map(([dx,dy])=>rgb(data,cx+dx!,cy+dy!)[0]);
    assert(Math.max(...values)-Math.min(...values)<=4,`${path} has inconsistent interior samples ${values}`);
    return [path,values.reduce((sum,v)=>sum+v,0)/values.length];
  }));
}
const linear=(code:number)=>code<=10.31475 ? code/255/12.92 : ((code/255+.055)/1.055)**2.4;
function near(actual:number,expected:number,tolerance:number,why:string) {
  assert(Math.abs(actual-expected)<=tolerance,`${why}: ${actual} expected ${expected} ±${tolerance}`);
}

function verifyFrames(frames:Record<keyof typeof lights,Record<string,number>>, report:string){
  for(const mode of modes){
    const s=(l:keyof typeof lights,n:Name)=>frames[l][`${mode}-${n}`]!;
    const why=`${report} ${mode}`;
    assert(s('positive','bare')>30&&s('negative','bare')>30,`${why}: baseline too dark`);
    near(s('positive','bare'),s('negative','bare'),2,`${why} symmetric no map`);
    for(const l of ['positive','negative'] as const)near(s(l,'depth0'),s(l,'bare'),2,`${why} zero strength under ${l}`);
    near(s('positive','map'),s('negative','reflected'),2,`${why} mirror aligns with reversed light`);
    near(s('negative','map'),s('positive','reflected'),2,`${why} mirror opposes reversed light`);
    assert(s('negative','depthHalf')>s('negative','map')+4&&s('negative','bare')>s('negative','depthHalf')+4,
      `${why}: half-strength normal must fall between the unmapped and fully skewed response`);
    if(mode==='authored'){
      // Isolated Lambert dot product: ratio removes exposure, albedo and the light's scale.
      const x=211*2/255-1,y=128*2/255-1,z=Math.sqrt(1-x*x-y*y);
      for(const l of ['positive','negative'] as const){
        const L=lights[l];
        near(linear(s(l,'map'))/linear(s(l,'bare')),(x*L[0]+z*L[2])/L[2],.055,`${why} decoded tangent normal under ${l}`);
      }
    }
    assert(s('positive','flowX')>s('positive','flowY')+2,`${why}: X-oriented lobe under X light`);
    assert(s('across','flowY')>s('across','flowX')+2,`${why}: Y-oriented lobe under Y light`);
    if(mode==='ordinary') assert(Math.max(s('positive','flowX'),s('across','flowY'))>s('positive','iso')+2,
      `${why}: anisotropy adds a highlight to the legacy ramp`);
    const coat0=linear(s('near','flowX')), half=linear(s('near','coatHalf')), full=linear(s('near','coatFull'));
    assert(s('near','coatFull')>s('near','flowX')+4&&s('near','coatHalf')>s('near','flowX')+2,`${why}: clearcoat amount has no near-axis gain`);
    near((half-coat0)/(full-coat0),.5,.15,`${why} linear amount at fixed spread/anisotropy`);
    assert(s('near','coatFull')>s('near','coatRough')+3,`${why}: narrow coat has a higher near-axis peak`);
    assert(s('positive','coatRough')>s('positive','coatFull')+1,`${why}: broad coat has a greater off-axis shoulder`);
    // At full coat Godot's dielectric F0 remap can zero the substrate specular.
    // Compare equal partial coats, where the differently oriented base lobes remain visible.
    assert(s('positive','coatHalf')>s('positive','coatFlowY')+2,`${why}: X-oriented substrate under an equal partial coat`);
    assert(s('across','coatFlowY')>s('across','coatHalf')+2,`${why}: Y-oriented substrate under an equal partial coat`);
  }
}

try {
  mkdirSync(source); 
  const sealed=buildFixtures();
  rmSync(source,{recursive:true});
  const results=new Map<string,ReturnType<typeof measure>>();
  for(const {light,suffix,manifest,directory} of sealed){
    assert(!existsSync(source),'rendering must not see author sources');
    for(const backend of backends){
      const output=join(directory,`${backend}.tga`);
      const result=Bun.spawnSync([resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,
        '--output',output],{timeout:30000});
      const diagnostic=`${result.stdout.toString()}\n${result.stderr.toString()}`;
      assert.equal(result.exitCode,0,diagnostic);
      assert.match(diagnostic,new RegExp(`^backend=${backend}\\r?$`,'m'));
      assert.match(diagnostic,new RegExp(`^interface=${backend==='opengl'?'WGL':'vulkan-1\\.dll'}\\r?$`,'m'));
      assert.match(diagnostic,/^known_software=no\r?$/m);
      assert.match(diagnostic,/^fallback_reason=\r?$/m);
      const pixels=measure(readFileSync(output));
      results.set(`${suffix}/${backend}/${light}`,pixels);
      console.log(JSON.stringify({suffix,backend,light,pixels}));
      if(suffix==='gdshader') assert.deepEqual(pixels,results.get(`shader/${backend}/${light}`),'suffixes must match');
      if(backend==='opengl')for(const [path,value] of Object.entries(pixels))
        near(value,results.get(`${suffix}/vulkan/${light}`)![path]!,3,`backend parity ${light} ${path}`);
    }
  }
  for(const suffix of suffixes)for(const backend of backends){
    const frames=Object.fromEntries(Object.keys(lights).map(light=>[light,results.get(`${suffix}/${backend}/${light}`)!])) as
      Record<keyof typeof lights,ReturnType<typeof measure>>;
    verifyFrames(frames,`${suffix}/${backend}`);
  }
  console.log('Surface optics passed: mapped normals, mirror, strength, rotated anisotropy and independent clearcoat amount/spread.');
} finally {
rmSync(root,{recursive:true,force:true});
}
