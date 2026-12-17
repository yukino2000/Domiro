// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import os from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {dirname,join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player,probe,godot,glslang]=process.argv.slice(2).map(p=>resolve(p));
assert(player&&probe&&godot&&glslang,'usage: bun scripts/spatial-vertex-lighting-smoke.ts PLAYER PROBE GODOT_DIR GLSLANG_DIR');
const root=mkdtempSync(join(os.tmpdir(),'domiro-vertex-lighting-'));
const author=join(root,'author');
const save=(file:string,data:unknown)=>writeFileSync(join(author,file),typeof data==='string'?data:fixtureBytes(data));
const shaderTools={godotDirectory:godot,glslangDirectory:glslang};
const project={format:'domiro.project/1',application:{id:'domiro.conformance.vertex-lighting',entryScene:'view.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:360,height:120}}]},
  cameras:[{id:'camera',projection:'orthographic',eye:[0,0,5],target:[0,0,0],up:[0,1,0],orthoHeight:2}],
  viewports:[{id:'view',camera:'camera'}]};
function grid(id:string,x:number,divisions:number){
  const vertices=[],faces=[];
  const index=(u:number,v:number)=>`p${u}_${v}`;
  for(let v=0;v<=divisions;++v)for(let u=0;u<=divisions;++u)
    vertices.push({id:index(u,v),position:[1.6*u/divisions-.8,1.6*v/divisions-.8,0]});
  for(let v=0;v<divisions;++v)for(let u=0;u<divisions;++u)
    faces.push({id:`f${u}_${v}`,material:`${id}.material.json`,corners:[index(u,v),index(u,v+1),index(u+1,v+1),index(u+1,v)]
      .map((vertex,i)=>({vertex,normal:[0,0,1],uv:[[0,1],[0,0],[1,0],[1,1]][i]}))});
  const mesh=`${id}.mesh`,model=`${id}.model.json`;
  save(mesh,{format:'domiro.mesh/1',vertices,faces});save(model,{format:'domiro.model/1',meshes:[mesh]});
  return {id,model,transform:{translation:[x,0,0]}};
}
function run(args:string[]) {
  const r=Bun.spawnSync(args,{timeout:30000});
  const log=`${r.stdout.toString()}\n${r.stderr.toString()}`;
  assert.equal(r.exitCode,0,log);return log;
}
try {
  mkdirSync(author);save('domiro.project.json',project);
  save('view.scene.json',{format:'domiro.scene/1',instances:[grid('coarse',-2,1),grid('fine',0,16),grid('pixel',2,1)],lights:[
    {id:'sun',type:'directional',direction:[0,0,1],color:[1,0,0],intensity:.45},
    {id:'omni',type:'omni',position:[0,0,3],range:10,decay:0,color:[0,0,1],intensity:.25},
    {id:'spot',type:'spot',position:[-2,0,1],direction:[0,0,-1],range:3,decay:0,spotAngleDegrees:11,color:[0,1,0],intensity:.85}]});
  const packages=[];
  for(const suffix of ['shader','gdshader']) {
    for(const id of ['coarse','fine','pixel']) {
      const shader=`${id}.${suffix}`;
      save(`${id}.material.json`,{format:'domiro.material/1',shader});
      save(shader,`shader_type spatial; render_mode cull_disabled,ambient_light_disabled,specular_disabled${id==='pixel'?'':',vertex_lighting'};
${id==='fine'?'void vertex(){ROUGHNESS=.35;}':''} void fragment(){ALBEDO=vec3(.5);}`);
    }
    const {files}=compileScenePackage(author,{shaderTools});
    const dir=join(root,suffix);
    for(const [name,bytes] of files) {
      assert(!/\.(?:shader|gdshader|gdshaderinc)$/.test(name),'shader source leaked into package');
      const path=join(dir,name);mkdirSync(dirname(path),{recursive:true});writeFileSync(path,bytes);
    }
    const marker=join(dir,'app.manifest.json');packages.push({dir,marker});
  }
  rmSync(author,{recursive:true});
  const refs=new Map<string,Buffer>();
  const backends=(process.env.DOMIRO_VERTEX_LIGHT_BACKENDS ?? 'vulkan,opengl').split(',').filter(Boolean);
  for(const {dir,marker} of packages) for(const backend of backends) {
    const stock=join(dir,`${backend}-stock.tga`),native=join(dir,`${backend}-probe.tga`);
    const log=run([player,'--render-manifest',marker,'--backend','gpu','--gpu-backend',backend,'--output',stock]);
    assert.match(log,new RegExp(`^backend=${backend}\\r?$`,'m'));assert.match(log,/^known_software=no\r?$/m);assert.match(log,/^fallback_reason=\r?$/m);
    console.log(run([probe,marker,backend,native]).trim());
    const output=readFileSync(stock);
    assert.deepEqual(readFileSync(native),output,'retained first frame differs from stock');
    if(refs.has(backend))assert.deepEqual(output,refs.get(backend),'source suffix changed pixels');else refs.set(backend,output);
  }
} finally {rmSync(root,{recursive:true,force:true});}
