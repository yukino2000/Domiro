// SPDX-License-Identifier: MIT
// Run with matched Player, private Godot frontend and glslang. Never launches
// an overlay or touches the real user profile. Inputs are unmodified Godot source.
import assert from 'node:assert/strict';
import { fixtureBytes } from './fixture-bytes';
import {createHash} from 'node:crypto';
import {cpSync, mkdtempSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import os, {tmpdir} from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [executable, godotDirectory, glslangDirectory, ...requested] = process.argv.slice(2);
const rendererMode = requested.includes('--renderer');
if (rendererMode) requested.splice(requested.indexOf('--renderer'), 1);
const referenceAt = requested.indexOf('--upstream');
const referenceFile = referenceAt < 0 ? undefined : requested.splice(referenceAt, 2)[1];
const backends = requested.length ? requested : ['vulkan'];
assert(executable && godotDirectory && glslangDirectory && (referenceAt < 0 || referenceFile) &&
  backends.every(x => x === 'vulkan' || x === 'opengl'),
  'usage: bun scripts/spatial-lighting-smoke.ts PLAYER GODOT_TOOL_DIR GLSLANG_DIR [vulkan|opengl ...] [--upstream REFERENCE.json]; use RENDERER and --renderer to test the packaged scene directly');
const options = {shaderTools: {godotDirectory: resolve(godotDirectory), glslangDirectory: resolve(glslangDirectory)}};
const sha = (data: Uint8Array | string) => createHash('sha256').update(data).digest('hex');
const width = 96, height = 96;
type Vec3 = [number, number, number];
type Directional = { id: string; type: 'directional'; direction: Vec3; intensity: number; color: Vec3 };
const lamp = (id: string, direction: Vec3, intensity: number, color: Vec3): Directional =>
  ({id, type: 'directional', direction, intensity, color});
const key = lamp('key', [0, 0.6, 0.8], 0.65, [1, 0.25, 0.0625]);
const fill = lamp('fill', [0.8, 0, 0.6], 0.5, [0.0625, 0.5, 1]);
const rear = lamp('rear', [0, 0.6, -0.8], 0.7, [0.75, 0.5, 0.25]);
const cases = { none: [], key: [key], dual: [key, fill], reverse: [fill, key], rear: [rear] };
const shaders = ['default', 'burley', 'custom'] as const;
type Shader = typeof shaders[number];
const upstream = referenceFile ? JSON.parse(readFileSync(referenceFile, 'utf8')) : undefined;
if (upstream) {
  assert.equal(upstream.engine.major, 4);
  assert.equal(upstream.engine.minor, 8);
  assert.equal(upstream.engine.status, 'rc1');
  assert.equal(upstream.driver, 'vulkan');
  assert.equal(upstream.renderer, 'mobile');
  console.log(JSON.stringify({engine: upstream.engine, driver: upstream.driver, renderer: upstream.renderer,
    adapter: upstream.adapter, output: 'Mobile viewport after Linear tone mapping and unorm sRGB quantization'}));
}
const probes = [[26, 30], [48, 48], [65, 63]] as const;
const unit = (a: Vec3): Vec3 => {
  const length = Math.hypot(...a);
  return [a[0] / length, a[1] / length, a[2] / length];
};
const clamp = (v: number) => Math.max(0, Math.min(v, 1));
const encode = (v: number) => Math.round(255 * (v <= 0.0031308 ? 12.92 * clamp(v) : 1.055 * clamp(v) ** (1 / 2.4) - 0.055));

// Independent numeric oracle of the sibling 4.8 RC Mobile equations. Inputs
// are scene-linear; compare TGA after Domiro's Standard sRGB view transform.
// Camera roll gives view X = world Y, view Y = -world X; Godot derives VIEW
// from the surface position even for orthographic projection.
function reference(shader: Shader, lights: Directional[], x: number, y: number) {
  const albedo = shader === 'custom' ? [0.5, 0.4, 0.25] : [0.45, 0.30, 0.15];
  const emission = shader === 'custom' ? [0.02, 0.01, 0.04] : [0.015, 0.025, 0.035];
  const roughness = shader === 'custom' ? 0.5 : 0.55;
  const metallic = shader === 'custom' ? 0.25 : 0.20;
  const v = unit([1 - (x + .5) / 48, (y + .5) / 48 - 1, 2]);
  const diffuse = [0, 0, 0], specular = [0, 0, 0];
  for (const light of lights) {
    const l = unit([light.direction[1], -light.direction[0], light.direction[2]]);
    const h = unit([l[0] + v[0], l[1] + v[1], l[2] + v[2]]);
    const lh = clamp(l[0] * h[0] + l[1] * h[1] + l[2] * h[2]);
    const nl = clamp(l[2]), nv = Math.max(1e-4, v[2]);
    const nh = clamp(h[2]);
    for (let i = 0; i < 3; i++) {
      const intensity = light.intensity * light.color[i]!;
      if (shader === 'custom') {
        diffuse[i] = 0.5 * diffuse[i]! + intensity * (0.5 * nl + Math.max(l[0], 0) * .1) + .005;
        specular[i]! += light.intensity * light.color[2-i]! * albedo[0]! * roughness * metallic * nv;
      } else if (shader === 'burley') {
        const fd90 = 2 * lh * lh * roughness - 0.5;
        diffuse[i]! += intensity * nl * (1 + fd90 * (1 - nv) ** 5) * (1 + fd90 * (1 - nl) ** 5);
      } else {
        diffuse[i]! += intensity * nl;
        const alpha = roughness ** 2;
        const distribution = (alpha / (1 - nh * nh + (nh * alpha) ** 2)) ** 2;
        const visibility = 0.5 / ((1 - alpha) * 2 * nl * nv + alpha * (nl + nv));
        const f0 = albedo.map(c => (1 - metallic) * (0.16 * 0.65 ** 2) + metallic * c);
        const f90 = Math.max(metallic, clamp(16.5 * (f0[0]! + f0[1]! + f0[2]!)));
        specular[i]! += intensity * nl * distribution * visibility * (f0[i]! + (f90 - f0[i]!) * (1 - lh) ** 5);
      }
    }
  }
  return [...emission.map((e, i) => encode(e + albedo[i]! * (1 - metallic) * diffuse[i]! + specular[i]!)), 255];
}

function pixel(data: Buffer, x: number, y: number) {
  assert.equal(data[2], 2, 'uncompressed TGA required');
  assert.equal(data[16], 32);
  assert.equal(data.readUInt16LE(12), width);
  assert.equal(data.readUInt16LE(14), height);
  const row = data[17]! & 32 ? y : height - 1 - y;
  const at = 18 + data[0]! + (row * width + x) * 4;
  return [data[at+2]!, data[at+1]!, data[at]!, data[at+3]!];
}

const root = mkdtempSync(join(tmpdir(), 'domiro-spatial-lighting-'));
try {
  const source = join(root, 'source');
  mkdirSync(source);
  const put = (name: string, value: object) => writeFileSync(join(source, name), fixtureBytes(value));
  for (const shader of shaders) cpSync(join(import.meta.dir, 'spatial-lighting-fixtures', `${shader}.gdshader`), join(source, `${shader}.gdshader`));
  put('domiro.project.json', {format: 'domiro.project/1',
    application: {id: 'domiro.conformance.spatial-lighting', entryScene: 'view.scene.json'},
    display: {surfaces: [{id: 'main', viewport: 'view', layer: 'regular', extent: {mode: 'fixed', unit: 'dip', width, height}}]},
    cameras: [{id: 'camera', projection: 'orthographic', eye: [0,0,2], target: [0,0,0], up: [-1,0,0], orthoHeight: 2}],
    viewports: [{id: 'view', camera: 'camera'}]});
  put('quad.model.json', {format: 'domiro.model/1', meshes: ['quad.mesh']});
  put('quad.mesh', {format: 'domiro.mesh/1',
    vertices: [[-.7,-.7,0],[-.7,.7,0],[.7,.7,0],[.7,-.7,0]].map((position, i) => ({id: `v${i}`, position})),
    faces: [{id: 'quad', material: 'surface.material.json', corners: [[0,1],[0,0],[1,0],[1,1]].map((uv, i) =>
      ({vertex: `v${i}`, uv, normal: [0,0,1]}))}]});
  for (const shader of shaders) {
    const shaderSha256 = sha(readFileSync(join(source, `${shader}.gdshader`)));
    if (upstream) assert.equal(upstream.sha256[shader], shaderSha256);
    put('surface.material.json', {format: 'domiro.material/1', shader: `${shader}.gdshader`});
    for (const [name, lights] of Object.entries(cases)) {
      put('view.scene.json', {format: 'domiro.scene/1', instances: [{id: 'quad', model: 'quad.model.json'}], lights});
      const built = compileScenePackage(source, options);
      const frameDir = join(root, `${shader}-${name}`);
      for (const [file, content] of built.files) {
        const target = join(frameDir, file);
        mkdirSync(dirname(target), {recursive: true});
        writeFileSync(target, content);
      }
      const manifest = join(frameDir, 'app.manifest.json');
      for (const backend of backends) {
        const frame = join(frameDir, `${backend}.tga`);
        const arguments_: string[] = rendererMode
          ? ['--gpu', '--scene', '--gpu-backend', backend,
            join(frameDir, 'scene.render'), frame, String(width), String(height)]
          : ['--render-manifest', manifest, '--backend', 'gpu', '--gpu-backend', backend,
            '--output', frame];
        const run = Bun.spawnSync([resolve(executable), ...arguments_], {timeout: 40_000});
        assert.equal(run.exitCode, 0, run.stderr.toString());
        const device = Object.fromEntries(run.stderr.toString().trim().split(/\r?\n/).map(line => {
          const sep = line.indexOf('=');
          return [line.slice(0, sep), line.slice(sep + 1)];
        }));
        assert.equal(device.backend, backend, run.stderr.toString());
        assert.equal(device.known_software, 'no');
        assert.equal(device.fallback_reason, '');
        const image = readFileSync(frame);
        assert.deepEqual(pixel(image, 0, 0), [0,0,0,0]);
        const sampled = probes.map(([x,y], probe) => {
          const expected = reference(shader, lights, x, y), actual = pixel(image, x, y);
          assert(actual.every((v, i) => Math.abs(v - expected[i]!) <= (i === 3 ? 0 : 2)),
            `${backend}/${shader}/${name} (${x},${y}) expected ${expected}, got ${actual}`);
          if (upstream) {
            // Godot's light order is renderer-owned; its two order-sensitive
            // cases need only match either authored order, not a specific one.
            const choices: number[][] = shader === 'custom' && (name === 'dual' || name === 'reverse') ?
              ['dual', 'reverse'].map(order => upstream.samples[`${shader}/${order}`][probe]) :
              [upstream.samples[`${shader}/${name}`][probe]];
            assert(choices.some(candidate => actual.every((v, i) => Math.abs(v - candidate[i]!) <= (i === 3 ? 0 : 3))),
              `${backend}/${shader}/${name} (${x},${y}) upstream ${JSON.stringify(choices)}, got ${actual}`);
          }
          return actual;
        });
        console.log(JSON.stringify({device, shader, sha256: shaderSha256, case: name, sampled}));
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
