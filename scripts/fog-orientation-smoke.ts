// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player, godot, glslang, output] = process.argv.slice(2);
assert(player && godot && glslang && output,
  'usage: bun scripts/fog-orientation-smoke.ts PLAYER GODOT_DIR GLSLANG_DIR NEW_EVIDENCE');
const evidence = resolve(output);
const sha = (data: string | Uint8Array) => createHash('sha256').update(data).digest('hex');
mkdirSync(evidence);
const source = mkdtempSync(join(os.tmpdir(), 'domiro-fog-orientation-'));
const owned = new Set<string>();
function put(name: string, data: string | object) {
  const path = join(source, name);
  writeFileSync(path, typeof data === 'string' ? data : fixtureBytes(data), {flag: owned.has(path) ? 'w' : 'wx'});
  owned.add(path);
}
const shaderTools = {godotDirectory: resolve(godot), glslangDirectory: resolve(glslang)};
const width = 240, height = 192, ppwu = 40;
const rotation = [0, 0, Math.sin(Math.PI / 8), Math.cos(Math.PI / 8)]; // +45° about Z.
const base = {id: 'mist', shape: 'ellipsoid', position: [0, 0, 0], size: [4.6, 1.1, 2], shader: 'fog-orient.gdshader'};
const compile = (fogVolumes: unknown[]) => {
  put('fog-orient.scene.json', {format: 'domiro.scene/1', fogVolumes,
    instances: [{id: 'stationary', model: 'fog-orient.model.json'}]});
  return compileScenePackage(source, {shaderTools}).files;
};
const save = (label: string, files: ReadonlyMap<string, string | Uint8Array>) => {
  const dir = join(evidence, label);
  for (const [name, value] of files) {
    assert(!/\.(gdshader|shader)$/i.test(name), `shader source included in package: ${name}`);
    mkdirSync(dirname(join(dir, name)), {recursive: true});
    writeFileSync(join(dir, name), value);
  }
  return dir;
};
try {
  put('domiro.project.json', {format: 'domiro.project/1', application: {id: 'proof.fog.orientation', entryScene: 'fog-orient.scene.json'},
    display: {surfaces: [{id: 'frame', viewport: 'desk', layer: 'regular', extent: {mode: 'fixed', width, height, unit: 'dip'}}]},
    cameras: [{id: 'front', projection: 'orthographic', eye: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0], orthoHeight: height / ppwu, near: .1, far: 12}],
    viewports: [{id: 'desk', camera: 'front'}], rendering: {msaa: 1}});
  put('fog-orient.gdshader', `shader_type fog;
void fog() {
  DENSITY = SDF < -0.035 ? 0.9 : 0.0;
  float end_color = UVW.x > 0.5 ? 1.0 : 0.0;
  EMISSION = vec3(end_color, 1.0 - end_color, WORLD_POSITION.y > 0.86 ? 0.7 : 0.0);
}
`);
  put('fog-orient.model.json', {format: 'domiro.model/1', meshes: ['fog-orient.mesh']});
  const vertices = [[-2.9,-2.3,-2],[2.9,-2.3,-2],[2.9,2.3,-2],[-2.9,2.3,-2],
    [.68,.65,2.5],[.99,.65,2.5],[.99,1.01,2.5],[.68,1.01,2.5]].map((position,i) => ({id:`v${i}`,position}));
  put('fog-orient.mesh', {format:'domiro.mesh/1',vertices,faces: [0,4].map(i => ({id:`quad${i}`,
    material:'fog-orient.material.json',corners: vertices.slice(i,i+4).map(({id})=>({vertex:id,uv:[0,0],normal:[0,0,1]}))}))});
  put('fog-orient.material.json',{format:'domiro.material/1',fragment:{nodes:[{id:'navy',op:'constant',value:[0,0,.2]}],output:'navy'}});

  assert.throws(() => compile([{...base,rotation:[0,0,0,0]}]),/rotation: expected a unit XYZW quaternion/);
  assert.throws(() => compile([{...base,rotation:[0,0,1]}]),/rotation: expected a unit XYZW quaternion/);
  assert.throws(() => compile([{...base,rotation:[0,0,'0',1]}]),/rotation\[2\]/);
  assert.throws(() => compile([{...base,shape:'world',rotation:[0,0,0,1]}]),/world fog volumes cannot rotate/);
  save('clear',compile([]));
  save('identity',compile([base]));
  save('identity-explicit',compile([{...base,rotation:[0,0,0,1]}]));
  save('box',compile([{...base,shape:'box',rotation}]));
  const turned = compile([{...base,rotation}]);
  save('turned',turned);
  const text = (name: string) => {
    const data = turned.get(name)!;
    return typeof data === 'string' ? data : new TextDecoder().decode(data);
  };
  const manifestRows = JSON.parse(text('app.manifest.json'));
  const wire = text('scene.render');
  for (const [name, invalid] of [
    ['zero','rotation 0 0 0 0'], ['short','rotation 0 0 1'], ['non-finite','rotation 0 0 NaN 1'],
    ['trailing','rotation 0 0 0 1 1'], ['world','rotation 0 0 0 1'],
  ]) {
    const tampered = wire.replace(/^(fog_volume .*?)rotation .*$/m, (_, prefix: string) =>
      `${name === 'world' ? prefix.replace(' ellipsoid ', ' world ') : prefix}${invalid}`);
    assert.notEqual(tampered,wire);
    const files = new Map(turned);
    files.set('scene.render',new TextEncoder().encode(tampered));
    files.set('app.manifest.json',new TextEncoder().encode(JSON.stringify({...manifestRows,
      shaderPrograms:{...manifestRows.shaderPrograms,sceneSha256:sha(tampered)}})));
    save(`invalid-${name}`,files);
  }
} finally {
  rmSync(source,{recursive:true,force:true});
}

