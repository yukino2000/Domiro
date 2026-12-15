// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import os from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { compileScenePackage } from '../cli/app-pack';

const [probe, player, godotDirectory, glslangDirectory] = process.argv.slice(2);
assert(probe && player && godotDirectory && glslangDirectory,
  'usage: bun scripts/sky-shader-smoke.ts PROBE PLAYER GODOT_TOOL_DIR GLSLANG_TOOL_DIR');
const tools = {shaderTools: {godotDirectory: resolve(godotDirectory), glslangDirectory: resolve(glslangDirectory)}};
const work = mkdtempSync(join(os.tmpdir(), 'domiro-sky-pixels-'));
const source = join(work, 'source');
const sha256 = (bytes: Uint8Array | string) => createHash('sha256').update(bytes).digest('hex');

function execute(args: string[], reject?: RegExp) {
  const result = Bun.spawnSync(args, {timeout: 40_000});
  const evidence = `${result.stdout.toString()}\n${result.stderr.toString()}`;
  if (reject) {
    assert.notEqual(result.exitCode, 0, `${args.join(' ')}\n${evidence}`);
    assert.match(evidence, reject);
  } else assert.equal(result.exitCode, 0, `${args.join(' ')}\n${evidence}`);
  return evidence;
}

function pixels(bytes: Buffer) {
  const w = bytes.readUInt16LE(12), h = bytes.readUInt16LE(14);
  assert.equal(w, 192); assert.equal(h, 96); assert.equal(bytes[16], 32);
  const y = (bytes[17]! & 32) ? 47 : h - 48;
  return [20, 96, 171].map(x => {
    const p = 18 + bytes[0]! + ((y * w + x) * 4);
    return [bytes[p + 2]!, bytes[p + 1]!, bytes[p]!, bytes[p + 3]!];
  });
}

const pixelValue = (linear: number) => Math.round((linear <= .0031308 ? 12.92 * linear : 1.055 * linear ** (1 / 2.4) - .055) * 255);
const frameNames = ['rest', 'first', 'half', 'end', 'held', 'replay'] as const;

function pack(release: string, profile?: string) {
  const {files} = compileScenePackage(source, {...tools, profile});
  for (const [name, content] of files) {
    const path = join(release, name);
    mkdirSync(dirname(path), {recursive: true});
    writeFileSync(path, content);
  }
  const manifest = join(release, 'app.manifest.json');
  return {manifest};
}

