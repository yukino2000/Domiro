// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { mkdtempSync, mkdirSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { compileScenePackage } from '../cli/app-pack';

const [player,renderer,probe,godot,glslang,glPlayer] = process.argv.slice(2).map(x => resolve(x));
assert(player && renderer && probe && godot && glslang,
  'usage: bun scripts/texture-blit-smoke.ts PLAYER RENDERER SHADER_UNIFORM_PROBE GODOT_DIRECTORY GLSLANG_DIRECTORY [GL_ONLY_PLAYER]');
const hash = (bytes: string|Uint8Array) => createHash('sha256').update(bytes).digest('hex');
function run(command: string[], expectError?: RegExp, env?: Record<string,string>) {
  const result=Bun.spawnSync(command,{timeout:40_000,env:{...process.env,...env}});
  const error=result.stderr.toString();
  if (expectError) {
    assert.notEqual(result.exitCode,0,command.join(' '));
    assert.match(error,expectError);
  } else assert.equal(result.exitCode,0,`${command.join(' ')}\n${error}`);
  return result.stdout.toString();
}
function image(r: number,g: number,b: number) {
  const bytes=Buffer.alloc(18+16*16*4);
  bytes[2]=2; bytes[12]=bytes[14]=16; bytes[16]=32; bytes[17]=0x28;
  for(let i=18;i<bytes.length;i+=4) { bytes[i]=b; bytes[i+1]=g; bytes[i+2]=r; bytes[i+3]=255; }
  return bytes;
}
function points(frame: Buffer, offsets = [-16,0,16]) {
  assert.equal(frame.readUInt16LE(12),192);
  assert.equal(frame.readUInt16LE(14),96);
  const colors = [28,96,164].map(center => offsets.map(dx => {
    const pixel=18+(192*48+center+dx)*4;
    return [frame[pixel+2],frame[pixel+1],frame[pixel],frame[pixel+3]];
  }));
  return colors;
}
function mipRed(frame: Buffer) {
  // The upper strip of the copy card explicitly samples the updated 1×1 mip.
  return frame[18+(192*26+164)*4+2]!;
}
function mipCrop(frame: Buffer, y: number) {
  return [140,164,180].map(x=>[...frame.subarray(18+(192*y+x)*4,22+(192*y+x)*4)]);
}
const root=mkdtempSync(join(tmpdir(),'domiro-texture-blit-'));
const source=join(root,'source');
try {
  mkdirSync(source);
  const put=(name: string, data: unknown)=>writeFileSync(join(source,name),fixtureBytes(data));
  const stamp=`shader_type texture_blit;
render_mode blend_add;
uniform sampler2D input_a : hint_blit_source0, filter_nearest, repeat_disable;
uniform sampler2D input_b : hint_blit_source1, filter_nearest, repeat_disable;
uniform float pulse = 0.25;
global uniform float gain;
vec4 sample_user(sampler2D s, vec2 uv) { return texture(s, uv); }
void blit() {
    bool pixel_center = FRAGCOORD.x >= 4.0 && FRAGCOORD.z == 1.0 && FRAGCOORD.w == 1.0;
    COLOR0 = vec4(sample_user(input_a, UV).r * pulse * gain * (pixel_center ? MODULATE.r : 0.0), 0.0, 0.0, 0.0);
    COLOR1 = vec4(0.0, texture(input_b, UV).g * 0.125, TIME * 0.125, 0.0);
}`;
  const copy=`shader_type texture_blit;
uniform sampler2D history : hint_blit_source0, filter_nearest_mipmap;
void blit() {
    if (UV.y < 0.25) { COLOR0 = textureLod(history, vec2(0.5), 4.0); }
    else { COLOR0 = textureLod(history, UV, UV.y > 0.58 ? 1.0 : 0.0); }
}`;
  writeFileSync(join(source,'copy.gdshader'),copy);
  const mipStamp=`shader_type texture_blit;
void blit() {
    // Mip-1 texel center x=4.5 maps to UV.x=6/7 only with the fractional viewport [1.5,5).
    COLOR0 = (FRAGCOORD.x < 5.0 && FRAGCOORD.y < 6.0 && UV.x > 0.85 && UV.x < 0.87)
        ? vec4(0.0, 0.0, 1.0, 1.0) : vec4(0.0, 1.0, 0.0, 1.0);
}`;
  for(const [file, rgb] of Object.entries({red:[255,0,0],green:[0,255,0],left:[12,14,17],middle:[12,14,17],right:[0,0,0]}))
    writeFileSync(join(source,`${file}.tga`),image(rgb[0]!,rgb[1]!,rgb[2]!));
  const cards=['left','middle','right'];
  for (const id of cards) {
    put(`${id}.material.json`,{format:'domiro.material/1',baseTexture:`${id}.tga`,
      baseSampler:{wrapS:'clampToEdge',wrapT:'clampToEdge',minFilter:'nearest',magFilter:'nearest'},
      fragment:{nodes:[{id:'rgb',op:'baseColor'}],output:'rgb'}});
    put(`${id}.mesh`,{format:'domiro.mesh/1',vertices:[{id:'bl',position:[-.58,-.58,0]},{id:'br',position:[.58,-.58,0]},
      {id:'tr',position:[.58,.58,0]},{id:'tl',position:[-.58,.58,0]}],faces:[{id:'face',material:`${id}.material.json`,corners:[
        {vertex:'bl',uv:[0,1]},{vertex:'tl',uv:[0,0]},{vertex:'tr',uv:[1,0]},{vertex:'br',uv:[1,1]}]}]});
    put(`${id}.model.json`,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
  }
  put('test.scene.json',{format:'domiro.scene/1',instances:cards.map((id,i)=>({id,model:`${id}.model.json`,transform:{translation:[(i-1)*68/48,0,0]}}))});
  put('change.action.json',{format:'domiro.action/1',id:'change',plan:{lane:'foreground',channels:[],root:{op:'emit',marker:'play'}}});
  const project={format:'domiro.project/1',application:{id:'domiro.test.texture-blit',entryScene:'test.scene.json'},
    display:{surfaces:[{id:'main',viewport:'desktop',layer:'regular',extent:{mode:'fixed',unit:'dip',width:192,height:96}}]},
    cameras:[{id:'view',projection:'orthographic',eye:[0,0,5],target:[0,0,0],up:[0,1,0],orthoHeight:2}],
    viewports:[{id:'desktop',camera:'view'}],
    actions:{sources:['change.action.json']},mcp:{tools:[{name:'change',action:'change',description:'Vary the shader uniform',
      inputSchema:{type:'object',properties:{},additionalProperties:false}}]},
    presentation:{bindings:[{action:'change',marker:'play',op:'property.play',clip:'change'}]},
    shaderGlobals:{gain:{type:'float',value:.8}},
    propertyClips:[{id:'change',duration:2,tracks:[{target:{textureBlit:'stamp',property:'uniforms.pulse'},keys:[
      {time:0,value:.25},{time:2,value:.75}]}]}],
    textureBlits:[{id:'stamp',shader:'',sources:['red.tga','green.tga'],targets:['left.tga','middle.tga'],rect:[4,0,8,16],modulate:[.5,1,1,1]},
      {id:'copy',shader:'copy.gdshader',sources:['left.tga'],targets:['right.tga'],rect:[0,0,16,16]}]};
  const options={shaderTools:{godotDirectory:godot,glslangDirectory:glslang}};
  const snapshots: Buffer[][] = [];
  const unavailable = join(root,'does-not-exist.json');
  const noDriver = {VK_DRIVER_FILES:unavailable,VK_ICD_FILENAMES:unavailable};
  for(const variant of ['gdshader','shader','empty-sources','mip-gdshader','mip-shader']) {
    const addMip=variant.startsWith('mip-');
    const ext=variant==='empty-sources'?'gdshader':variant.replace(/^mip-/,'');
    project.textureBlits[0]!.sources=variant==='empty-sources'?[]:['red.tga','green.tga'];
    project.textureBlits[0]!.shader=`stamp.${ext}`;
    writeFileSync(join(source,`stamp.${ext}`),stamp);
    const mipPass={id:'mipStamp',shader:`mipStamp.${ext}`,sources:[],targets:['left.tga'],rect:[3,4,7,8],targetMip:1};
    if (addMip) {
      writeFileSync(join(source,mipPass.shader),mipStamp);
      for (const level of [-1,1.5,5]) {
        put('domiro.project.json',{...project,textureBlits:[{...mipPass,targetMip:level}]});
        assert.throws(()=>compileScenePackage(source,options),/targetMip/);
      }
    }
    const [stampPass,copyPass]=project.textureBlits;
    put('domiro.project.json',{...project,textureBlits:addMip?[stampPass,mipPass,copyPass]:project.textureBlits});
    const {files}=compileScenePackage(source,options);
    const dest=join(root,variant);
    for(const [path,data] of files) {
      const output=join(dest,path); mkdirSync(dirname(output),{recursive:true}); writeFileSync(output,data);
    }
    const exported=join(root,`${ext}-source-unavailable`);
    renameSync(source,exported);
    try {
      const manifest=join(dest,'app.manifest.json'), contents=readFileSync(manifest), scene=join(dest,'scene.render');
      const pack=JSON.parse(contents.toString());
      const out=join(dest,'player.tga'), frame=join(dest,'renderer.tga');
      const playerArgs=[player,'--render-manifest',manifest,'--backend','gpu','--gpu-backend','vulkan','--output',out];
      const renderArgs=[renderer,'--gpu','--scene','--gpu-backend','vulkan',scene,frame,'192','96'];
      const capabilities=JSON.parse(run([player,'--check-manifest',manifest],undefined,noDriver));
      assert.equal(capabilities.textureBlitShader,1);
      if(glPlayer) run([glPlayer,'--check-manifest',manifest],/texture_blit shader requires a Vulkan Player build/,noDriver);
      run(playerArgs);
      run(renderArgs);
      const rest=readFileSync(out);
      assert.deepEqual(readFileSync(frame),rest,'actual Player and standalone Renderer must agree');
      const hardware=run([probe,manifest,'vulkan',dest,'--sample-shader-time']);
      const [base,first,half,end,held,replay,time,timeHeld]=['rest','first','half','end','held','replay','time','time-held']
        .map(x=>readFileSync(join(dest,`${x}.tga`)));
      snapshots.push([base,first,half,end,held,replay,time,timeHeld]);
      assert.deepEqual(base,rest);
      assert.deepEqual(base,first,'unchanged presentation must not accumulate additive draw');
      assert.deepEqual(end,held,'another presentation must not rerun an unchanged additive draw');
      const rgb=points(rest), middle=points(half!), final=points(end!), replayed=points(replay!);
      const [[leftOutside,leftInside,leftFar],[midOutside,midInside,midFar],[copyOutside,copyInside,copyFar]]=rgb;
      assert.deepEqual(leftOutside,leftFar); assert.deepEqual(midOutside,midFar); assert.deepEqual(midOutside,leftOutside);
      assert.deepEqual([copyOutside,copyInside,copyFar],[leftOutside,leftInside,leftFar],'later pass sees first target, not its seed');
      assert(leftInside[0]!>leftOutside[0]! && leftInside[1]===leftOutside[1]);
      assert(midInside[1]!>midOutside[1]! && midInside[0]===midOutside[0]);
      for (const pixels of [middle,final,replayed]) {
        assert.deepEqual(pixels[0]![0],leftOutside); assert.deepEqual(pixels[1]![0],midOutside);
        assert.deepEqual(pixels[0],pixels[2]);
      }
      assert(middle[0]![1]![0]!>leftInside[0]! && final[0]![1]![0]!>middle[0]![1]![0]! && replayed[0]![1]![0]!>final[0]![1]![0]!,
        'animated values must accumulate into the retained destination, even on replay');
      const mip=[rest,half,end,replay].map(mipRed);
      assert(mip[0]!>leftOutside[0]! && mip[0]!<leftInside[0]! &&
        mip[0]!<mip[1]! && mip[1]!<mip[2]! && mip[2]!<mip[3]!,`retained mip: ${mip}`);
      assert.deepEqual(time,timeHeld,'constant TIME must not schedule a duplicate write');
      const timeSample=points(time!)[1]!;
      assert.deepEqual(timeSample[0],midOutside);
      assert(replayed[1]![1]![2]===midOutside[2] && timeSample[1]![2]!>midOutside[2]!, 'TIME alone must schedule and affect the blit');
      if (addMip) {
        const reference=snapshots[0]![0]!;
        const [leftTexel,written,rightTexel]=mipCrop(rest,57);
        const [leftReference,seed,rightReference]=mipCrop(reference,57);
        assert.deepEqual(leftTexel,leftReference,'left neighbor must survive the fractional viewport');
        assert.deepEqual(rightTexel,rightReference,'right neighbor must survive the fractional viewport');
        assert.notDeepEqual(written,seed);
        assert.deepEqual(written,[255,0,0,255],'next pass must read authored blue from mip 1');
        assert.deepEqual(mipCrop(rest,66),mipCrop(reference,66),'mip-1 row below the rect must remain unchanged');
        assert.deepEqual(points(rest),points(reference),'mip-zero material and explicit LOD-zero sampling must be unchanged');
        assert.equal(mipRed(rest),mipRed(reference),'mip 4 must not be regenerated by a direct mip-1 write');
        assert.deepEqual(half,snapshots[0]![2],'a later default/base write must regenerate the whole chain');
        console.log(JSON.stringify({variant,targetMip:1,baseRect:[3,4,7,8],read:written,before:seed,
          leftTexel,rightTexel,mip0:mipCrop(rest,48),mip4:mipRed(rest)}));
      }
      run([renderer,'--gpu','--scene','--gpu-backend','opengl',scene,frame,'192','96'],/texture_blit.*Vulkan|OpenGL.*not supported/i);
      run(renderArgs.map(arg=>arg==='vulkan'?'auto':arg),/Vulkan|ICD/i,noDriver);
      const texture=join(dest,pack.shaderPrograms.textures[0]);
      const bytes=readFileSync(texture); const changed=Buffer.from(bytes); changed[18]^=1;
      writeFileSync(texture,changed);
      run([player,'--check-manifest',manifest],/shader texture SHA-256 mismatch/,noDriver);
      run(renderArgs,/shader texture SHA-256 mismatch/,noDriver);
      writeFileSync(texture,bytes);
      pack.shaderPrograms.textures.shift();
      const undeclared=JSON.stringify(pack);
      writeFileSync(manifest,undeclared);
      run(renderArgs,/not in authorized package snapshot/,noDriver);
      Object.assign(pack,JSON.parse(contents.toString()));
      writeFileSync(manifest,contents);
      const authoredScene=readFileSync(scene,'utf8');
      if (addMip) {
        const invalid=authoredScene.replace(/^(texture_blit mipStamp [^\n]+) mip 1$/m,'$1 mip 5');
        assert.notEqual(invalid,authoredScene);
        writeFileSync(scene,invalid);
        run(renderArgs,/scene SHA-256 mismatch/,noDriver);
        pack.shaderPrograms.sceneSha256=hash(invalid);
        const resealed=JSON.stringify(pack);
        writeFileSync(manifest,resealed);
        run([player,'--check-manifest',manifest],/target mip exceeds the drawable mip chain/,noDriver);
        run(renderArgs,/target mip exceeds the drawable mip chain/,noDriver);
        Object.assign(pack,JSON.parse(contents.toString()));
        writeFileSync(manifest,contents);
      }
      const alias=authoredScene.replace(/^(texture_blit stamp [^\n]+)$/m,line=>{
        const fields=line.split(' '); fields[11]=fields[16]!; return fields.join(' ');
      });
      writeFileSync(scene,alias);
      run(renderArgs,/scene SHA-256 mismatch/);
      const duplicate=authoredScene.replace(/^texture_blit stamp [^\n]+$/m,line=>{
        const fields=line.split(' '); fields[17]=fields[16]!; return fields.join(' ');
      });
      for (const invalid of [alias,duplicate]) {
        writeFileSync(scene,invalid);
        pack.shaderPrograms.sceneSha256=hash(invalid);
        const resealed=JSON.stringify(pack);
        writeFileSync(manifest,resealed);
        run(renderArgs,/duplicate targets or source\/target feedback/,noDriver);
      }
      console.log(JSON.stringify({ext,hardware:hardware.trim(),rest:rgb,half:middle,end:final,replay:replayed,mip,timeSample,frame:hash(rest)}));
    } finally { renameSync(exported,source); }
  }
  assert.deepEqual(snapshots[0],snapshots[1],'shader extensions must produce the same retained update sequence');
  // Stamp reads only red from slot 0 and green from slot 1: white defaults must match both bound inputs.
  assert.deepEqual(snapshots[2],snapshots[0],'all unbound blit sources must sample white across animated draws');
  assert.deepEqual(snapshots[3],snapshots[4],'mip target sequence must match between both shader suffixes');

  // Distinguish Godot's UNORM blend of pre-encoded sRGB, raw blit sampling,
  // decoded material sampling, real half-float HDR and full-float precision.
  const mixSource=`shader_type texture_blit;
render_mode blend_mix;
void blit() { COLOR0 = vec4(0.25, 0.0, 0.0, 0.5); }`;
  const halfSource=`shader_type texture_blit;
void blit() { COLOR0 = vec4(2.5, 0.0, 0.0, 1.0); }`;
  const fullSource=`shader_type texture_blit;
uniform sampler2D seed : hint_blit_source0;
void blit() { COLOR0 = vec4(texture(seed, UV).r + 0.1254, 0.0, 0.0, 1.0); }`;
  const measureSource=`shader_type texture_blit;
uniform sampler2D srgb : hint_blit_source0;
uniform sampler2D linear : hint_blit_source1;
uniform sampler2D full_hdr : hint_blit_source2, filter_linear_mipmap;
uniform sampler2D half_hdr : hint_blit_source3, filter_linear_mipmap;
void blit() {
    vec4 encoded = texture(srgb, UV);
    float full = textureLod(full_hdr, UV, 4.0).r;
    float half_r = textureLod(half_hdr, UV, 1.0).r;
    float evidence = abs(full - 3.2504) < 0.0001 && abs(encoded.a - 0.5) < 0.004 ? (full + half_r) / 8.0 : 0.0;
    COLOR0 = vec4(encoded.r, texture(linear, UV).r, evidence, 1.0);
}`;
  for (const name of ['seed','full','half']) writeFileSync(join(source,`${name}.tga`),image(64,0,0));
  const textureBlitFormats = [
    {texture:'left.tga',format:'rgba8_srgb',initialColor:[0,0,0,0]},
    {texture:'middle.tga',format:'rgba8',initialColor:[0,0,0,0]},
    {texture:'seed.tga',format:'rgbaf',initialColor:[3.125,0,0,1]},
    {texture:'full.tga',format:'rgbaf'},
    {texture:'half.tga',format:'rgbah'},
  ];
  const formatFrames: Buffer[]=[];
  for (const ext of ['gdshader','shader']) {
    for (const [name,code] of Object.entries({mix:mixSource,half:halfSource,full:fullSource,measure:measureSource}))
      writeFileSync(join(source,`${name}.${ext}`),code);
    const formatProject={format:project.format,application:project.application,display:project.display,
      cameras:project.cameras,viewports:project.viewports,textureBlitFormats,textureBlits:[
        {id:'srgb',shader:`mix.${ext}`,sources:[],targets:['left.tga'],rect:[0,0,16,16]},
        {id:'linear',shader:`mix.${ext}`,sources:[],targets:['middle.tga'],rect:[0,0,16,16]},
        {id:'floatWrite',shader:`full.${ext}`,sources:['seed.tga'],targets:['full.tga'],rect:[0,0,16,16]},
        {id:'halfMip',shader:`half.${ext}`,sources:[],targets:['half.tga'],rect:[4,0,8,16],targetMip:1},
        {id:'measure',shader:`measure.${ext}`,sources:['left.tga','middle.tga','full.tga','half.tga'],targets:['right.tga'],rect:[0,0,16,16]},
      ]};
    const rejectFormat=(formats: unknown, error: RegExp, blits: unknown=formatProject.textureBlits)=>{
      put('domiro.project.json',{...formatProject,textureBlitFormats:formats,textureBlits:blits});
      assert.throws(()=>compileScenePackage(source,options),error);
    };
    rejectFormat([{texture:'left.tga',format:'bc7'}],/expected rgba8/);
    rejectFormat([...textureBlitFormats,textureBlitFormats[0]],/unused or duplicate/);
    rejectFormat([{texture:'left.tga',format:'rgbah',initialColor:[70000,0,0,1]}],/within the target format/);
    rejectFormat(textureBlitFormats,/same drawable format/,[
      {...formatProject.textureBlits[0],targets:['left.tga','middle.tga']},...formatProject.textureBlits.slice(1),
    ]);
    put('domiro.project.json',formatProject);
    const {files}=compileScenePackage(source,options);
    const dest=join(root,`formats-${ext}`);
    for(const [path,data] of files) {
      const output=join(dest,path); mkdirSync(dirname(output),{recursive:true}); writeFileSync(output,data);
    }
    const exported=join(root,`${ext}-source-unavailable`);
    renameSync(source,exported);
    try {
      const manifest=join(dest,'app.manifest.json'), scene=join(dest,'scene.render'), stock=join(dest,'player.tga'), frame=join(dest,'renderer.tga');
      const exact=readFileSync(manifest), pack=JSON.parse(exact.toString());
      const native=[renderer,'--gpu','--scene','--gpu-backend','vulkan',scene,frame,'192','96'];
      run([player,'--check-manifest',manifest],undefined,noDriver);
      run([player,'--render-manifest',manifest,'--backend','gpu','--gpu-backend','vulkan','--output',stock]);
      run(native);
      const data=readFileSync(stock);
      assert.deepEqual(readFileSync(frame),data,'typed formats differ across stock Player and Renderer');
      formatFrames.push(data);
      // Farther from the mip-1 rect than one linear filter footprint.
      const [srgb,linear,readback]=points(data,[-22,0,22]);
      const toSrgb=(x: number)=>Math.round(255*(x<=.0031308?12.92*x:1.055*x**(1/2.4)-.055));
      const rawSrgb=Math.round(toSrgb(.25)*.5)/255, rawLinear=Math.round(255*.125)/255;
      const expected=[
        [Math.round(rawSrgb*255),0,0],
        [toSrgb(rawLinear),0,0],
        [toSrgb(rawSrgb),toSrgb(rawLinear),toSrgb((3.2504+2.5)/8)],
      ];
      const measured=[srgb![1]!,linear![1]!,readback![1]!];
      measured.forEach((p,i)=>expected[i]!.forEach((c,j)=>assert(Math.abs(p[j]!-c)<=1,
        `unexpected ${ext} typed drawable pixels: ${JSON.stringify({measured,expected})}`)));
      assert.equal(readback![0]![2],readback![2]![2]);
      assert(Math.abs(readback![0]![2]!-toSrgb((3.2504+.25098)/8))<=1,'HDR mip neighbours must retain half-float TGA seed');
      console.log(JSON.stringify({ext,formats:measured,typedNeighbor:readback![0],frame:hash(data)}));
      const authored=readFileSync(scene,'utf8');
      const changed=authored.replace(/(drawable_format \d+ )rgba8_srgb/,'$1bc7');
      assert.notEqual(changed,authored);
      writeFileSync(scene,changed);
      run(native,/scene SHA-256 mismatch/,noDriver);
      pack.shaderPrograms.sceneSha256=hash(changed);
      const resealed=JSON.stringify(pack);
      writeFileSync(manifest,resealed);
      run([player,'--check-manifest',manifest],/unknown texture_blit drawable format/,noDriver);
      run(native,/unknown texture_blit drawable format/,noDriver);
      writeFileSync(manifest,exact); writeFileSync(scene,authored);
      const texture=join(dest,pack.shaderPrograms.textures[0]);
      const bytes=readFileSync(texture); bytes[18]^=1; writeFileSync(texture,bytes);
      run(native,/shader texture SHA-256 mismatch/,noDriver);
    } finally { renameSync(exported,source); }
  }
  assert.deepEqual(formatFrames[0],formatFrames[1],'typed drawable outputs differ across shader suffixes');

  // Six horizontal regions exercise the actual attachment blend states; the
  // second blit presents RGB and alpha from each of four distinct attachments.
  const modes=['disabled','mix','add','sub','mul','premul_alpha'] as const;
  const attachments=Array.from({length:4},(_,i)=>`blend${i}.tga`);
  const dst=[128,120,96,160], src=attachments.map((_,i)=>[24+i*8,18+i*6,44-i*6,64+i*9]);
  for(const texture of attachments) writeFileSync(join(source,texture),image(0,0,0));
  writeFileSync(join(source,'swatch-coordinate.gdshaderinc'),
    'vec2 swatch_coordinate(vec2 uv) { return vec2((floor(uv.x*6.0)*2.0+0.5)/16.0,0.5); }\n');
  const display=`shader_type texture_blit;
#include "swatch-coordinate.gdshaderinc"
${attachments.map((_,i)=>`uniform sampler2D buf${i} : hint_blit_source${i}, filter_nearest;`).join('\n')}
uniform sampler2D soft0 : hint_blit_source0, filter_linear, repeat_disable;
uniform sampler2D wrap0 : hint_blit_source0, filter_nearest, repeat_enable;
void blit() {
    vec2 p=swatch_coordinate(UV);
    vec4 v=texture(buf0,p);
    if (UV.y>=0.75) v=texture(buf3,p);
    else if (UV.y>=0.5) v=texture(buf2,p);
    else if (UV.y>=0.25) v=texture(buf1,p);
    COLOR0=vec4(fract(UV.y*4.0)<0.5 ? v.rgb : vec3(v.a),1.0);
    // Slot zero, three independent sampler states. Shared state cannot pass both.
    if (abs(texture(soft0,vec2(0.125,0.5)).r-63.0/255.0)>1.5/255.0 ||
        abs(texture(wrap0,vec2(1.03125,0.5)).r-24.0/255.0)>1.5/255.0) COLOR0=vec4(1,0,1,1);
}`;
  let firstBlendFrame:Buffer|undefined;
  for(const ext of ['gdshader','shader']) {
    const passes=modes.map((mode,i)=>{
      const shader=`mode${i}.${ext}`;
      writeFileSync(join(source,shader),`shader_type texture_blit;\nrender_mode blend_${mode};\nvoid blit(){\n`+
        src.map((c,j)=>`COLOR${j}=vec4(${c.map(x=>`${x}.0`).join(',')})/255.0;`).join('\n')+'\n}');
      return {id:`mode${i}`,shader,sources:[] as string[],targets:attachments,rect:[i*2,0,2,16]};
    });
    writeFileSync(join(source,`inspect.${ext}`),display);
    passes.push({id:'inspect',shader:`inspect.${ext}`,sources:attachments,targets:['right.tga'],rect:[0,0,16,16]});
    put('domiro.project.json',{format:project.format,application:project.application,display:project.display,
      cameras:project.cameras,viewports:project.viewports,textureBlits:passes,
      textureBlitFormats:attachments.map(texture=>({texture,format:'rgba8',initialColor:dst.map(x=>x/255)}))});
    const dest=join(root,`blend-${ext}`);
    for(const [path,data] of compileScenePackage(source,options).files) {
      const output=join(dest,path); mkdirSync(dirname(output),{recursive:true}); writeFileSync(output,data);
    }
    const hidden=join(root,'blend-source-unavailable');
    renameSync(source,hidden);
    try {
      const manifest=join(dest,'app.manifest.json'), out=join(dest,'blends.tga');
      run([player,'--render-manifest',manifest,'--backend','gpu','--gpu-backend','vulkan','--output',out]);
      const frame=readFileSync(out);
      const standalone=join(dest,'blends-renderer.tga');
      run([renderer,'--gpu','--scene','--gpu-backend','vulkan',
        join(dest,'scene.render'),standalone,'192','96']);
      assert.deepEqual(readFileSync(standalone),frame,'independent sampler/multiple attachment output differs by executable');
      const srgb=(v:number)=>{const x=Math.min(255,Math.max(0,Math.round(v)))/255;
        return Math.round(255*(x<=.0031308?12.92*x:1.055*x**(1/2.4)-.055));};
      for(const [m,mode] of modes.entries()) for(const [j,c] of src.entries()) {
        const expected=c.map((s,k)=>{const d=dst[k]!, a=c[3]!/255;
          switch(mode) {
            case 'disabled':return s; case 'mix':return (k===3?s:s*a)+d*(1-a);
            case 'add':return s+d; case 'sub':return d-s; case 'mul':return s*d/255;
            case 'premul_alpha':return s+d*(1-a);
          }});
        for(const alpha of [false,true]) {
          const x=Math.floor(136.16+55.68*(m+.5)/6), y=Math.floor(20.16+55.68*(j+(alpha ? 0.75 : 0.25))/4);
          const pixel=18+4*(192*y+x);
          for(let k=0;k<3;k++) assert(Math.abs(frame[pixel+2-k]!-srgb(expected[alpha?3:k]!))<=2,
            `${ext} blend_${mode} COLOR${j} ${alpha?'alpha':`rgb[${k}]`} at ${x},${y}: ${frame[pixel+2-k]} vs ${srgb(expected[alpha?3:k]!)}`);
        }
      }
      if(firstBlendFrame) assert.deepEqual(frame,firstBlendFrame); else firstBlendFrame=frame;
      console.log(JSON.stringify({ext,blendModes:modes.length,attachments:4,rgbaCases:24,frame:hash(frame)}));
      if(ext==='gdshader') {
        // Keep package IDs and scene digest consistent so this reaches the native
        // metadata validator, rather than failing an earlier content hash check.
        const pack=JSON.parse(readFileSync(manifest,'utf8'));
        const programs:string[]=pack.shaderPrograms.programs;
        const name=programs.find(path=>/^meta source_include_sha256 /m.test(readFileSync(join(dest,path),'utf8')));
        assert(name,'missing provenance for active #include');
        const original=readFileSync(join(dest,name),'utf8'), index=programs.indexOf(name);
        const scene=join(dest,'scene.render'), before=readFileSync(scene,'utf8');
        const cases: [string,RegExp][]=[
          [original.replace(/^(meta source_include_sha256 )[a-f0-9]{64}$/m,'$1invalid'),/invalid shader include snapshot SHA-256/],
          [original.replace(/^meta input02 /m,'meta input12 '),/mixed or incomplete texture_blit input bindings/],
          [original.replace(/^meta input00 \d:/m,'meta input00 4:'),/unknown texture_blit shader metadata/],
        ];
        for(const [program,diagnostic] of cases) {
          assert.notEqual(program,original);
          const changed=`shader-${hash(program)}.dsh`;
          writeFileSync(join(dest,changed),program);
          const after=before.replaceAll(name,changed); assert.notEqual(before,after);
          writeFileSync(scene,after);
          programs[index]=changed;
          pack.shaderPrograms.sceneSha256=hash(after);
          writeFileSync(manifest,JSON.stringify(pack));
          run([player,'--check-manifest',manifest],diagnostic,noDriver);
        }
      }
    } finally { renameSync(hidden,source); }
  }
} finally {
  rmSync(root,{recursive:true,force:true});
}
