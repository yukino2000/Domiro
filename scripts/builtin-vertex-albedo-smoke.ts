// SPDX-License-Identifier: MIT
// Usage: bun scripts/builtin-vertex-albedo-smoke.ts PROBE [vulkan opengl]
import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { inspectScene } from '../cli/assets';
import { compileRenderScene, type RenderCamera } from '../cli/render-scene';

const [exe, ...requested] = process.argv.slice(2);
assert(exe && requested.every(x => x === 'vulkan' || x === 'opengl'));
const backends = requested.length ? requested : ['vulkan', 'opengl'];
const scratch = mkdtempSync(join(tmpdir(), 'domiro-builtin-vertex-albedo-'));
const source = join(scratch, 'source'), mounted = join(scratch, 'packed');
const write = (file: string, data: string | Uint8Array) => {
  mkdirSync(dirname(file), {recursive: true});
  writeFileSync(file, data);
};
const put = (name: string, data: object) => write(join(source, name), fixtureBytes(data));
const graph = {nodes: [{id: 'base', op: 'baseColor'}], output: 'base'};
const albedo = {format: 'domiro.material/1', vertexColorAsAlbedo: true, fragment: graph};
const factor = [.8, .5, .5, .8];
const textured = {...albedo, baseColorFactor: factor, baseTexture: 'single.tga'};
const lights = [{id: 'sun', type: 'directional', direction: [0, 0, 1], intensity: 1}];
const camera = {projection: 'orthographic', eye: [0, 0, 4], target: [0, 0, 0],
  verticalSize: 2, near: .1, far: 10} satisfies RenderCamera;