try {
  cpSync(resolve(import.meta.dir, '../examples/authored-sky'), source, {recursive: true});
  
  const input = readFileSync(join(source, 'bands.gdshader'));
  const scenePath = join(source, 'sky.scene.json');
  const author = JSON.parse(readFileSync(scenePath, 'utf8'));
  writeFileSync(scenePath, JSON.stringify({...author, environment: {sky: {shader: '../missing.gdshader'}}}));
  assert.throws(() => compileScenePackage(source, tools), /environment\.sky\.shader: expected a project-root-relative path/);
  const witnesses: Buffer[][] = [];
  for (const ext of ['gdshader', 'shader']) {
    writeFileSync(join(source, `bands.${ext}`), input);
    writeFileSync(scenePath, JSON.stringify({...author, environment: {sky: {...author.environment.sky, shader: `bands.${ext}`}}}));
    const release = join(work, ext);
    const {manifest} = pack(release);
    const initial = join(release, 'player.tga');
    const run = [resolve(player), '--render-manifest', manifest, '--backend', 'gpu', '--gpu-backend', 'vulkan'];
    assert.equal(existsSync(initial), false);
    const command = [resolve(player), '--render-manifest', manifest, '--output', initial];
    execute([...command, '--backend', 'gpu', '--gpu-backend', 'opengl'], /sky.*requires? Vulkan/i);
    execute([...command, '--backend', 'cpu'], /(?:CPU|sky.*Vulkan)/i);
    assert.equal(existsSync(initial), false);
    const actual = execute([...run, '--output', initial]);
    assert.match(actual, /\bvulkan\b/i);
    assert.doesNotMatch(actual, /llvmpipe|lavapipe|swiftshader|software device/i);
    console.log(execute([resolve(probe), manifest, 'vulkan', release]).trim());
    const frames = frameNames.map(name => readFileSync(join(release, `${name}.tga`)));
    witnesses.push(frames);
    assert.deepEqual(readFileSync(initial), frames[0], 'Player and frame-step probe must agree at rest');
    assert.deepEqual(frames[0], frames[1], 'first key must match rest');
    assert.deepEqual(frames[3], frames[4], 'clip endpoint must hold');
    assert.deepEqual(frames[1], frames[5], 'replay must return to the first key');
    const reports = [0, 2, 3].map(index => pixels(frames[index]!));
    for (const [frame, report] of reports.entries()) {
      const expectedBlue = pixelValue([.04, .42, .8][frame]!);
      // Preserve geometry ownership regardless of the animated sky color.
      assert(report[1]![0] === 0 && report[1]![1]! > 130 && report[1]![2] === 0 && report[1]![3] === 255,
        `foreground pixel was obscured: ${JSON.stringify(report)}`);
      for (const [sample, x] of [[0, 20], [2, 171]]) {
        const rx = (2 * (x + .5) / 192 - 1) * Math.tan(Math.PI / 6) * 2;
        const ry = (1 - 2 * 47.5 / 96) * Math.tan(Math.PI / 6);
        const red = pixelValue(.4 + .28 * rx / Math.hypot(rx, ry, 1));
        for (const [channel, expected] of [red, pixelValue(.3125), expectedBlue, 255].entries()) {
          assert(Math.abs(report[sample]![channel]! - expected) <= 3,
            `unexpected sky pass/ray/color at frame ${frame}, x ${x}, channel ${channel}: ${JSON.stringify(report)}`);
        }
      }
    }
    console.log(JSON.stringify({ext, rest: reports[0], half: reports[1], end: reports[2]}));
  }
  assert.deepEqual(witnesses[0], witnesses[1], 'both Godot source suffixes must render the same frames');
  const temporal = join(work, 'temporal');
  const {manifest} = pack(temporal, 'temporal');
  const output = join(temporal, 'player.tga');
  execute([resolve(player), '--render-manifest', manifest, '--backend', 'gpu', '--gpu-backend', 'vulkan',
    '--output', output]);
  const msaa = pixels(readFileSync(output));
  const baseline = pixels(witnesses[0]![0]!);
  for (const [sample, color] of baseline.entries()) for (const [channel, value] of color.entries()) {
    assert(Math.abs(msaa[sample]![channel]! - value) <= 3, `temporal+4x MSAA sky/foreground pixels: ${JSON.stringify(msaa)}`);
  }
  console.log(JSON.stringify({temporal4xMsaa: msaa}));

  const projectPath = join(source, 'domiro.project.json');
  // Exercise the same sky after encoding the animated value in a non-symmetric matrix.
  // Rows reversed or columns compacted without 16-byte padding produce different pixels.
  const project = JSON.parse(readFileSync(projectPath,'utf8'));
  const basis=(level:number)=>[1,level,0,.3,1,0,0,0,1];
  for(const key of project.propertyClips[0].tracks[0].keys)key.value=basis(key.value);
  const matrixSource=input.toString().replace(/uniform float level[^;]*;/,'uniform mat3 level;')
    .replace('HALF_RES_COLOR.g, level);',`HALF_RES_COLOR.g, (level * vec3(1.0, 0.0, 0.0)).y);
        vec2 lod = textureQueryLod(RADIANCE, EYEDIR);
        if (textureQueryLevels(RADIANCE) < 2 || any(isnan(lod))) { COLOR = vec3(1.0, 0.0, 1.0); }`);
  writeFileSync(join(source,'matrix.gdshader'),matrixSource);
  writeFileSync(scenePath,JSON.stringify({...author,environment:{sky:{
    ...author.environment.sky,shader:'matrix.gdshader',uniforms:{level:basis(.04)}
  }}}));
  const originalProject=readFileSync(projectPath,'utf8');
  writeFileSync(projectPath,JSON.stringify(project));
  const matrixDir=join(work,'matrix');
  const matrixPackage=pack(matrixDir);
  writeFileSync(projectPath,originalProject);
  const {format, application, display, cameras, viewports} = JSON.parse(readFileSync(projectPath, 'utf8'));
  writeFileSync(projectPath, JSON.stringify({format, application, display, cameras, viewports}));
  const sunDiscs = {format: 'domiro.scene/1', instances: [], environment: {sky: {shader: 'sun-discs.gdshader'}}};
  const physicalLights = [
    {id: 'small', type: 'directional', direction: [-.42, -.07, -1], color: [1, 0, 0], intensity: .5, angularDiameterDegrees: 12},
    {id: 'large', type: 'directional', direction: [.42, .07, -1], color: [0, 1, 0], intensity: 1, angularDiameterDegrees: 24},
    {id: 'dark', type: 'directional', direction: [0, 0, -1], color: [0, 0, 1], intensity: 0, angularDiameterDegrees: 60},
  ];
  const {angularDiameterDegrees: _, ...withoutSize} = physicalLights[0]!;
  type DiscLight = typeof withoutSize & {angularDiameterDegrees?: number};
  const configurations: {name: string; lights: DiscLight[]}[] = [
    {name: 'both-discs', lights: physicalLights},
    {name: 'default-zero-diameter', lights: [withoutSize, physicalLights[1]!, physicalLights[2]!]},
    {name: 'explicitly-no-lights', lights: []},
  ];
  const packages = configurations.map(({name, lights}) => {
    writeFileSync(scenePath, JSON.stringify({...sunDiscs, lights}));
    const dir = join(work, name);
    return {name, lights, dir, ...pack(dir)};
  });
  rmSync(source, {recursive: true});
  assert.equal(existsSync(source), false, 'hardware light verification must be source-free');
  execute([resolve(probe),matrixPackage.manifest,'vulkan',matrixDir]);
  for(const [i,name] of frameNames.entries()){
    assert.deepEqual(readFileSync(join(matrixDir,`${name}.tga`)),witnesses[0]![i],
      `source-free Vulkan matrix/query sky must be pixel-identical to the scalar sky at ${name}`);
  }
  for (const {name, lights, dir, manifest} of packages) {
    const run = [resolve(player), '--render-manifest', manifest, '--backend', 'gpu', '--gpu-backend', 'vulkan'];
    const output = join(dir, 'player.tga');
    const actual = execute([...run, '--output', output]);
    assert.match(actual, /backend=vulkan/);
    assert.match(actual, /known_software=no/);
    const tga = readFileSync(output);
    assert.equal(tga.readUInt16LE(12), 192); assert.equal(tga.readUInt16LE(14), 96); assert.equal(tga[16], 32);
    const counts = [0, 0];
    for (let y = 0; y < 96; ++y) for (let x = 0; x < 192; ++x) {
      const rx = (2 * (x + .5) / 192 - 1) * Math.tan(Math.PI / 6) * 2;
      const ry = (1 - 2 * (y + .5) / 96) * Math.tan(Math.PI / 6);
      const sourceY = (tga[17]! & 32) ? y : 95 - y;
      const pos = 18 + tga[0]! + 4 * (sourceY * 192 + x);
      assert.equal(tga[pos], 0, 'zero-energy and unpopulated light slots must stay disabled');
      assert.equal(tga[pos + 3], 255);
      for (const channel of [0, 1]) {
        const light = lights[channel];
        const degrees = light?.angularDiameterDegrees ?? 0;
        let expected = 0;
        if (light && degrees > 0) {
          const [lx, ly, lz] = light.direction as [number, number, number];
          const cosAngle = (rx * lx + ry * ly - lz) / (Math.hypot(rx, ry, 1) * Math.hypot(lx, ly, lz));
          const limit = Math.cos(degrees * Math.PI / 360); // Full angular diameter in degrees.
          if (Math.abs(cosAngle - limit) < 2e-6) continue; // GPU binary32 boundary.
          if (cosAngle > limit) expected = pixelValue(light.intensity);
        }
        const value = tga[pos + 2 - channel]!;
        assert(Math.abs(value - expected) <= 1, `${name} pixel (${x},${y}) channel ${channel}: ${value} vs ${expected}`);
        if (value > 0) counts[channel]!++;
      }
    }
    if (name === 'both-discs') {
      assert(counts[0]! > 100 && counts[1]! > counts[0]! * 3, JSON.stringify(counts));
      const wirePath = join(dir, 'scene.render');
      const wire = readFileSync(wirePath, 'utf8');
      const rejected = join(dir, 'rejected.tga');
      const altered = wire.replace(' SIZE 12\n', ' SIZE 91\n');
      assert.notEqual(altered, wire, 'fixture emitted SIZE 12');
      writeFileSync(wirePath, altered);
      execute([...run, '--output', rejected], /shader scene SHA-256 mismatch/);
      const descriptor = JSON.parse(readFileSync(manifest, 'utf8'));
      descriptor.shaderPrograms.sceneSha256 = sha256(altered);
      const alteredManifest = JSON.stringify(descriptor);
      writeFileSync(manifest, alteredManifest);
      execute([...run, '--output', rejected], /light SIZE must be .* in \[0,90\]/);
      assert.equal(existsSync(rejected), false);
    }
    console.log(JSON.stringify({name, redDiscPixels: counts[0], greenDiscPixels: counts[1]}));
  }
} finally {
rmSync(work, {recursive: true, force: true});
}
