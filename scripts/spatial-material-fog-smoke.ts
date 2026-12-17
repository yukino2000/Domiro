// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import {dirname,join,resolve} from 'node:path';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {compileScenePackage} from '../cli/app-pack';

const [player,godotDirectory,glslangDirectory,out,probe] = process.argv.slice(2).map(p=>resolve(p));
assert(player && godotDirectory && glslangDirectory && out,
  'usage: bun scripts/spatial-material-fog-smoke.ts PLAYER GODOT_DIR GLSLANG_DIR NEW_EVIDENCE_DIR [MASK_PROBE]');
mkdirSync(out);
const work=mkdtempSync(join(os.tmpdir(),'domiro-material-fog-')), author=join(work,'author');
mkdirSync(author);
const save=(name:string,data:unknown)=>writeFileSync(join(author,name),typeof data==='string'?data:fixtureBytes(data));
function seal(id:string){
  const package_=compileScenePackage(author,{shaderTools:{godotDirectory,glslangDirectory}});
  const dir=join(out,id);
  for(const [file,bytes] of package_.files){const dest=join(dir,file);mkdirSync(dirname(dest),{recursive:true});writeFileSync(dest,bytes);}
  const manifest=join(dir,'app.manifest.json');
  return {manifest};
}
const project={format:'domiro.project/1',application:{id:'domiro.test.material-fog',entryScene:'scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:240,height:144}}]},
  cameras:[{id:'camera',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],near:.1,far:20,orthoHeight:3.6}],
  viewports:[{id:'view',camera:'camera'}],rendering:{msaa:1}};
