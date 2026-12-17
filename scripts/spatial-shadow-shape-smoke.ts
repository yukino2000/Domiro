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
  'usage: bun scripts/spatial-shadow-shape-smoke.ts PLAYER PROBE GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const out=mkdtempSync(join(os.tmpdir(),'domiro-spatial-shadow-shape-'));
const source = join(out,'author');
mkdirSync(source);
const written:string[]=[];
const json=(v:object|string)=>typeof v==='string'?v:fixtureBytes(v);
function put(name:string,v:object|string) {
  const p=join(source,name); writeFileSync(p,json(v),{flag:'wx'}); written.push(p);
}
function change(name:string,v:object|string) {
  const p=join(source,name); assert(written.includes(p)); writeFileSync(p,json(v));
}
function cleanup(){ while(written.length) unlinkSync(written.pop()!); }
const marker={format:'domiro.project/1',application:{id:'domiro.conformance.shadow-shape',entryScene:'pass-shape.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:240,height:160}}]},
  cameras:[{id:'front',projection:'orthographic',eye:[0,0,9],target:[0,0,0],up:[0,1,0],orthoHeight:4}],
  viewports:[{id:'view',camera:'front'}]};
const shader=`shader_type spatial;
render_mode unshaded, cull_disabled;
uniform float shift = 0.0;
bool shadow_geometry() { return IN_SHADOW_PASS; }
void vertex() {
  if (shadow_geometry()) { VERTEX.x = VERTEX.x * 1.4 + 5.5 + shift + TIME * 0.5; UV.x = 1.0 - UV.x; }
}
void fragment() {
  if (IN_SHADOW_PASS && UV.x > 0.5) discard;
  ALBEDO = IN_SHADOW_PASS ? vec3(0.0,1.0,0.0) : vec3(1.0,0.0,1.0);
}`;
const quad=(name:string,x:number,y:number,material?:string)=>{
  const p=[[-x,-y,0],[x,-y,0],[x,y,0],[-x,y,0]], uv=[[0,0],[1,0],[1,1],[0,1]];
  put(`pass-${name}.mesh`,{format:'domiro.mesh/1',vertices:p.map((position,i)=>({id:`v${i}`,position})),faces:[[0,1,2],[0,2,3]].map((f,i)=>({id:`t${i}`,material,
    corners:f.map(index=>({vertex:`v${index}`,uv:uv[index],normal:[0,0,1]}))}))});
  put(`pass-${name}.model.json`,{format:'domiro.model/1',meshes:[`pass-${name}.mesh`]});
};
try {
  put('domiro.project.json',marker);
  put('pass-shape.scene.json',{});
  quad('receiver',2.9,.75);
  for (const [name,extension] of [['upper','shader'],['lower','gdshader']] as const) {
    put(`pass-${name}.${extension}`,shader);
    const material=`pass-${name}.material.json`;
    put(material,{format:'domiro.material/1',shader:`pass-${name}.${extension}`});
    quad(name,.44,.23,material);
  }
  const lightTypes=['directional','omni','spot'] as const;
  const manifests: {type: typeof lightTypes[number]; manifest: string}[]=[];
  for (const type of lightTypes) {
    const directional=type==='directional', y=directional?.55:1.1;
    const light=directional?{id:'key',type,direction:[.8,0,.6],shadows:true}:
      {id:'key',type,position:[8,0,6],range:14,decay:0,intensity:3,shadows:true,
        ...(type==='spot'?{direction:[-.8,0,-.6],spotAngleDegrees:38,spotAttenuation:1}:{})};
    const floor=(id:string,y:number)=>({id,model:'pass-receiver.model.json',receiveShadow:true,transform:{translation:[0,y,0]}});
    const caster=(name:string,y:number)=>({id:name,model:`pass-${name}.model.json`,castShadow:true,
      transform:{translation:[-1.5,y,3]}});
    change('pass-shape.scene.json',{format:'domiro.scene/1',lights:[light],
      instances:[floor('floor-upper',y),floor('floor-lower',-y),caster('upper',.55),caster('lower',-.55)]});
    change('domiro.project.json',{...marker,rendering:{directionalShadows:directional}});
    const packed=compileScenePackage(source,{shaderTools});
    assert.match(Buffer.from(packed.files.get('scene.render')!).toString('utf8'),/^DOMIRO_SCENE 14\r?\n/);
    const dir=join(out,type);
    const manifest=join(dir,'app.manifest.json');
    for (const [name,content] of packed.files) {
      assert(!/\.(gdshader|shader|gdshaderinc)$/.test(name));
      const p=join(dir,name); mkdirSync(dirname(p),{recursive:true}); writeFileSync(p,content);
    }
    manifests.push({type,manifest});
  }
  change('pass-upper.shader',shader.replace('VERTEX.x = VERTEX.x * 1.4', 'VERTEX.x = VIEW_MATRIX[3].x + VERTEX.x * 1.4'));
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/IN_SHADOW_PASS.*(?:camera|view|pass)|(?:camera|view|pass).*IN_SHADOW_PASS/i);
  cleanup();
  for (const backend of backends) for (const {type,manifest} of manifests) {
    const tga=join(out,`${backend}-${type}.tga`), expected=join(out,`${backend}-${type}-probe.tga`);
    const stock=Bun.spawnSync([resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,
      '--output',tga],{timeout:60_000});
    assert.equal(stock.exitCode,0,`${type}\n${stock.stdout}\n${stock.stderr}`);
    assert.match(stock.stderr.toString(),new RegExp(`^backend=${backend}$`,'m'));
    assert.match(stock.stderr.toString(),/^known_software=no$/m);
    assert.match(stock.stderr.toString(),/^fallback_reason=$/m);
    const witness=Bun.spawnSync([resolve(probe),manifest,backend,expected],{timeout:60_000});
    assert.equal(witness.exitCode,0,`${type}\n${witness.stdout}\n${witness.stderr}`);
    assert.deepEqual(readFileSync(tga),readFileSync(expected));
    console.log(`${backend} ${type}: ${witness.stdout.toString().trim()}; stock and retained exact`);
  }
} finally {
  cleanup();
  if (process.env.DOMIRO_KEEP_SHADOW_SHAPE==='1') console.log(`Retained ${out}`);
  else rmSync(out,{recursive:true,force:true});
}
