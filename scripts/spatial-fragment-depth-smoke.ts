// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,unlinkSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player,probe,godot,glslang,...backends]=process.argv.slice(2);
assert(player && probe && godot && glslang && backends.length &&
  backends.every(x=>x==='vulkan' || x==='opengl'),
  'usage: bun scripts/spatial-fragment-depth-smoke.ts PLAYER PROBE GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const out=mkdtempSync(join(os.tmpdir(),'domiro-spatial-fragment-depth-'));
const source = join(out,'author');
mkdirSync(source);
const written:string[]=[];
const serialize=(v:object|string)=>typeof v==='string'?v:fixtureBytes(v);
function put(name:string,v:object|string) {
  const p=join(source,name); writeFileSync(p,serialize(v),{flag:'wx'}); written.push(p);
}
function change(name:string,v:object|string) {
  const p=join(source,name); assert(written.includes(p)); writeFileSync(p,serialize(v));
}
function cleanup(){ while(written.length) unlinkSync(written.pop()!); }
const marker={format:'domiro.project/1',application:{id:'domiro.conformance.fragment-depth',entryScene:'fragment-depth.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:240,height:160}}]},
  cameras:[{id:'front',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:4,near:1,far:11}],
  viewports:[{id:'view',camera:'front'}]};
const header='shader_type spatial;\nrender_mode unshaded, cull_disabled;\n';
const shader=header+`void fragment() {
    ALBEDO = vec3(1.0, 0.0, 0.0);
    if (UV.x > 0.9) DEPTH = -1.0;
    else if (UV.x > 0.1) DEPTH = 0.75 - abs(UV.x - 0.5) * 0.70;
}`;
const flat=header+'void fragment() { ALBEDO = vec3(1.0, 0.0, 0.0); }';
const depthReader=header+`uniform sampler2D depth_input : hint_depth_texture, filter_nearest, repeat_disable;
void fragment() { ALBEDO = vec3(texture(depth_input, SCREEN_UV).r); ALPHA = 1.0; }`;
function quad(name:string,x:number,y:number,program:string) {
  const stem=`fragment-depth-${name}`;
  put(`${stem}.material.json`,{format:'domiro.material/1',shader:program});
  const p=[[-x,-y,0],[x,-y,0],[x,y,0],[-x,y,0]], uv=[[0,0],[1,0],[1,1],[0,1]];
  put(`${stem}.mesh`,{format:'domiro.mesh/1',vertices:p.map((position,i)=>({id:`v${i}`,position})),
    faces:[[0,1,2],[0,2,3]].map((f,i)=>({id:`t${i}`,material:`${stem}.material.json`,
      corners:f.map(index=>({vertex:`v${index}`,uv:uv[index],normal:[0,0,1]}))}))});
  put(`${stem}.model.json`,{format:'domiro.model/1',meshes:[`${stem}.mesh`]});
}
const instance=(id:string,model:string,y:number,z:number)=>({id,model:`fragment-depth-${model}.model.json`,transform:{translation:[0,y,z]}});
const bg=instance('backing','backing',0,-1);
const cards=[instance('card-upper','upper',.8,0),instance('card-lower','lower',-.8,0)];
const rods=[instance('rod-upper','rod',.8,.5),instance('rod-lower','rod',-.8,.5)];
const reader=instance('reader','reader',0,3);
const scene=(instances:object[])=>({format:'domiro.scene/1',instances});
function pack(name:string,instances:object[]) {
  change('fragment-depth.scene.json',scene(instances));
  const packed=compileScenePackage(source,{shaderTools});
  const wire=Buffer.from(packed.files.get('scene.render')!).toString();
  const tags=wire.split('\n').filter(l=>l.endsWith(' FRAGMENT_DEPTH'));
  if (name.startsWith('flat')) assert.equal(tags.length,0);
  else {
    assert.equal(tags.length,2);
    assert.equal(tags[0]!.match(/\bshader-[a-f0-9]{64}\.dsh\b/)?.[0],tags[1]!.match(/\bshader-[a-f0-9]{64}\.dsh\b/)?.[0]);
  }
  const dir=join(out,name), manifest=join(dir,'app.manifest.json');
  for (const [path,content] of packed.files) {
    assert(!/\.(gdshader|shader|gdshaderinc)$/.test(path));
    const file=join(dir,path); mkdirSync(dirname(file),{recursive:true}); writeFileSync(file,content);
  }
  return {name,manifest};
}
function sample(tga:Buffer,x:number,y:number) {
  const depth=tga[16]!/8, h=tga.readUInt16LE(14), w=tga.readUInt16LE(12);
  assert.equal(w,240); assert.equal(h,160); assert.equal(depth,4); assert.equal(tga[2],2);
  const row=tga[17]!&0x20 ? y : h-1-y;
  const i=18+tga[0]!+(row*w+x)*depth;
  return [tga[i+2],tga[i+1],tga[i],tga[i+3]];
}
const srgb=(v:number)=>Math.round(255*(1.055*Math.pow(v,1/2.4)-.055));
try {
  put('domiro.project.json',marker);
  put('fragment-depth.scene.json',{});
  put('fragment-depth-upper.shader',shader);
  put('fragment-depth-lower.gdshader',shader);
  put('fragment-depth-rod.shader',header+'void fragment() { ALBEDO=vec3(0.0,1.0,0.0); }');
  put('fragment-depth-backing.shader',header+'void fragment() { ALBEDO=vec3(0.0,0.0,1.0); }');
  put('fragment-depth-reader.shader',depthReader);
  quad('upper',2.2,.39,'fragment-depth-upper.shader'); quad('lower',2.2,.39,'fragment-depth-lower.gdshader');
  quad('rod',2.55,.10,'fragment-depth-rod.shader'); quad('backing',2.85,1.96,'fragment-depth-backing.shader');
  quad('reader',2.84,1.95,'fragment-depth-reader.shader');
  const packages=[pack('rod-first',[bg,...rods,...cards]),pack('card-first',[...cards,bg,...rods]),
    pack('depth-reader',[bg,...rods,...cards,reader])];
  change('fragment-depth.scene.json',scene([bg,...rods,{...cards[0],castShadow:true},cards[1]]));
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/fragment DEPTH.*castShadow/i);
  change('fragment-depth.scene.json',scene([bg,...rods,...cards]));
  change('domiro.project.json',{...marker,rendering:{temporalAA:true}});
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/fragment DEPTH.*temporalAA/i);
  change('domiro.project.json',marker);
  change('fragment-depth-upper.shader',shader.replace('ALBEDO =','ALPHA=1.0; ALBEDO ='));
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/DEPTH.*(?:ALPHA|opaque)|(?:ALPHA|opaque).*DEPTH/i);
  change('fragment-depth-upper.shader',flat); change('fragment-depth-lower.gdshader',flat);
  packages.push(pack('flat',[bg,...rods,...cards]),pack('flat-card-first',[...cards,bg,...rods]));
  if (process.env.DOMIRO_FRAGMENT_DEPTH_PACK_ONLY==='1') console.log(`Packed ${out}`);
  else {
    cleanup();
    const baseline=new Map<string,Buffer>();
    for (const backend of backends) for (const {name,manifest} of packages) {
      const tga=join(out,`${backend}-${name}.tga`), expected=join(out,`${backend}-${name}-probe.tga`);
      const args=[resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',tga];
      const stock=Bun.spawnSync(args,{timeout:60_000});
      assert.equal(stock.exitCode,0,`${backend} ${name}\n${stock.stdout}\n${stock.stderr}`);
      assert.match(stock.stderr.toString(),new RegExp(`^backend=${backend}$`,'m'));
      assert.match(stock.stderr.toString(),/^known_software=no$/m); assert.match(stock.stderr.toString(),/^fallback_reason=$/m);
      const image=readFileSync(tga);
      if (name==='depth-reader') {
        for (const y of [48,112]) for (const [x,dy,depth] of [[120,0,.748],[66,0,.55],[174,0,.55],[43,-9,.4]]) {
          const rgba=sample(image,x!,y+dy!);
          assert(rgba.slice(0,3).every(c=>Math.abs(c!-srgb(depth!))<=1) && rgba[3]===255,
            `${backend} sampled opaque device depth at ${x},${y}: ${rgba}`);
        }
        console.log(`${backend} depth snapshot: center ${sample(image,120,48)}, rod ${sample(image,66,48)}, hole ${sample(image,43,39)}`);
      } else {
        const witness=Bun.spawnSync([resolve(probe),manifest,backend,name,expected],{timeout:60_000});
        assert.equal(witness.exitCode,0,`${backend} ${name}\n${witness.stdout}\n${witness.stderr}`);
        assert.deepEqual(image,readFileSync(expected));
        if (name==='rod-first' || name==='flat') baseline.set(`${backend}/${name}`,image);
        else assert.deepEqual(image,baseline.get(`${backend}/${name==='card-first'?'rod-first':'flat'}`));
        console.log(`${backend} ${name}: ${witness.stdout.toString().trim()}; stock and retained exact`);
      }
    }
  }
} finally {
  cleanup();
  if (process.env.DOMIRO_KEEP_FRAGMENT_DEPTH==='1' || process.env.DOMIRO_FRAGMENT_DEPTH_PACK_ONLY==='1') console.log(`Retained ${out}`);
  else rmSync(out,{recursive:true,force:true});
}
