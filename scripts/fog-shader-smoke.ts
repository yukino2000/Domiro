// SPDX-License-Identifier: MIT
// Exercises directly loaded headless Vulkan fog.
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { fixtureBytes } from './fixture-bytes';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import os from 'node:os';
import { compileScenePackage } from '../cli/app-pack';

const argv = process.argv.slice(2);
assert.equal(argv.length, 5, 'Usage: bun scripts/fog-shader-smoke.ts PLAYER UNIFORM_SMOKE GODOT_TOOL_DIR GLSLANG_DIR NEW_EVIDENCE_DIR');
const [player, uniformSmoke, godotDirectory, glslangDirectory, evidence] = argv.map(path => resolve(path)) as [string,string,string,string,string];
mkdirSync(evidence);
const source = join(evidence, 'author');
mkdirSync(source);
const sha = (data: string | Uint8Array) => createHash('sha256').update(data).digest('hex');
const put = (name: string, value: unknown) => writeFileSync(join(source, name), fixtureBytes(value));
const project = {
  format: 'domiro.project/1', application: {id: 'proof.fog', entryScene: 'stage.scene.json'},
  display: {surfaces: [{id: 'frame', viewport: 'desk', layer: 'regular', extent: {mode: 'fixed', width: 192, height: 128, unit: 'dip'}}]},
  cameras: [{id: 'front', projection: 'orthographic', eye: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0], orthoHeight: 4, near: 0.1, far: 12}],
  viewports: [{id: 'desk', camera: 'front'}],
  rendering: {msaa: 1},
  shaderGlobals: {greenDensity: {type: 'float', value: 0.75}},
  actions: {sources: ['change.action.json']},
  mcp: {tools: [{name: 'change', action: 'fog.change', description: 'Animate the density.', inputSchema: {type: 'object', properties: {}, additionalProperties: false}}]},
  presentation: {bindings: [{action: 'change', marker: 'go', op: 'property.play', clip: 'thin'}]},
  propertyClips: [{id: 'thin', duration: 2, tracks: [{target: {fogVolume: 'red', property: 'uniforms.fade'}, keys: [{time: 0, value: 1}, {time: 2, value: 0}]}]}],
};
put('change.action.json', {format: 'domiro.action/1', id: 'fog.change', plan: {lane: 'foreground', channels: [], root: {op: 'emit', marker: 'go'}}});
put('stage.model.json', {format: 'domiro.model/1', meshes: ['blocker.mesh']});
const corners = [[-0.35,-0.4,2.5],[0.35,-0.4,2.5],[0.35,0.4,2.5],[-0.35,0.4,2.5]].map((position,i) => ({id: `p${i}`, position}));
put('blocker.mesh', {format: 'domiro.mesh/1', vertices: corners,
  faces: [{id: 'card', material: 'navy.material.json', corners: corners.map(({id}) => ({vertex: id, uv: [0,0]}))}]});
