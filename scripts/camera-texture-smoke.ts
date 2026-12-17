// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import { fixtureBytes } from './fixture-bytes';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player, probe, godot, glslang, ...backends] = process.argv.slice(2);
assert(player && probe && godot && glslang && backends.length &&
  backends.every(x => x === 'vulkan' || x === 'opengl'),
  'usage: bun scripts/camera-texture-smoke.ts PLAYER|- PROBE|- GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools = {godotDirectory: resolve(godot), glslangDirectory: resolve(glslang)};
const width = 240, height = 120, monitorX = [-2.05, 2.05];
const main = {id: 'main', projection: 'orthographic', eye: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0], orthoHeight: 4, cullMask: 5};
const other = {...main, id: 'other', eye: [6, 0, 5], target: [6, 0, 0], orthoHeight: 3, cullMask: 0x8000_0004};
const project = {format: 'domiro.project/1', application: {id: 'domiro.conformance.camera-texture', entryScene: 'ct.scene.json'},
  display: {surfaces: [{id: 'main', viewport: 'view', layer: 'regular', extent: {mode: 'fixed', unit: 'dip', width, height}}]},
  cameras: [main, other], viewports: [{id: 'view', camera: 'main'}],
  cameraTextures: [{id: 'feed', camera: 'other', width: 128, height: 64}, {id: 'unused', camera: 'main', width: 8, height: 8}]};
const receiverShader = `shader_type spatial;
render_mode unshaded, cull_disabled;
uniform sampler2D feed_tex : source_color, filter_nearest, repeat_disable;
void fragment() { ALBEDO = texture(feed_tex, UV).rgb; }
`;
const fixedShader = (color: string) => `shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = ${color}; }
`;
const redX = [5.2, 6.8];
const sceneBindings = {feed_tex: {cameraTexture: 'feed'}};
const output = mkdtempSync(join(os.tmpdir(), 'domiro-camera-texture-'));
const source = join(output,'author');
mkdirSync(source);
const written: string[] = [];
const put = (name: string, value: string | object) => {
  const path = join(source, name);
  writeFileSync(path, typeof value === 'string' ? value : fixtureBytes(value), {flag: 'wx'});
  written.push(path);
};
const clean = () => { while (written.length) unlinkSync(written.pop()!); };
const rewrite = (name: string, value: object) => writeFileSync(join(source, name), fixtureBytes(value));
const pixel = (frame: Buffer, x: number, y: number) => {
  const row = frame[17]! & 0x20 ? y : height - 1 - y;
  const column = frame[17]! & 0x10 ? width - 1 - x : x;
  const i = 18 + frame[0]! + 4*(row*width+column);
  return [frame[i+2]!, frame[i+1]!, frame[i]!, frame[i+3]!];
};
const rgba = {red: [255,0,0,255], green: [0,255,0,255], blue: [0,0,255,255], black: [0,0,0,255], clear: [0,0,0,0]};
const screen = (x: number,y: number) => [Math.floor(width/2+30*x),Math.floor(height/2-30*y)] as const;
const through = (center: number, x: number, y: number) => screen(center+(x-6)/3,y/3);
function verifyFrame(frame: Buffer, pose: number, backend: string) {
  assert.equal(frame[2], 2); assert.equal(frame[16],32);
  assert.equal(frame.readUInt16LE(12),width); assert.equal(frame.readUInt16LE(14),height);
  const test = (point: readonly [number,number], color: number[], label: string, radius = 1) => {
    for (let dy=-radius;dy<=radius;++dy) for (let dx=-radius;dx<=radius;++dx) {
      const p=pixel(frame,point[0]+dx,point[1]+dy);
      assert.deepEqual(p,color,`${backend} pose ${pose} ${label} @${point[0]+dx},${point[1]+dy}`);
    }
  };
  for (const [i, center] of monitorX.entries()) {
    const label=i===0?'.shader':'.gdshader';
    test(through(center,redX[pose]!,0),rgba.red,`${label} moved/red`);
    test(through(center,redX[1-pose]!,0),rgba.black,`${label} vacated`);
    test(through(center,3.55,.68),rgba.green,`${label} shared`,0);
    test(through(center,3.75,-.7),rgba.black,`${label} alternate must exclude main-only blue`,0);
    test(through(center,6,.8),rgba.black,`${label} recursively sampling receiver excluded`,0);
  }
  test(screen(3.55,.68),rgba.green,'shared object direct');
  test(screen(3.75,-.7),rgba.blue,'main-only blue direct');
  test(screen(0,0),rgba.clear,'main must exclude high-bit-only opaque draw');
  test(screen(3.58,0),rgba.clear,'off-camera red has no direct image');
  console.log(`${backend} pose ${pose}: both sampler suffixes, red left/right swap, shared green, independent cull masks, feedback absent`);
}

