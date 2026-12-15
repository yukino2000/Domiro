// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import { cpSync, mkdtempSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { compileScenePackage } from '../cli/app-pack';

const args = process.argv.slice(2);
const matrices = args.at(-1) === '--matrices';
const sourceColor = args.at(-1) === '--source-color';
const unsigned = args.at(-1) === '--unsigned';
const vectors = unsigned || args.at(-1) === '--discrete-vectors';
const discrete = vectors || args.at(-1) === '--discrete';
if (discrete || matrices || sourceColor) args.pop();
const [probe, player, backend = 'vulkan', godotDirectory, glslangDirectory] = args;
assert(probe && player && ['vulkan','opengl'].includes(backend) && Boolean(godotDirectory) === Boolean(glslangDirectory),
  'usage: bun scripts/animated-uniform-smoke.ts PROBE PLAYER [vulkan|opengl] [GODOT_TOOL_DIR GLSLANG_TOOL_DIR] [--discrete|--discrete-vectors|--unsigned|--matrices|--source-color]');
const options = godotDirectory && glslangDirectory ?
  { shaderTools:{godotDirectory:resolve(godotDirectory),glslangDirectory:resolve(glslangDirectory)} } : {};
const execute = (...args: string[]) => {
  const result = Bun.spawnSync(args, {timeout: 40_000});
  assert.equal(result.exitCode, 0, `${args.join(' ')}\n${result.stderr.toString()}`);
  return result.stdout.toString();
};

const root = mkdtempSync(join(tmpdir(), 'domiro-uniform-pixels-'));
const names = ['rest','first','half','end','held','replay'] as const;
const samples = [34,96,158];
function rgb(bytes: Buffer) {
  const w = bytes.readUInt16LE(12), h = bytes.readUInt16LE(14), bpp = bytes[16];
  assert.equal(w,192); assert.equal(h,96); assert.equal(bpp,32);
  const originTop = Boolean(bytes[17]! & 32), y = originTop ? 46 : h - 47;
  return samples.map(x => {
    const p = 18 + bytes[0]! + ((y * w + x) * 4);
    return [bytes[p+2]!,bytes[p+1]!,bytes[p]!,bytes[p+3]!];
  });
}

type AuthoredProject = {
  propertyClips: {tracks: {target: {property:string; material?:string; instance?:string; shaderGlobal?:string}; interpolation?:string; keys:{time:number; value:unknown}[]}[]}[];
  materialUniformOverrides: {uniforms: Record<string, unknown>}[];
  shaderGlobals: Record<string,{type:string;value:unknown}>;
};