put('navy.material.json', {format: 'domiro.material/1', baseColorFactor: [0,0,0.8,1]});
writeFileSync(join(source, 'red.gdshader'), `shader_type fog;
uniform float fade = 1.0;
float coarse(float y) { return smoothstep(0.22,0.45,y); }
void fog() {
  DENSITY = fade * coarse(UVW.y);
  ALBEDO = vec3(0.25,0.0,0.0);
  EMISSION = vec3(0.75,0.0,0.0);
}
`);
writeFileSync(join(source, 'green.shader'), `shader_type fog;
global uniform float greenDensity;
void fog() {
  DENSITY = greenDensity * (1.0 - smoothstep(-0.15,0.0,SDF));
  ALBEDO = vec3(0.0,1.0,0.0);
  EMISSION = vec3(0.0,0.55,0.0);
}
`);
const red = {id: 'red', shape: 'box', position: [-0.45,0,0], size: [3,2,2], shader: 'red.gdshader'};
const green = {id: 'green', shape: 'ellipsoid', position: [0.45,0,0], size: [3,2,2], shader: 'green.shader'};
const shared = {...red, id: 'shared', position: [2.45,0,0], size: [0.85,2,2], uniforms: {fade: 0.55}};
const writeScene = (fogVolumes: unknown[], sky?: string) => put('stage.scene.json', {
  format: 'domiro.scene/1', instances: [{id: 'card', model: 'stage.model.json'}],
  fogVolumes, ...(sky && {environment: {sky: {shader: sky}}}),
});
const shaderTools = {godotDirectory, glslangDirectory};
function compile() {
  return compileScenePackage(source, {shaderTools});
}
function install(name: string) {
  const result = compile();
  const dir = join(evidence, name);
  mkdirSync(dir);
  for (const [file, content] of result.files) writeFileSync(join(dir, file), content);
  const path = join(dir, 'app.manifest.json');
  return {path, ...result};
}
put('domiro.project.json', project);
writeScene([red, green, shared]);
const app = install('packed');
assert.equal(app.manifest.shaderPrograms?.programs.length, 2, 'volumes must share their content-addressed program');
writeScene([red, red]);
assert.throws(compile, /unique fog volume identifier/);
writeScene([{...red, size: [0,2,2]}]);
assert.throws(compile, /expected world units/);
writeScene([{...red, uniforms: {fade: [1,2]}}]);
assert.throws(compile, /finite binary32/);
writeFileSync(join(source, 'wrong.shader'), 'shader_type spatial;\nrender_mode unshaded;\nvoid fragment() { ALBEDO = vec3(1.0); }');
writeScene([{...red, shader: 'wrong.shader'}]);
assert.throws(compile, /expected shader_type fog/);
writeScene([]);
put('domiro.project.json', {...project, shaderGlobals: undefined, actions: undefined, mcp: undefined, propertyClips: undefined, presentation: undefined});
// A non-shader render still needs the same actual projection.
const clear = install('clear');
put('domiro.project.json', {...project, rendering: {msaa: 4}});
writeScene([red, green, shared]);
const msaa = install('msaa');
put('domiro.project.json', project);
const foregroundFog = {...red, id: 'foreground', position: [0,0,3.2], size: [1,1,1]};
writeFileSync(join(source, 'sky.shader'), 'shader_type sky; void sky() { COLOR = vec3(0.03, 0.08, 0.3); }');
writeFileSync(join(source, 'clear-sky.shader'), 'shader_type sky; render_mode disable_fog; void sky() { COLOR = vec3(0.03, 0.08, 0.3); }');
writeScene([red, green, shared, foregroundFog], 'sky.shader');
const skyFog = install('sky-fog');
writeScene([red, green, shared, foregroundFog], 'clear-sky.shader');
const clearSky = install('clear-sky');
const {orthoHeight: _, ...camera} = project.cameras[0]!;
const perspective = {...project, cameras: [{...camera, projection: 'perspective', fovYDegrees: 42}]};
put('domiro.project.json', perspective);
writeScene([red, green, shared]);
const perspectiveFog = install('perspective-fog');
put('domiro.project.json', {...perspective, shaderGlobals: undefined, actions: undefined, mcp: undefined, propertyClips: undefined, presentation: undefined});
writeScene([]);
const perspectiveClear = install('perspective-clear');
put('domiro.project.json', project);
writeScene([red, green, shared]);

function run(binary: string, args: string[], expected?: RegExp) {
  const result = Bun.spawnSync([binary,...args], {stdout: 'pipe', stderr: 'pipe'});
  const text = result.stdout.toString() + result.stderr.toString();
  if (expected) { assert.notEqual(result.exitCode, 0, text); assert.match(text, expected); }
  else { assert.equal(result.exitCode, 0, text); assert.match(text, /backend=vulkan\r?\n/); assert.match(text, /known_software=no/); }
  return text.trim();
}
function render(fixture: typeof app, name: string, expected?: RegExp) {
  const path = join(evidence, `${name}.tga`);
  const text = run(player, ['--render-manifest', fixture.path, '--backend', 'gpu', '--gpu-backend', 'vulkan', '--output', path], expected);
  return {path, text};
}
function frame(path: string) {
  const bytes = readFileSync(path), w = bytes.readUInt16LE(12), h = bytes.readUInt16LE(14);
  assert.deepEqual([w,h,bytes[16],bytes[17]], [192,128,32,0x28]);
  return (x: number,y: number) => {
    const i = 18 + (Math.round((2-y)/4*h)*w + Math.round((x+3)/6*w))*4;
    return [bytes[i+2]!,bytes[i+1]!,bytes[i]!,bytes[i+3]!];
  };
}
function badFog(name: string, rewrite: (parts: string[][]) => void, programMode?: string) {
  const directory = join(evidence, name);
  mkdirSync(directory);
  let programs = app.manifest.shaderPrograms!.programs;
  const rows = String(app.files.get('scene.render')).trimEnd().split('\n').map(line => line.split(' '));
  rewrite(rows);
  if (programMode) {
    const [old] = programs;
    const bytes = Buffer.from(app.files.get(old!) as Uint8Array).toString('ascii').replace('\nmode fog\n', `\nmode ${programMode}\n`);
    const artifact = `shader-${sha(bytes)}.dsh`;
    for (const row of rows) if (row[0] === 'fog_volume' && row[9] === old) row[9] = artifact;
    writeFileSync(join(directory, artifact), bytes);
    programs = programs.map(path => path === old ? artifact : path).sort();
  }
  const scene = rows.map(row => row.join(' ')).join('\n') + '\n';
  const manifest = {...app.manifest, shaderPrograms: {...app.manifest.shaderPrograms!, programs, sceneSha256: sha(scene)}};
  for (const [path, content] of app.files) writeFileSync(join(directory, path), content);
  writeFileSync(join(directory, 'scene.render'), scene);
  const path = join(directory, 'app.manifest.json');
  const bytes = JSON.stringify(manifest);
  writeFileSync(path, bytes);
  return {...app, path};
}
const fogRow = (rows: string[][]) => rows.find(row => row[0] === 'fog_volume')!;
render(badFog('duplicate', rows => rows.splice(rows.indexOf(fogRow(rows)), 0, fogRow(rows))),
  'duplicate-deny', /duplicate fog volume ID/);