try {
  put('domiro.project.json', project);
  const quad = (id: string, shader: string, halfX: number, halfY: number, uniforms?: object) => {
    const material = `${id}.material.json`, mesh = `${id}.mesh`, model = `${id}.model.json`;
    put(material, {format: 'domiro.material/1', shader, ...(uniforms ? {uniforms} : {})});
    put(mesh, {format: 'domiro.mesh/1', vertices: [[-halfX,-halfY],[halfX,-halfY],[halfX,halfY],[-halfX,halfY]].map(
      ([x,y],i) => ({id: `v${i}`,position: [x,y,0]})), faces: [{id:'quad', material,
        corners: [[0,1],[1,1],[1,0],[0,0]].map((uv,i) => ({vertex:`v${i}`,uv,normal:[0,0,1]}))}]});
    put(model, {format: 'domiro.model/1', meshes: [mesh]});
    return model;
  };
  put('ct-feed.shader', receiverShader);
  put('ct-feed.gdshader', receiverShader);
  put('ct-red.gdshader', fixedShader('CAMERA_VISIBLE_LAYERS == 0x80000004u ? vec3(1,0,0) : vec3(1,0,1)'));
  put('ct-green.gdshader', fixedShader('vec3(0,1,0)'));
  put('ct-blue.gdshader', fixedShader('vec3(0,0,1)'));
  const instance = (id: string, model: string, translation: number[], renderLayers: number) =>
    ({id, model, renderLayers, transform: {translation}});
  const modelA = quad('ct-a','ct-feed.shader',1,.5,sceneBindings);
  const modelB = quad('ct-b','ct-feed.gdshader',1,.5,sceneBindings);
  const modelR = quad('ct-r','ct-red.gdshader',.36,.35);
  const modelG = quad('ct-g','ct-green.gdshader',.24,.26);
  const modelB2 = quad('ct-blue','ct-blue.gdshader',.24,.25);
  const scene = {format:'domiro.scene/1', instances:[
    instance('monitor-a',modelA,[monitorX[0]!,0,0],1), instance('monitor-b',modelB,[monitorX[1]!,0,0],1),
    instance('moving',modelR,[redX[0]!,0,0],0x8000_0000), instance('shared',modelG,[3.55,.68,0],4),
    instance('hidden-occluder',modelR,[0,0,1],0x8000_0000), instance('main-only',modelB2,[3.75,-.7,0],1),
    instance('recursive-reader',modelA,[6,.8,1],0x8000_0000),
  ]};
  put('ct.scene.json',scene);
  const pack = (pose: number, exposure = 1) => {
    rewrite('domiro.project.json',exposure===1?project:{...project,cameras:[main,{...other,exposure}]});
    scene.instances[2]!.transform.translation[0] = redX[pose]!;
    rewrite('ct.scene.json',scene);
    const {files} = compileScenePackage(source,{shaderTools});
    const manifest = files.get('app.manifest.json')!;
    const wire = [...files].find(([name]) => /scene\.(?:render|draw)$/.test(name))?.[1];
    assert(wire);
    assert.match(Buffer.from(wire).toString(),/^camera_texture feed 128 64 2147483652 .*$/m);
    assert.doesNotMatch(Buffer.from(wire).toString(),/^camera_texture unused /m);
    const dir = join(output,`${pose}-${exposure}`);
    for (const [name,content] of files) {
      assert(!/\.(?:gdshader|shader|gdshaderinc)$/i.test(name), `source leaked: ${name}`);
      const path = join(dir,name);
      mkdirSync(dirname(path), {recursive: true});
      writeFileSync(path, content, {flag: 'wx'});
    }
    return {manifest:join(dir,'app.manifest.json'),digest:createHash('sha256').update(manifest).digest('hex')};
  };
  const packs = [pack(0),pack(1)];
  const exposed = backends.includes('vulkan') && player!=='-' ? pack(0,.25) : null;
  assert.notEqual(packs[0]!.digest,packs[1]!.digest);
  rewrite('domiro.project.json',{...project,cameraTextures:[{id:'feed',camera:'missing',width:128,height:64}]});
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/unknown named camera missing/);
  rewrite('domiro.project.json',{...project,cameraTextures:[{id:'feed',camera:'other',width:1025,height:64}]});
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/physical pixels/);
  rewrite('domiro.project.json',{...project,cameraTextures:[{id:'bad',camera:'other',width:128,height:64}]});
  assert.throws(()=>compileScenePackage(source,{shaderTools}),/unknown camera texture feed/);
  clean();
  for (const backend of backends) {
    const run = (exe: string,args: string[]) => Bun.spawnSync([resolve(exe),...args],{timeout:60_000});
    if (player !== '-') for (const [pose,{manifest}] of packs.entries()) {
      const tga = join(output,`${backend}-${pose}.tga`);
      const args = ['--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',tga];
      const p = run(player,[...args]);
      const stderr = p.stderr.toString();
      assert.equal(p.exitCode,0,`${p.stdout}\n${stderr}`);
      assert.match(stderr,new RegExp(`^backend=${backend}$`,'m'));
      assert.match(stderr,/^known_software=no$/m);
      assert.match(stderr,/^fallback_reason=$/m);
      console.log(stderr.trim());
      verifyFrame(readFileSync(tga),pose,backend);
    }
    if (backend==='vulkan' && exposed) {
      const tga = join(output,'vulkan-alt-exposure.tga');
      const p = run(player,['--render-manifest',exposed.manifest,'--backend','gpu','--gpu-backend',backend,
        '--output',tga]);
      assert.equal(p.exitCode,0,`${p.stdout}\n${p.stderr}`);
      assert.match(p.stderr.toString(),/^known_software=no$/m);
      const frame = readFileSync(tga);
      const red = pixel(frame,...through(monitorX[0]!,redX[0]!,0));
      assert(Math.abs(red[0]!-137)<=2 && red.slice(1).join(',')==='0,0,255',`alternate exposure expected sRGB ≈137, got ${red}`);
      assert.deepEqual(pixel(frame,...screen(3.55,.68)),rgba.green,'alternate exposure altered main camera');
      console.log(`${backend} alternate exposure ${red.join('/')} versus unexposed 255/0/0/255; main unchanged`);
    }
    if (probe !== '-') {
      const p = run(probe,[packs[0]!.manifest,backend]);
      assert.equal(p.exitCode,0,`${p.stdout}\n${p.stderr}`);
      console.log(p.stdout.toString().trim());
    }
  }
} finally {
  clean();
  if (process.env.DOMIRO_CAMERA_TEXTURE_KEEP_PACK==='1') console.error(`preserved fixture: ${output}`);
  else rmSync(output,{recursive:true,force:true});
}