function quad(id:string,material:string,x:number,y:number,z:number,half=.36){
  const corners=[[-half,-half],[-half,half],[half,half],[half,-half]];
  const verts=corners.map(([a,b],i)=>({id:`p${i}`,position:[a,b,0]}));
  save(`${id}.mesh`,{format:'domiro.mesh/1',vertices:verts,faces:[{id:'q',material:`${material}.material.json`,
    corners:verts.map(({id},i)=>({vertex:id,normal:[0,0,1],uv:[[0,0],[0,1],[1,1],[1,0]][i]}))}]});
  save(`${id}.model.json`,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
  return {id,model:`${id}.model.json`,transform:{translation:[x,y,z]}};
}
function material(id:string,suffix:string,mode:string,alpha=false){
  save(`${id}.${suffix}`,`shader_type spatial;
render_mode unshaded, cull_disabled${mode==='disabled' || mode==='disabledCustom'?', fog_disabled':''};
void fragment() {
  ALBEDO = vec3(0.0, 0.0, 0.6);
  ${alpha?'ALPHA = 0.5;':''}
  ${mode==='custom' || mode==='disabledCustom'?'FOG = vec4(0.0, 0.8, 0.0, 0.5);':''}
  ${mode==='zero'?'if (UV.x < 0.5) { FOG = vec4(0.0, 0.8, 0.0, 0.5); }':''}
}`);
  save(`${id}.material.json`,{format:'domiro.material/1',shader:`${id}.${suffix}`});
}
function render(name:string,p:{manifest:string},driver='vulkan'){
  const path=join(out,`${name}.tga`);
  const result=Bun.spawnSync([player,'--render-manifest',p.manifest,'--backend','gpu','--gpu-backend',driver,
    '--output',path],{timeout:45_000});
  const log=result.stdout.toString()+result.stderr.toString();
  assert.equal(result.exitCode,0,log);assert.match(log,new RegExp(`backend=${driver}\\r?\\n`));assert.match(log,/known_software=no/);
  const bytes=readFileSync(path);assert.deepEqual([bytes.readUInt16LE(12),bytes.readUInt16LE(14),bytes[16],bytes[17]],[240,144,32,0x28]);
  function px(x:number,y:number){
    const i=18+(Math.floor((1.8-y)*40)*240+Math.floor((3+x)*40))*4;
    return [bytes[i+2],bytes[i+1],bytes[i],bytes[i+3]] as [number,number,number,number];
  }
  return {path,px,bytes,log};
}
try {
  const layouts=[
    quad('normal','normal',-2.25,.85,0),quad('disabled','disabled',-1.25,.85,0),
    quad('custom','custom',-.25,.85,0),quad('disabledCustom','disabledCustom',.75,.85,0),quad('zero','zero',1.75,.85,0),
    quad('normalGlass','normalGlass',-2.25,-.25,0),quad('disabledGlass','disabledGlass',-1.25,-.25,0),
    quad('customGlass','customGlass',-.25,-.25,0),quad('disabledCustomGlass','disabledCustomGlass',.75,-.25,0),
    quad('hiddenOverride','disabled',1.75,-.25,0),quad('cover','normal',1.75,-.25,.5,.20),
  ];
  save('medium.gdshader','shader_type fog; void fog(){ DENSITY=1.2; ALBEDO=vec3(0.0); EMISSION=vec3(0.9,0.0,0.0); }');
  const volume={id:'red',shape:'box',position:[0,0,2],size:[6,3.6,2],shader:'medium.gdshader'};
  const scenes=[];
  for(const suffix of ['gdshader','shader']){
    for(const [,mode] of ['normal','disabled','custom','disabledCustom','zero'].entries()){
      material(mode,suffix,mode);
      if(mode!=='zero')material(`${mode}Glass`,suffix,mode,true);
    }
    save('domiro.project.json',project);
    const scene={format:'domiro.scene/1',lights:[],instances:layouts};
    save('scene.json',scene);const clear=seal(`${suffix}-clear`);
    save('scene.json',{...scene,fogVolumes:[volume]}); const fog=seal(`${suffix}-fog`);
    save('domiro.project.json',{...project,rendering:{msaa:4}});
    const msaa=seal(`${suffix}-msaa`);
    save('domiro.project.json',project);
    // Unchanged baseline contains none of the exceptional programs or stencil layout.
    const plain=layouts.filter(({id})=>['normal','normalGlass','cover'].includes(id));
    save('scene.json',{...scene,instances:plain,fogVolumes:[volume]});const baseline=seal(`${suffix}-baseline`);
    scenes.push({suffix,clear,fog,msaa,baseline});
  }
  rmSync(author,{recursive:true});
  function equalRGB(a:number[],b:number[],tolerance=1){assert(a.slice(0,3).every((v,i)=>Math.abs(v-b[i]!)<=tolerance),`${a} differs from ${b}`);}
  function linear(i:number){const v=i/255;return v<=.04045?v/12.92:((v+.055)/1.055)**2.4;}
  function srgb(i:number){return Math.round(255*(i<=.0031308?12.92*i:1.055*i**(1/2.4)-.055));}
  let first:Buffer|undefined;
  for(const {suffix,clear,fog,msaa,baseline} of scenes){
    const c=render(`${suffix}-clear`,clear), f=render(`${suffix}-fog`,fog);
    const m=render(`${suffix}-msaa`,msaa), n=render(`${suffix}-baseline`,baseline);
    if(first)assert.deepEqual(first,f.bytes,'source suffix must not affect rendering'); else first=f.bytes;
    const normal=[-2.25,.85] as const, blind=[-1.25,.85] as const, local=[-.25,.85] as const, precedence=[.75,.85] as const;
    const cover=[1.75,-.25] as const, uncovered=[2,-.25] as const;
    assert(f.px(...normal)[0]>100 && c.px(...normal)[0]===0,'default scene fog must remain');
    assert.deepEqual(f.px(...normal),n.px(...normal));
    assert.deepEqual(f.px(...cover),n.px(...cover),'hidden custom-fog draw must not taint the occluder');
    assert.deepEqual(f.px(...uncovered),c.px(...uncovered));
    assert.deepEqual(f.px(...blind),c.px(...blind));
    assert.deepEqual(f.px(...precedence),c.px(...blind),'fog_disabled wins even when FOG is written');
    const blue=c.px(...blind);
    equalRGB(f.px(...local),[0,srgb(.4),srgb(linear(blue[2])*.5)]);
    assert.deepEqual(f.px(...local),c.px(...local),'custom fog replaces, never stacks with, volume');
    assert.deepEqual(f.px(1.98,.85),blue,'a FOG-using program defaults its unassigned branch to zero, not scene fog');
    for(const [x,y] of [normal,blind,local,precedence,cover,uncovered])equalRGB(m.px(x,y),f.px(x,y),2);
    const back=f.px(2.65,-.25);
    const glass=([-2.25,-1.25,-.25,.75] as const).map(x=>f.px(x,-.25));
    assert.deepEqual(glass[0],n.px(-2.25,-.25),'ordinary glass still takes the existing volumetric path');
    const clean=[-1.25,-.25,.75].map(x=>c.px(x,-.25));
    for(const [i,x] of [[1,-1.25],[2,-.25],[3,.75]] as const){
      const layer=c.px(x,-.25), alpha=layer[3]/255, aOut=alpha+(1-alpha)*back[3]/255;
      assert(Math.abs(alpha-.5)<.01);
      assert(Math.abs(glass[i]![3]-Math.round(aOut*255))<=1,`material fog changed optical alpha: ${glass[i]}`);
      // Display TGA is straight alpha. Invert display encoding before computing over.
      const expected=[0,1,2].map(k=>srgb((linear(layer[k]!)*alpha+linear(back[k]!)*(1-alpha)*back[3]/255)/aOut));
      equalRGB(glass[i]!,expected,3);
    }
    assert.deepEqual(clean[0],clean[2]);
    if(probe){
      const r=Bun.spawnSync([probe,fog.manifest,clear.manifest],{timeout:45_000});
      assert.equal(r.exitCode,0,r.stdout.toString()+r.stderr.toString());console.log(r.stdout.toString().trim());
    }
    console.log(JSON.stringify({suffix,default:f.px(...normal),disabled:f.px(...blind),replacement:f.px(...local),
      precedence:f.px(...precedence),cover:f.px(...cover),glass,background:back}));
  }
} finally {rmSync(work,{recursive:true,force:true});}