function render(name: string, expected?: RegExp) {
  const dir = join(evidence, name), file = join(dir, 'frame.tga'), manifest = join(dir, 'app.manifest.json');
  const result = Bun.spawnSync([resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend','vulkan','--output',file],{timeout:30_000});
  const stderr = result.stderr.toString();
  if (expected) {
    assert.notEqual(result.exitCode,0);
    assert.match(stderr,expected);
    assert(!existsSync(file));
    console.log(`${name}: ${stderr.trim()}`);
    return Buffer.alloc(0);
  }
  assert.equal(result.exitCode,0,`${name}: ${stderr}`);
  assert.match(stderr,/^backend=vulkan\s*$/m);
  assert.match(stderr,/^known_software=no\s*$/m);
  assert.match(stderr,/^fallback_reason=\s*$/m);
  if(name==='turned') console.log(stderr.trim());
  const frame = readFileSync(file);
  assert.deepEqual([frame[2],frame.readUInt16LE(12),frame.readUInt16LE(14),frame[16],frame[17]],[2,width,height,32,0x28]);
  return frame;
}
const at = (frame: Buffer, x: number, y: number) => {
  const i = 18 + 4 * (width * Math.floor(height/2-y*ppwu) + Math.floor(width/2+x*ppwu));
  return [frame[i+2]!,frame[i+1]!,frame[i]!,frame[i+3]!];
};
const clear = render('clear'), identity = render('identity'), identityExplicit = render('identity-explicit');
const turned = render('turned'), box = render('box');
assert(identity.equals(identityExplicit),'omitted rotation changed identity output');
const front = at(turned,.84,.82), back = at(turned,.52,.52), worldHigh = at(turned,1.16,1.16), localNegative = at(turned,-1.1,-1.1);
const plain = at(clear,0,0);
assert.deepEqual(front,at(clear,.84,.82));
assert.deepEqual(at(identity,1.16,1.16),plain);
assert(at(identity,1.16,0)[0]!>100);
assert.deepEqual(at(turned,1.16,0),plain);
assert.deepEqual(at(turned,1.16,-1.16),plain);
assert(worldHigh[0]!>100 && back[0]!>100 && localNegative[1]!>100 && localNegative[0]!<10,'local UVW.x lobes must follow the proper rotation');
assert(worldHigh[2]!>back[2]!+50,'WORLD_POSITION.y must remain in world coordinates');
const sdfCorner = at(turned,1.12,1.75), boxCorner = at(box,1.12,1.75);
assert.deepEqual(sdfCorner,plain);
assert(boxCorner[0]!>60,'same sample is inside the oriented box but outside the ellipsoid SDF');
render('invalid-zero',/fog rotation requires a unit XYZW quaternion/);
render('invalid-short',/missing shader artifact field/);
render('invalid-non-finite',/fog rotation requires a unit XYZW quaternion/);
render('invalid-trailing',/unexpected trailing fog volume fields/);
render('invalid-world',/world fog volumes cannot rotate/);
console.log(JSON.stringify({plain,front,back,worldHigh,localNegative,sdfCorner,boxCorner},null,2));