function useDiscreteVectors(source: string) {
  // Same three swatches and phase expectations, but every discrete vector width and scope crosses the GPU ABI.
  const vector = unsigned ? 'uvec' : 'ivec', scalar = unsigned ? 'uint' : 'int';
  const high = unsigned ? '0xffffffffu' : '2147483647';
  const low = unsigned ? '0x80000000u' : '-2147483648';
  const other = unsigned ? '0u' : '-16777217';
  const lit = (n:number) => unsigned ? `${n}u` : n;
  writeFileSync(join(source,'swatch.gdshader'),`
shader_type spatial;
render_mode unshaded;
uniform bvec2 show_red = bvec2(false, true);
uniform ${vector}2 red_code = ${vector}2(${low},${lit(16777216)});
instance uniform bvec3 show_green = bvec3(true, false, true);
instance uniform ${vector}3 green_code = ${vector}3(${high},${other},${lit(16777216)});
global uniform bvec4 show_blue;
global uniform ${vector}4 blue_code;
${unsigned ? 'uniform uint epoch = 0xffffffffu;' : ''}
float channel(${scalar} code) {
    if (code == ${lit(16777217)}) { return 1.0; }
    if (code == ${lit(16777216)}) { return 0.5; }
    if (code == ${low}) { return 0.25; }
    return 0.0;
}
void fragment() {
    bool red_ok = all(equal(show_red,bvec2(true,false))) && red_code.x == ${low}
        ${unsigned ? '&& (red_code.y == 16777216u ? epoch == 0x80000000u : epoch == 0xffffffffu)' : ''};
    bool green_ok = all(equal(show_green,bvec3(true,false,true))) && green_code.x == ${high} && green_code.y == ${other};
    bool blue_ok = all(equal(show_blue,bvec4(false,true,true,false))) && all(equal(blue_code.xyz,${vector}3(${other},${low},${high})));
    ALBEDO = vec3(red_ok ? channel(red_code.y) : 0.0,
                  green_ok ? channel(green_code.z) : 0.0,
                  blue_ok ? channel(blue_code.w) : 0.0);
}
`);
  const path = join(source,'domiro.project.json');
  const p = JSON.parse(readFileSync(path,'utf8')) as AuthoredProject;
  const lo = unsigned ? 0x80000000 : -2147483648, hi = unsigned ? 0xffffffff : 2147483647, spare = unsigned ? 0 : -16777217;
  const pack = [
    (v:unknown) => [v,!v], (v:unknown) => [lo,v],
    (v:unknown) => [v,!v,true], (v:unknown) => [hi,spare,v],
    (v:unknown) => [!v,v,true,false], (v:unknown) => [spare,lo,hi,v===-2147483648 ? lo : v],
  ];
  for(const [i,track] of p.propertyClips[0]!.tracks.entries()) for(const key of track.keys) key.value = pack[i]!(key.value);
  p.shaderGlobals = {show_blue:{type:'bvec4',value:pack[4]!(true)}, blue_code:{type:`${vector}4`,value:pack[5]!(16777216)}};
  p.materialUniformOverrides[0]!.uniforms = {show_green:pack[2]!(false),green_code:pack[3]!(16777217)};
  if(unsigned) p.propertyClips[0]!.tracks.push({
    target:{material:'swatch.material.json',property:'uniforms.epoch'},
    keys:[{time:0,value:lo},{time:.75,value:hi}],
  });
  writeFileSync(path, JSON.stringify(p));
  const mat = join(source,'swatch.material.json');
  const uniforms = {show_red:pack[0]!(true), ...(unsigned ? {epoch:lo} : {})};
  writeFileSync(mat,JSON.stringify({...JSON.parse(readFileSync(mat,'utf8')),uniforms}));
}

function useMatrices(source:string) {
  writeFileSync(join(source,'swatch.gdshader'),`
shader_type spatial;
render_mode unshaded;
uniform mat2 shear = mat2(vec2(1.0,0.25),vec2(0.75,1.0));
uniform mat3 basis;
global uniform mat4 warp;
instance uniform bool green_enabled = true;
float unused_advanced(float x) { return fma(x,2.0,1.0); }
void fragment() {
    vec2 red = shear * vec2(1.0,0.0);
    vec3 green = basis * vec3(1.0,1.0,0.0);
    vec4 blue = warp * vec4(0.0,0.0,1.0,0.0);
    ALBEDO = vec3(red.y,green_enabled ? green.y : 0.0,blue.x);
    if (fwidth(UV.x) <= 0.0) { ALBEDO = vec3(1.0,0.0,1.0); }
}
`);
  const path=join(source,'domiro.project.json');
  const p=JSON.parse(readFileSync(path,'utf8')) as AuthoredProject;
  const warp=(offDiagonal:number)=>[1,0,0,0,0,1,0,0,offDiagonal,0,1,0,0,0,0,1];
  p.shaderGlobals={warp:{type:'mat4',value:warp(.25)}};
  p.materialUniformOverrides[0]!.uniforms={green_enabled:false};
  p.propertyClips[0]!.tracks=[
    {target:{material:'swatch.material.json',property:'uniforms.shear'},
      keys:[{time:0,value:[1,.25,.75,1]},{time:2,value:[1,1,.75,1]}]},
    {target:{shaderGlobal:'warp',property:'value'},
      keys:[{time:0,value:warp(.25)},{time:2,value:warp(.75)}]},
  ];
  writeFileSync(path,JSON.stringify(p));
  const mat=join(source,'swatch.material.json');
  writeFileSync(mat,JSON.stringify({...JSON.parse(readFileSync(mat,'utf8')),uniforms:{basis:[1,-.5,0,0,1,0,0,0,1]}}));
}

