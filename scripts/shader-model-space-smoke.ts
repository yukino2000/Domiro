// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {mkdtempSync, mkdirSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';
import { fixtureBytes } from './fixture-bytes';

const [probe, player, godot, glslang, ...backends] = process.argv.slice(2);
assert(probe && player && godot && glslang && backends.length &&
  backends.every(x => x === 'vulkan' || x === 'opengl'),
  'usage: bun scripts/shader-model-space-smoke.ts PROBE PLAYER|- GODOT_DIR GLSLANG_DIR BACKEND...');
const writes: string[] = [];
const output = mkdtempSync(join(os.tmpdir(), 'domiro-model-shader-'));
const source = join(output,'author');
mkdirSync(source);
const raw = (name: string, content: string | Buffer) => {
  const path = join(source, name);
  writeFileSync(path, content, {flag:'wx'});
  writes.push(path);
};
const put = (name: string, value: object) => raw(name, fixtureBytes(value));
const run = (...argv: string[]) => {
  const proc = Bun.spawnSync(argv, {timeout: 45_000});
  assert.equal(proc.exitCode, 0, `${argv[0]} ${argv[1]} ${argv[6] ?? argv[2] ?? ''}\n${proc.stderr}\n${proc.stdout}`);
  return proc.stdout.toString();
};
try {
  const options = {shaderTools: {godotDirectory: resolve(godot), glslangDirectory: resolve(glslang)}};
  const mesh = 'ms-witness.mesh', rig = 'ms-witness.rig.json', material = 'ms-witness.material.json';
  const marker = {format:'domiro.project/1', application:{id:'domiro.conformance.model-shader', entryScene:'ms-witness.scene.json'},
    display:{surfaces:[{id:'main', viewport:'view', layer:'regular', extent:{mode:'fixed', unit:'dip', width:200, height:200}}]},
    cameras:[{id:'witness', projection:'orthographic', eye:[0,0,5], target:[0,0,0], up:[0,1,0], orthoHeight:4}],
    viewports:[{id:'view', camera:'witness'}],
    rendering:{temporalAA:true},
    deformation:[{instance:'posed', rig, skins:[{mesh, skin:'ms-witness.skin.json'}], clips:{rise:'ms-rise.clip.json'}}]};
  put('domiro.project.json', marker);
  const model = 'ms-witness.model.json';
  put('ms-witness.scene.json', {format:'domiro.scene/1', lights:[{id:'key', type:'directional', direction:[0,0,1], color:[1,1,1], intensity:1}],
    instances:[{id:'still', model, transform:{translation:[-1,0,0]}},
      {id:'posed', model, transform:{translation:[1,0,0], rotation:[0,0,Math.SQRT1_2,Math.SQRT1_2], scale:[1.5,1,2]}}]});
  put(model, {format:'domiro.model/1', meshes:[mesh]});
  const vertices = [[-.24,-.24,0],[.24,-.24,0],[0,.24,0]].map((position,i) => ({id:`v${i}`, position, weights:{root:1}}));
  put(mesh, {format:'domiro.mesh/1', vertices, faces:[{id:'triangle', material, corners:vertices.map(({id}) => ({vertex:id, uv:[0,0], normal:[0,0,1]}))}]});
  put(rig, {format:'domiro.rig/1', id:'witness', joints:[{id:'root', parent:null}]});
  const identity = [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
  put('ms-witness.skin.json', {format:'domiro.skin/1', rig:'witness', mesh, modelFromRig:identity, inverseBind:{root:identity}});
  put('ms-rise.clip.json', {format:'domiro.clip/1', rig:'witness', duration:1,
    tracks:[{joint:'root', translation:[{time:0, value:[0,0,0]}, {time:1, value:[0,.5,0]}]}]});
  raw('ms-witness.gdshader', `shader_type spatial;
render_mode unshaded, cull_disabled;
void vertex() { VERTEX.x += 0.65 + MODEL_MATRIX[3].x * 0.22 + (NORMAL.z - 1.0) * 0.20; }
void fragment() { ALBEDO = vec3(1.0, 0.0, 0.0); }
`);
  put(material, {format:'domiro.material/1', shader:'ms-witness.gdshader'});
  const {manifest, files} = compileScenePackage(source, options);
  assert.ok(manifest.renderScene && manifest.shaderPrograms);
  for (const [name, content] of files) {
    const path = join(output, name);
    mkdirSync(dirname(path), {recursive:true});
    writeFileSync(path, content);
  }
  const manifestPath = join(output, 'app.manifest.json');
  if (player !== '-') run(resolve(player), '--check-manifest', manifestPath);
  writeFileSync(join(source,'domiro.project.json'), JSON.stringify({...marker,
    interaction:{grabs:[{instance:'still', mesh, face:'triangle', mode:'static'}]}}));
  assert.throws(() => compileScenePackage(source, options), /vertex-deformed faces cannot grant pointer grabs/);
  for (const backend of backends) console.log(run(resolve(probe), manifestPath, backend).trim());
  if (player !== '-') for (const backend of backends) {
    const tga = join(output, `${backend}.tga`);
    run(resolve(player), '--render-manifest', manifestPath, '--backend', 'gpu', '--gpu-backend', backend,
      '--output', tga);
    const frame = readFileSync(tga);
    assert.equal(frame[2], 2); // Uncompressed BGRA.
    assert.equal(frame[16], 32);
    assert.equal(frame.readUInt16LE(12), 200);
    assert.equal(frame.readUInt16LE(14), 200);
    for (const [x,y,visible] of [[71,100,true],[150,34,true],[50,100,false]] as const) {
      const row = frame[17]! & 32 ? y : 199-y;
      const pixel = 18 + frame[0]! + (row*200+x)*4;
      assert.equal(frame[pixel+3], visible ? 255 : 0, `${backend} stock Player rest coverage at ${x},${y}`);
      if (visible) assert.ok(frame[pixel+2]! >= 240 && !frame[pixel+1] && !frame[pixel], `${backend} stock Player color`);
    }
    assert.ok(frame.subarray(18+frame[0]!).some((value,i) => i%4===3 && value>0 && value<255),
      `${backend} stock Player TAA final must accumulate fractional edge coverage`);
  }
} finally {
  for (const file of writes.reverse()) unlinkSync(file);
  if (process.env.DOMIRO_MODEL_SMOKE_KEEP_PACK === '1') console.error(`preserved fixture: ${output}`);
  else rmSync(output, {recursive:true, force:true});
}