render(badFog('bad-uniforms', rows => { fogRow(rows)[10] = '99'; }),
  'uniform-count-deny', /fog uniform count differs/);
render(badFog('bad-reference', rows => { fogRow(rows)[9] = `shader-${'0'.repeat(64)}.dsh`; }),
  'reference-deny', /authorized|undeclared/i);
render(badFog('bad-mode', () => {}, 'spatial'), 'mode-deny', /mode.*host|mode.*fog/i);
const multisample = frame(render(msaa, 'msaa-fog').path);
const rendered = render(app, 'fog');
const p = frame(rendered.path), c = frame(render(clear, 'reference').path);
const points = {red: p(-1.2,0.45), green: p(1.25,0), overlap: p(0.65,0), blocker: p(0,0), clean: c(0,0),
  low: p(-1.2,-0.8), outsideSdf: p(1.75,0.76), insideSdf: p(1.75,0), shared: p(2.45,0.4)};
console.log(rendered.text, JSON.stringify(points));
assert(points.red[0]! > 120 && points.red[1]! < 15);
assert(points.green[1]! > 110 && points.green[0]! < 15);
assert(points.overlap[0]! > 55 && points.overlap[1]! > 55);
assert.deepEqual(points.blocker, points.clean, 'foreground must occlude all fog behind it');
assert.deepEqual(multisample(0,0),points.blocker,'foreground samples must occlude all mist behind the blocker');
assert(multisample(0.65,0)[0]!>55 && multisample(0.65,0)[1]!>55,'both volume programs must contribute under MSAA');
assert(points.blocker[2]! > 100);
assert(points.low[3]! < 15 && points.red[3]! > 120, 'UVW should cut density on lower slice');
assert(points.outsideSdf[3]! < 20 && points.insideSdf[3]! > points.outsideSdf[3]! + 40, 'explicit SDF must cut its AABB corners');
const samples = join(evidence, 'animated');
mkdirSync(samples);
console.log(run(uniformSmoke, [app.path, 'vulkan', samples]));
const sample = (name: string) => frame(join(samples, `${name}.tga`));
const rest = sample('rest'), first = sample('first'), half = sample('half'), end = sample('end');
const region = (read: ReturnType<typeof frame>) => read(-1.2,0.45);
assert.deepEqual(region(rest), region(first));
assert(region(first)[3]! > region(half)[3]! + 20 && region(half)[3]! > region(end)[3]! + 20);
assert(region(end)[3]! < 5);
assert.deepEqual(region(end), region(sample('held')));
assert.deepEqual(region(first), region(sample('replay')));
assert.deepEqual(rest(2.45,0.4), end(2.45,0.4), 'shared program sibling must retain its independent binding');
assert.deepEqual(rest(1.25,0), end(1.25,0), 'animating one volume must not affect a different program');
console.log('Fog Vulkan pixels: two overlapping programs, foreground depth, UVW, SDF, shared program binding isolation, interpolated/held/replayed named uniform.', [rest,half,end].map(region));
const skyFogPixels = frame(render(skyFog, 'sky-with-fog').path);
const clearSkyPixels = frame(render(clearSky, 'sky-excludes-fog').path);
assert(skyFogPixels(-1.2,0.45)[0]! > clearSkyPixels(-1.2,0.45)[0]! + 50, 'disable_fog must suppress fog on the sky background');
assert.deepEqual(skyFogPixels(0,0), clearSkyPixels(0,0), 'disable_fog must not affect fog in front of opaque geometry');
assert(clearSkyPixels(0,0)[0]! > c(0,0)[0]! + 50, 'front volume must be accumulated before the geometry depth');
console.log('Sky disable_fog background / foreground:', skyFogPixels(-1.2,0.45), clearSkyPixels(-1.2,0.45), clearSkyPixels(0,0));
const perspectiveFogPixels = frame(render(perspectiveFog, 'perspective-visible').path);
const perspectiveClearPixels = frame(render(perspectiveClear, 'perspective-reference').path);
assert.deepEqual(perspectiveFogPixels(0,0), perspectiveClearPixels(0,0), 'perspective depth reconstruction must occlude background fog');
assert(perspectiveFogPixels(-1.5,0.45)[0]! > 100, 'perspective projection must show otherwise unoccluded fog');
console.log('Perspective blocker / unoccluded:', perspectiveFogPixels(0,0), perspectiveFogPixels(-1.5,0.45));