function rejectInvalidTargets(source: string) {
  const path = join(source,'domiro.project.json');
  const material = join(source,'swatch.material.json');
  const original = readFileSync(path,'utf8'), originalMaterial = readFileSync(material,'utf8');
  const edited = (edit: (p: AuthoredProject) => void) => {
    const p = JSON.parse(original);
    edit(p);
    writeFileSync(path,JSON.stringify(p));
    return compileScenePackage(source,options);
  };
  const invalid: Array<[(p: AuthoredProject) => void, RegExp]> = matrices ? [
    [p=> {p.propertyClips[0]!.tracks[0]!.keys[0]!.value=[1,0];}, /mat2 tuple/],
    [p=> {p.propertyClips[0]!.tracks[0]!.keys[0]!.value=[1,0,true,1];}, /binary32/],
    [p=> {p.propertyClips[0]!.tracks[0]!.keys[0]!.value=[1,0,1e40,1];}, /binary32/],
    [p=> {p.propertyClips[0]!.tracks[0]!.target.instance='fixed';}, /requires material scope/],
    [p=> {p.shaderGlobals.warp={type:'mat3',value:[1,0,0,0,1,0,0,0,1]};}, /Global uniform 'warp'/],
  ] : unsigned ? [
    [p => {p.propertyClips[0]!.tracks[1]!.keys[0]!.value=[0];}, /uvec2 tuple/],
    [p => {p.propertyClips[0]!.tracks[1]!.keys[0]!.value=[0,-1];}, /uint32/],
    [p => {p.propertyClips[0]!.tracks[1]!.keys[0]!.value=[0,1.25];}, /uint32/],
    [p => {p.propertyClips[0]!.tracks[6]!.keys[0]!.value=4294967296;}, /uint32/],
    [p => {p.propertyClips[0]!.tracks[6]!.interpolation='linear';}, /step/],
    [p => {p.shaderGlobals.blue_code = {type:'ivec4',value:[0,1,2,3]};}, /Global uniform 'blue_code'/],
    [p => {p.shaderGlobals.blue_code.value=[0,1,2,true];}, /uint32/],
    [p => {p.materialUniformOverrides[0]!.uniforms.green_code=[0,1,-1];}, /uint32/],
  ] : vectors ? [
    [p => {p.propertyClips[0]!.tracks[0]!.keys[0]!.value = [true];}, /bvec2 tuple/],
    [p => {p.propertyClips[0]!.tracks[0]!.keys[0]!.value = [true,1];}, /boolean/],
    [p => {p.propertyClips[0]!.tracks[1]!.keys[0]!.value = [1,false];}, /int32/],
    [p => {p.propertyClips[0]!.tracks[1]!.keys[0]!.value = [1,1.5];}, /int32/],
    [p => {p.propertyClips[0]!.tracks[3]!.keys[0]!.value = [0,0,2147483648];}, /int32/],
    [p => {p.propertyClips[0]!.tracks[2]!.interpolation = 'linear';}, /step/],
    [p => {p.shaderGlobals.blue_code.value = [-2147483649,1,2,3];}, /int32/],
    [p => {p.shaderGlobals.blue_code = {type:'ivec3',value:[0,1,2]};}, /Global uniform 'blue_code'/],
    [p => {p.materialUniformOverrides[0]!.uniforms.show_green = [true,false];}, /bvec3 tuple/],
  ] : discrete ? [
    [p => {p.propertyClips[0].tracks[0].keys[0].value = 1;}, /bool/],
    [p => {p.propertyClips[0].tracks[1].keys[0].value = false;}, /int/],
    [p => {p.propertyClips[0].tracks[1].keys[0].value = 1.5;}, /int/],
    [p => {p.propertyClips[0].tracks[3].keys[0].value = 2147483648;}, /int/],
    [p => {p.propertyClips[0].tracks[1].interpolation = 'linear';}, /step/],
    [p => {p.shaderGlobals.blue_code.value = -2147483649;}, /int/],
    [p => {p.shaderGlobals.show_blue.value = 'true';}, /bool/],
    [p => {p.materialUniformOverrides[0].uniforms.green_code = [16777217];}, /int/],
    [p => {p.materialUniformOverrides[0].uniforms.show_green = 'false';}, /bool/],
  ] : [
    [p => {p.propertyClips[0].tracks[0].target.property = 'uniforms.missing';}, /not declared/],
    [p => {p.propertyClips[0].tracks[0].target.instance = 'fixed';}, /requires material scope/],
    [p => {delete p.propertyClips[0].tracks[1].target.instance;}, /requires instance scope/],
    [p => {p.propertyClips[0].tracks[1].target.instance = 'absent';}, /unknown model occurrence/],
    [p => {p.propertyClips[0].tracks[0].keys[0].value = [1,0];}, /vec3 tuple/],
    [p => {p.propertyClips[0].tracks[1].keys[0].value = [1];}, /binary32/],
    [p => {p.propertyClips[0].tracks[1].keys[0].value = 1e-100;}, /underflow/],
    [p => {p.materialUniformOverrides[0].uniforms = {tint:[1,0,0]};}, /requires material scope/],
  ];
  try {
    for (const [edit,pattern] of invalid) assert.throws(() => edited(edit),pattern);
    const uniforms = matrices ? {basis:[1,0,0,1]} : unsigned ? {epoch:-1} :
      vectors ? {show_red:[true,'false']} : discrete ? {show_red:1} : {level:.5};
    writeFileSync(material, JSON.stringify({...JSON.parse(originalMaterial),uniforms}));
    assert.throws(() => edited(() => {}), matrices ? /mat3 tuple/ : unsigned ? /uint32/ :
      discrete ? /bool/ : /instance.*(?:uniform|scope)|(?:uniform|scope).*instance/i);
  } finally {
    writeFileSync(path,original);
    writeFileSync(material,originalMaterial);
  }
}