const texture = [128, 188, 255, 128];
const tga = Buffer.alloc(22);
tga[2]=2; tga.writeUInt16LE(1,12); tga.writeUInt16LE(1,14); tga[16]=32; tga[17]=0x28;
tga.set([texture[2]!,texture[1]!,texture[0]!,texture[3]!],18);
const toLinear = (x: number) => (x/255+.055)**2.4/1.055**2.4;
const toByte = (x: number) => Math.round(255*(x <= .0031308 ? 12.92*x : 1.055*x**(1/2.4)-.055));
const vertices: object[] = [], faces: object[] = [];
type Color = readonly [number, number, number, number];
const quad = (x: number, z: number, material: string, left?: Color, right = left, seam?: Color) => {
  const names = ['a','b','c','d'].map(k=>`${faces.length}${k}`);
  for (const [i, [dx, y]] of [[-.39,-.7],[.39,-.7],[.39,.7],[-.39,.7]].entries()) {
    const paint = i===0 || i===3 ? left : right;
    vertices.push({id: names[i], position: [x+dx!,y,z], ...(paint ? {color: paint} : {})});
  }
  for (const [j, triangle] of [[0,1,2],[0,2,3]].entries()) {
    faces.push({id: `f${faces.length}`, material: `${material}.material.json`, corners: triangle.map(i=>({vertex:names[i],
      uv: [.5,.5], normal: [0,0,1], ...(j===0 && seam ? {color: seam} : {})}))});
  }
  return faces.length-1; // sample y=35 lies inside the first triangle; wire owner is one based.
};
try {
  put('domiro.project.json',{format:'domiro.project/1',application:{id:'domiro.test.builtin-albedo',entryScene:'view.scene.json'}});
  put('view.scene.json',{format:'domiro.scene/1',lights,instances:[{id:'sample',model:'shape.model.json'}]});
  put('shape.model.json',{format:'domiro.model/1',meshes:['shape.mesh']});
  put('paint.material.json',textured);
  put('off.material.json',{...textured,vertexColorAsAlbedo:false});
  put('lit.material.json',{format:'domiro.material/1',vertexColorAsAlbedo:true});
  put('mask.material.json',{...textured,alphaMode:'mask',alphaCutoff:.25});
  put('blend.material.json',{...albedo,alphaMode:'blend',baseColorFactor:[1,1,1,.5]});
  put('blue.material.json',{format:'domiro.material/1',fragment:graph,baseColorFactor:[0,0,1,1]});
  write(join(source, 'single.tga'),tga);
  const sampleOwners = [
    quad(-3.5,0,'paint',[.2,.5,.25,0],[.6,.5,.25,0]), // OPAQUE ignores product alpha
    quad(-2.5,0,'off',[0,0,0,0]),
    quad(-1.5,0,'paint'), // Neutral white even when another face has an allocated stream
    quad(-.5,0,'lit',[.99,0,0,1],undefined,[.25,.5,.75,1]), // Material honors mesh CORNER overrides
    quad(.5,0,'blue'),
    0,
    quad(2.5,0,'blue'),
    0,
  ];
  quad(.5,.5,'mask',[1,1,1,.25]);
  sampleOwners[5] = quad(1.5,.5,'mask',[1,1,1,1]);
  quad(2.5,.5,'blend',[0,1,0,0]);
  quad(3.5,0,'blue');
  sampleOwners[7] = quad(3.5,.5,'blend',[0,1,0,.5]);
  put('shape.mesh',{format:'domiro.mesh/1',vertices,faces});
  const packed = compileRenderScene(source,inspectScene(source),[],camera)!;
  assert.match(packed.content,/^DOMIRO_SCENE 13\n/);
  assert.match(packed.content,/ VERTEX_COLOR_AS_ALBEDO\n/);
  const mount = (dir: string, input: typeof packed) => {
    write(join(dir,input.path),input.content);
    for (const r of input.resources) write(join(dir,r.path),r.content);
  };
  mount(mounted,packed);
  const shadowDir = join(scratch,'shadow');
  vertices.length = faces.length = 0;
  quad(-2.5,0,'receiver');
  quad(.5,0,'receiver');
  put('receiver.material.json',{format:'domiro.material/1'});
  put('shape.mesh',{format:'domiro.mesh/1',vertices,faces});
  vertices.length = faces.length = 0;
  quad(-1.5,.75,'mask',[1,1,1,.25]);
  quad(1.5,.75,'mask',[1,1,1,1]);
  put('caster.mesh',{format:'domiro.mesh/1',vertices,faces});
  put('caster.model.json',{format:'domiro.model/1',meshes:['caster.mesh']});
  const shadowScene = {format:'domiro.scene/1',instances:[
    {id:'receiver',model:'shape.model.json',receiveShadow:true},
    {id:'caster',model:'caster.model.json',castShadow:true},
  ]};
  put('view.scene.json',{...shadowScene,lights:[{...lights[0],direction:[.8,0,.6],shadows:true}]});
  const shadow = compileRenderScene(source,inspectScene(source),[],camera)!;
  mount(shadowDir,shadow);
  const localDir = join(scratch,'spot');
  put('view.scene.json',{...shadowScene,lights:[{id:'spot',type:'spot',position:[48,0,36],
    direction:[-.8,0,-.6],range:150,decay:0,spotAngleDegrees:12,intensity:2,shadows:true}]});
  const local = compileRenderScene(source,inspectScene(source),[],camera)!;
  mount(localDir,local);
  // An invalid author option must fail even without evaluating any renderer.
  put('mask.material.json',{...textured,alphaMode:'mask',alphaCutoff:.25,vertexColorAsAlbedo:1});
  assert.throws(()=>inspectScene(source), /vertexColorAsAlbedo requires a boolean/);
  const unflagged = join(mounted,'unflagged.render');
  write(unflagged,packed.content.replaceAll(' VERTEX_COLOR_AS_ALBEDO',''));
  rmSync(source,{recursive:true});

  const rgb = (v: readonly number[]) => factor.slice(0,3).map((f,i)=>toByte(f*v[i]!*toLinear(texture[i]!)));
  const gradient = .2+(.6-.2)*(.5+.5/(32*.78)); // X of pixel center within the quad.
  const blue = [0,0,255];
  const expected = [rgb([gradient,.5,.25]),rgb([1,1,1]),rgb([1,1,1]),
    [.25,.5,.75].map(toByte),blue,rgb([1,1,1]),blue,[0,toByte(.25),toByte(.75)]];
  for (const backend of backends) {
    const run = Bun.spawnSync([resolve(exe),backend,join(mounted,packed.path)]);
    assert.equal(run.exitCode,0,`${backend}: ${run.stderr.toString()}`);
    const rows = run.stdout.toString().trim().split(/\r?\n/).map(s=>s.split(' ').map(Number));
    assert.equal(rows.length,8);
    rows.forEach(([r,g,b,a,owner],i)=>{
      const actual = [r,g,b];
      assert(actual.every((value,c)=>Math.abs(value!-expected[i]![c]!)<=2),
        `${backend} tile ${i} RGB ${actual} != ${expected[i]}`);
      assert.equal(a,255,`${backend} tile ${i} alpha`);
      assert.equal(owner,sampleOwners[i],`${backend} tile ${i} R32 owner`);
    });
    console.log(`${run.stderr.toString().trim()} builtin albedo RGBA/R32: ${JSON.stringify(rows)}`);
    const cpuProjected = Bun.spawnSync([resolve(exe),backend,join(mounted,packed.path),'cpu-project']);
    assert.equal(cpuProjected.exitCode,0,`${backend}: ${cpuProjected.stderr.toString()}`);
    assert.equal(cpuProjected.stdout.toString(),run.stdout.toString(),`${backend} CPU projection parity`);
    const rejected = Bun.spawnSync([resolve(exe),backend,unflagged]);
    assert.notEqual(rejected.exitCode,0,`${backend} color data without explicit material opt-in`);
    assert.match(rejected.stderr.toString(),/vertex channels must match the material's inputs/);
    for (const [dir,path,mode] of [[shadowDir,shadow.path,'directional'],[localDir,local.path,'local']] as const) {
      const shadowRun = Bun.spawnSync([resolve(exe),backend,join(dir,path),mode]);
      assert.equal(shadowRun.exitCode,0,`${backend}: ${shadowRun.stderr.toString()}`);
      const samples = shadowRun.stdout.toString().trim().split(/\r?\n/).map(s=>s.split(' ').map(Number));
      const hole = samples[1]!, solid = samples[4]!;
      assert(hole[0]! >= 200 && solid[0]! <= 10 && hole[4] === 1 && solid[4] === 3,
        `${backend} ${mode} shadow MASK hole ${hole}, solid ${solid}`);
      console.log(`${backend} ${mode} shadow color MASK hole ${hole[0]}, solid ${solid[0]}`);
    }
  }
} finally { rmSync(scratch,{recursive:true,force:true}); }
