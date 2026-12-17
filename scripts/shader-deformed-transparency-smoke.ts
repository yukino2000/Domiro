// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';
import {createShaderInspector, createShaderPacker} from '../cli/render-shader';

const [probe, player, godot, glslang, ...backends] = process.argv.slice(2);
assert(probe && player && godot && glslang && backends.length &&
  backends.every(x => x === 'vulkan' || x === 'opengl'),
  'usage: bun scripts/shader-deformed-transparency-smoke.ts PROBE PLAYER|- GODOT_DIR GLSLANG_DIR BACKEND...');
const written: string[] = [];
const put = (name: string, value: string | object) => {
  const path = join(source, name);
  writeFileSync(path, typeof value === 'string' ? value : fixtureBytes(value), {flag:'wx'});
  written.push(path);
};
const cleanSource = () => {
  while (written.length) unlinkSync(written.pop()!);
};
const output = mkdtempSync(join(os.tmpdir(), 'domiro-deformed-transparency-'));
const source = join(output,'author');
mkdirSync(source);
const shaderTools = {godotDirectory:resolve(godot), glslangDirectory:resolve(glslang)};
const run = (...argv: string[]) => {
  const result = Bun.spawnSync(argv,{timeout:60_000});
  assert.equal(result.exitCode,0,`${argv[0]}\n${result.stdout}\n${result.stderr}`);
  return {stdout: result.stdout.toString(), stderr: result.stderr.toString()};
};
type Piece = {x0:number,x1:number,y0:number,y1:number,u:number,clockwise?:boolean};
const addModel = (name: string, pieces: Piece[]) => {
  const id=`dt-${name}`;
  const vertices: {id:string,position:number[]}[]=[];
  const faces=[];
  for (const {x0,x1,y0,y1,u,clockwise} of pieces) {
    const offset=vertices.length;
    for (const [x,y] of [[x0,y0],[x1,y0],[x1,y1],[x0,y1]])
      vertices.push({id:`v${vertices.length}`,position:[x,y,0]});
    for (const triangle of clockwise?[[0,2,1],[0,3,2]]:[[0,1,2],[0,2,3]])
      faces.push({id:`t${faces.length}`,material:`${id}.material.json`,
        corners:triangle.map(i=>({vertex:vertices[offset+i]!.id,uv:[u,0],normal:[0,0,1]}))});
  }
  put(`${id}.model.json`,{format:'domiro.model/1',meshes:[`${id}.mesh`]});
  put(`${id}.mesh`,{format:'domiro.mesh/1',vertices,faces});
};
const addShader = (name: string, vertex: string, fragment: string) => {
  const id=`dt-${name}`;
  put(`${id}.material.json`,{format:'domiro.material/1',shader:`${id}.gdshader`});
  put(`${id}.gdshader`,`shader_type spatial;\nrender_mode unshaded, cull_disabled;\n${vertex}\nvoid fragment() { ${fragment} }\n`);
};

try {
  put('domiro.project.json',{format:'domiro.project/1',
    application:{id:'domiro.conformance.deformed-transparency',entryScene:'dt.scene.json'},
    display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:360,height:160}}]},
    cameras:[{id:'front',projection:'orthographic',eye:[0,0,6],target:[0,0,0],up:[0,1,0],orthoHeight:4}],
    viewports:[{id:'view',camera:'front'}]});
  // Three fixed columns: physically near red oracle, dynamic authored column,
  // physically far red oracle. Each holds background, red, blue in that order.
  const instances=[];
  for (const [col,x,redZ] of [['near',-3,1.25],['dynamic',0,-.5],['far',3,-.5]] as const) {
    const active=col==='dynamic';
    for (const [model,z] of [['ground',-1.5],[active?'red':'red-reference',redZ],
      [active?'blue':'blue-reference',active?.25:.5]] as const) {
      instances.push({id:`${col}-${model}`,model:`dt-${model}.model.json`,
        transform:{translation:[x,0,z],scale:[1,1,active && model!=='ground'?2:1]}});
    }
  }
  put('dt.scene.json',{format:'domiro.scene/1',instances});
  addModel('ground',[{x0:-1.15,x1:1.15,y0:-1.18,y1:1.18,u:0}]);
  put('dt-ground.material.json',{format:'domiro.material/1',
    fragment:{nodes:[{id:'green',op:'constant',value:[0,1,0]}],output:'green'}});
  const redPieces=[{y0:.15,y1:.9},{y0:-.9,y1:-.15}].flatMap(({y0,y1})=>[
    {x0:-.95,x1:-.15,y0,y1,u:.625}, {x0:.15,x1:.95,y0,y1,u:.875}]);
  const bluePieces=[{x0:-1,x1:1,y0:.15,y1:.9,u:0,clockwise:true},
    {x0:-1,x1:1,y0:-.9,y1:-.15,u:0,clockwise:false}];
  addModel('red',redPieces);
  addModel('red-reference',redPieces.map(p=>({...p,u:p.u-.25})));
  addModel('blue',bluePieces);
  addModel('blue-reference',bluePieces);
  const red='ALBEDO = vec3(1.0, 0.0, 0.0); ALPHA = UV.x > 0.5 ? 0.5 : 0.0;';
  const blue='ALBEDO = vec3(0.0, 0.0, 1.0); ALPHA = FRONT_FACING ? 0.75 : 0.25;';
  addShader('red','uniform float shift_z = 0.875;\nvoid vertex() { VERTEX.z += shift_z; UV.x -= 0.25; }',red);
  addShader('red-reference','',red);
  addShader('blue','void vertex() { VERTEX.z += 0.125; }',blue);
  addShader('blue-reference','',blue);
  addShader('reject-position','void vertex() { POSITION = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0); }',blue);
  const {files} = compileScenePackage(source,{shaderTools});
  assert.throws(()=>{
    const path='dt-reject-position.gdshader';
    const shader=createShaderInspector(source,shaderTools)({path,absolute:join(source,path)},'spatial');
    createShaderPacker(source,shaderTools)(shader,'spatial');
  }, {message:'dt-reject-position.gdshader: spatial vertex POSITION overrides cannot be combined with ALPHA'});
  for (const [name,content] of files) {
    assert(!/\.(gdshader|shader)$/i.test(name),`package includes live shader source: ${name}`);
    const path=join(output,name);
    mkdirSync(dirname(path),{recursive:true});
    writeFileSync(path,content);
  }
  const manifest=join(output,'app.manifest.json');
  cleanSource(); // Both native consumers receive only the verified package.
  for (const backend of backends) {
    const probeTga=join(output,`probe-${backend}.tga`);
    console.log(run(resolve(probe),manifest,backend,probeTga).stdout.trim());
    if (player==='-') continue;
    const stockTga=join(output,`player-${backend}.tga`);
    const stock=run(resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,
      '--output',stockTga);
    assert.match(stock.stderr,new RegExp(`^backend=${backend}$`,'m'));
    assert.match(stock.stderr,/^known_software=no$/m);
    assert.match(stock.stderr,/^fallback_reason=$/m);
    assert(readFileSync(stockTga).equals(readFileSync(probeTga)),`${backend}: stock Player differs from retained probe`);
    console.log(`${backend} stock Player: byte-identical source-free frame`);
  }
} finally {
  cleanSource();
  if (process.env.DOMIRO_TRANSPARENCY_KEEP_PACK==='1') console.error(`preserved transparency fixture: ${output}`);
  else rmSync(output,{recursive:true,force:true});
}