try {
  const source = join(root,'source');
  cpSync(resolve(import.meta.dir, discrete || matrices ? '../examples/discrete-uniform' : '../examples/animated-uniform'),source,{recursive:true});
  if(vectors) useDiscreteVectors(source);
  if(matrices)useMatrices(source);
  if (sourceColor) {
    // Red and green interpolate in authored color space; the independent blue output
    // reads an unconverted alpha component and a raw color with conversion disabled.
    writeFileSync(join(source,'swatch.gdshader'),`shader_type spatial;
render_mode unshaded;
uniform vec3 tint : source_color = vec3(0.,0.,1.);
instance uniform float level = 1.;
uniform vec4 ink : source_color = vec4(0.5,0.,0.,0.25);
uniform vec3 raw : source_color, color_conversion_disabled = vec3(0.5);
uniform vec4 black : source_color;
void fragment() {
  ALBEDO = vec3(tint.rg * level,(ink.r + raw.r + ink.a) * black.a);
}`);
  }
  rejectInvalidTargets(source);
  const mats = (discrete || matrices ? ['swatch.material.json','control.material.json'] : ['swatch.material.json']).map(name => {
    const mat = join(source,name);
    return [mat,JSON.parse(readFileSync(mat,'utf8'))] as const;
  });
  const shader = readFileSync(join(source,'swatch.gdshader'));
  const runs = [];
  for (const ext of ['gdshader','shader']) {
    writeFileSync(join(source,`swatch.${ext}`),shader);
    for (const [mat, authored] of mats) writeFileSync(mat,JSON.stringify({...authored,shader:`swatch.${ext}`}));
    const dir = join(root,ext);
    mkdirSync(dir);
    const {files} = compileScenePackage(source,options);
    for (const [name, content] of files) {
      const path = join(dir,name);
      mkdirSync(dirname(path),{recursive:true});
      writeFileSync(path,content);
    }
  }
  // No author shader, graph or compiler access is needed to load/render these packs.
  rmSync(source, {recursive:true});
  for (const ext of ['gdshader','shader']) {
    const dir = join(root,ext);
    const manifest = join(dir,'app.manifest.json');

    const capabilities = JSON.parse(execute(resolve(player),'--check-manifest',manifest));
    assert.equal(capabilities.shaderUniformBindings,1);
    const actual = execute(resolve(probe),manifest,backend,dir,...(discrete ? ['--sample-discrete'] : []));
    console.log(actual.trim());
    const frames = Object.fromEntries(names.map(name => [name,readFileSync(join(dir,`${name}.tga`))])) as Record<typeof names[number],Buffer>;
    runs.push(frames);
    execute(resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,
      '--output',join(dir,'player.tga'));
    assert.deepEqual(readFileSync(join(dir,'player.tga')),frames.rest,'stock Player initial pixel parity');
    assert.deepEqual(frames.first,frames.rest,'first authored keys must match rest');
    assert.deepEqual(frames.held,frames.end,'clip endpoint must hold');
    assert.deepEqual(frames.replay,frames.first,'replay must reset to the first keys');
    const rest = rgb(frames.rest), half = rgb(frames.half), end = rgb(frames.end);
    if(sourceColor){
      // 0.5 sRGB -> 0.214041 linear; raw 0.5 and alpha 0.25 must not be converted.
      const blue=Math.round(255*(1.055*(0.21404114+.5+.25)**(1/2.4)-.055));
      assert.equal(rest[2]![0],255);
      for(const p of rest.concat(half,end)) assert(Math.abs(p[2]!-blue)<=1 && p[3]===255,JSON.stringify(p));
      assert(Math.abs(half[2]![0]!-128)<=1 && Math.abs(half[2]![1]!-128)<=1,JSON.stringify(half));
      assert.deepEqual(end[0],[0,0,rest[0]![2],255]);
      console.log(JSON.stringify({ext,rest,half,end}));
      continue;
    }
    if(matrices){
      assert.deepEqual(readFileSync(join(dir,'independent.tga')),frames.rest,'separate Run lost its matrix defaults');
      const srgb=(linear:number)=>linear === 0 ? 0 : 255*(1.055*linear**(1/2.4)-.055);
      for(const [pixels,red,blue] of [[rest,.25,.25],[half,.625,.5],[end,1,.75]] as const){
        const expected=[[red,.5,blue],[red,0,blue],[.25,1,blue]];
        for(let i=0;i<3;++i){
          assert.equal(pixels[i]![3],255);
          for(let channel=0;channel<3;++channel)
            assert(Math.abs(pixels[i]![channel]!-srgb(expected[i]![channel]!))<=1,JSON.stringify({pixels,expected}));
        }
      }
      console.log(JSON.stringify({ext,rest,half,end}));
      continue;
    }
    if (discrete) {
      const before = readFileSync(join(dir,'before.tga'));
      const boolean = rgb(readFileSync(join(dir,'boolean.tga')));
      assert.deepEqual(before,frames.rest,'no blending before the first discrete key');
      assert.deepEqual(readFileSync(join(dir,'independent.tga')),frames.rest,'a second Run did not keep its own globals');
      // .5 linear encodes to 188 in both hardware paths, .25 to 137 (±1 rounding).
      const expect = (pixels: number[][], channels: number[][]) => {
        for(let i=0;i<channels.length;i++) for(let c=0;c<4;c++) {
          const target=channels[i]![c]!, value=pixels[i]![c]!;
          assert(Math.abs(value-target) <= (target===188||target===137 ? 1 : 0), JSON.stringify({pixels,channels}));
        }
      };
      expect(rest,[[188,188,188,255],[188,0,188,255],[0,188,188,255]]);
      expect(half,[[255,255,255,255],[255,0,255,255],[0,188,255,255]]);
      expect(boolean,[[0,0,0,255],[0,0,0,255],[0,188,0,255]]);
      expect(end,[[0,0,137,255],[0,0,137,255],[0,188,137,255]]);
      console.log(JSON.stringify({ext,rest,half,boolean,end}));
      continue;
    }
    assert(rest.every(p => p[0]! > 64 && p[1] === 0 && p[2] === 0 && p[3] === 255), JSON.stringify(rest));
    assert(rest[0]![0] === rest[2]![0] && rest[0]![0]! > rest[1]![0]!, JSON.stringify(rest));
    assert(half.every(p => p[0]! > 0 && p[0] === p[1] && p[2] === 0 && p[3] === 255), JSON.stringify(half));
    assert(half[2]![0]! > half[0]![0]! && half[0]![0]! > half[1]![0]!, JSON.stringify(half));
    assert.deepEqual(end[0],[0,0,0,255]);
    assert(end.slice(1).every(p => p[0] === 0 && p[1]! > 64 && p[2] === 0 && p[3] === 255), JSON.stringify(end));
    assert(end[2]![1] === rest[2]![0] && end[1]![1] === rest[1]![0],JSON.stringify({rest,end}));
    console.log(JSON.stringify({ext,rest,half,end}));
  }
  for (const name of names) assert.deepEqual(runs[0]![name],runs[1]![name],`extensions differed at ${name}`);
} finally { rmSync(root,{recursive:true,force:true}); }
