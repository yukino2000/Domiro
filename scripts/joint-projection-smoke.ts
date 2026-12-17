// SPDX-License-Identifier: MIT
// Requires the JS extension in the repository CLI's dist/engines.json catalogue.
import assert from 'node:assert/strict';
import {copyFileSync, mkdirSync, mkdtempSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';
import {behaviorComponentFile} from '../cli/release-behavior';

const [probe] = process.argv.slice(2);
assert(probe, 'usage: joint-projection-smoke PROBE');
const output = mkdtempSync(join(os.tmpdir(),'domiro-joint-projection-'));
const source = join(output,'author');
mkdirSync(source);
const files: string[] = [];
const put = (name: string, content: string | object) => {
  const file = join(source,name);
  writeFileSync(file,typeof content === 'string' ? content : fixtureBytes(content),{flag:'wx'});
  files.push(file);
};
try {
  const mesh='jp-witness.mesh', model='jp-witness.model.json', rig='jp-witness.rig.json';
  const fixed={id:'fixed',projection:'orthographic',eye:[0,0,5],target:[0,0,0],up:[0,1,0],orthoHeight:4};
  const keys=['x','y','otherX','otherY','chainY'];
  const grants = [{viewport:'main',instance:'animated',mesh,joint:'root'},
    {viewport:'main',instance:'sibling',mesh,joint:'root'},{viewport:'main',world:true},
    {viewport:'main',instance:'ungranted',mesh,joint:'tip'}];
  const project = {format:'domiro.project/1',application:{id:'domiro.probe.joint-projection',entryScene:'jp-witness.scene.json'},
    display:{surfaces:[{id:'stage', viewport:'main', layer:'regular', extent:{mode:'fixed',unit:'dip',width:200,height:100}},
      {id:'secondary',viewport:'side',layer:'regular',extent:{mode:'fixed',unit:'dip',width:150,height:100}}]},
    cameras:[fixed,{...fixed,id:'pan',eye:[1,0,5],target:[1,0,0]}],
    viewports:[{id:'main',camera:'fixed'},{id:'side',camera:'pan'}],
    actions:{sources:['jp-observe.action.json']},mcp:{tools:[{name:'observe',action:'observe',description:'record projected points',
      inputSchema:{type:'object',properties:Object.fromEntries(keys.map(k=>[k,{type:'number'}])),required:keys,additionalProperties:false}}]},
    deformation:['animated','sibling','ungranted'].map(instance=>({instance, rig, skins:[{mesh,skin:'jp-witness.skin.json'}],
      clips:{swing:'jp-swing.clip.json'}})),
    jointChains:[{instance:'ungranted',mesh,joints:['root','tip'],gravity:[0,-9.81,0]}],
    behaviors:{modules:[{program:'witness',module:'jp-observe.js',capabilities:{actions:['observe'],projection:grants}}]}};
  put('domiro.project.json',project);
  put('jp-observe.action.json',{format:'domiro.action/1',id:'observe',plan:{lane:'foreground',channels:[],root:{op:'emit',marker:'observed'}}});
  put('jp-witness.scene.json',{format:'domiro.scene/1',instances:[{id:'animated',model},
    {id:'sibling',model,transform:{translation:[1,0,0]}},{id:'ungranted',model,transform:{translation:[-1,0,0]}}]});
  put(model,{format:'domiro.model/1',meshes:[mesh]});
  const vertices=[[0,0,0],[1,0,0],[0,1,0]].map((position,i)=>({id:`v${i}`,position,weights:{root:1}}));
  put(mesh,{format:'domiro.mesh/1',vertices,faces:[{id:'face',corners:vertices.map(({id})=>({vertex:id,uv:[0,0]}))}]});
  put(rig,{format:'domiro.rig/1',id:'rig',joints:[{id:'root',parent:null},{id:'tip',parent:'root',rest:{translation:[1,0,0]}}]});
  const identity=[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
  put('jp-witness.skin.json',{format:'domiro.skin/1',rig:'rig',mesh,modelFromRig:identity,
    inverseBind:{root:identity,tip:[1,0,0,-1,0,1,0,0,0,0,1,0,0,0,0,1]}});
  put('jp-swing.clip.json',{format:'domiro.clip/1',rig:'rig',duration:1,tracks:[{joint:'root',
    translation:[{time:0,value:[0,0,0]},{time:1,value:[0,1,0]}]}]});
  put('jp-observe.js',`() => ({fixedUpdate(scene) {
    const target = {instance:'animated',mesh:${JSON.stringify(mesh)},joint:'root'};
    const a = scene.project(target,'main');
    if (a === null) return;
    const b = scene.project({...target,instance:'sibling'},'main');
    const w = scene.project({world:[1,0,0]},'main');
    const offset = scene.project({...target,point:[1,0,0]},'main');
    const outside = scene.project({world:[20,0,0]},'main');
    if (!a.inside || !b.inside || !(a.depth>0 && a.depth<1) || w.x!==b.x || w.y!==b.y ||
        offset.y!==a.y || offset.x!==b.x ||
        outside.inside || !(outside.x>a.x) || scene.project({...target,instance:'ungranted'},'main') !== null ||
        scene.project({...target,mesh:'other.mesh'},'main') !== null ||
        scene.project(target,'side') !== null || scene.project(target,'unknown') !== null ||
        scene.project({world:[0,0,4.95]},'main') !== null ||
        scene.project({world:[0,0,6]},'main') !== null || scene.project({world:[0,0,-2000]},'main') !== null)
      throw Error('projection boundary failed');
    let malformed = false;
    try { scene.project({...target,point:[1,2]},'main'); } catch (error) { malformed = error instanceof TypeError; }
    if (!malformed) throw Error('malformed query accepted');
    const chain = scene.project({...target,instance:'ungranted',joint:'tip'},'main');
    scene.callAction('observe',{x:a.x,y:a.y,otherX:b.x,otherY:b.y,chainY:chain.y});
  }})`);
  const pack = compileScenePackage(source,{behavior:'release'});
  for (const [name,content] of pack.files) writeFileSync(join(output,name),content);
  assert(pack.engine, 'the authored projection fixture must select a JS engine');
  copyFileSync(pack.engine.component,join(output,behaviorComponentFile));
  const result = Bun.spawnSync([resolve(probe),join(output,'app.manifest.json')],{timeout:30_000});
  assert.equal(result.exitCode,0,`${result.stderr}\n${result.stdout}`);
  console.log(result.stdout.toString().trim());
  writeFileSync(join(source,'domiro.project.json'),JSON.stringify({...project,behaviors:{modules:[{
    ...project.behaviors.modules[0],capabilities:{projection:[{...grants[0],joint:'ghost'}]},
  }]}}));
  assert.throws(()=>compileScenePackage(source,{behavior:'release'}),/unknown projection scope/);
} finally {
  for (const file of files.reverse()) unlinkSync(file);
  rmSync(output,{recursive:true,force:true});
}
