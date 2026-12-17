// SPDX-License-Identifier: MIT
// Run offscreen Player/Renderer on a scratch copy of a compiled synthetic shader app.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { cpSync, existsSync, mkdtempSync, readdirSync, readFileSync, realpathSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, join } from 'node:path';
import { parseArgs } from 'node:util';

function usage(error) {
  const help = `Usage: node shader_package_smoke.mjs player renderer [package | --author CLI] [--gpu-backend vulkan|opengl]
Run offscreen Player/Renderer on a scratch copy of a compiled synthetic shader app.
  package         Synthetic built app with real compiler output
  --author CLI    Staged CLI beside shader tools; build a synthetic fixture
  --gpu-backend   GPU backend (default: vulkan)`;
  if (error) console.error(`${help}\nerror: ${error}`);
  else console.log(help);
  process.exit(error ? 2 : 0);
}

function argumentsForSmoke() {
  let args;
  try {
    args = parseArgs({ allowPositionals: true, options: {
      author: { type: 'string' }, 'gpu-backend': { type: 'string', default: 'vulkan' },
      help: { type: 'boolean', short: 'h' },
    } });
  } catch (error) {
    usage(error.message);
  }
  const { positionals, values: { help, author, 'gpu-backend': backend } } = args;
  if (help) usage();
  if (positionals.length < 2 || positionals.length > 3) usage('expected player renderer [package]');
  const [player, renderer, app] = positionals;
  if (Boolean(app) === Boolean(author)) usage('specify a synthetic package or --author');
  if (!['vulkan', 'opengl'].includes(backend)) usage('expected --gpu-backend vulkan or opengl');
  return { player: realpathSync(player), renderer: realpathSync(renderer), app, author, backend };
}

const sha = bytes => createHash('sha256').update(bytes).digest('hex');
const readJson = path => JSON.parse(readFileSync(path, 'utf8'));
const writeJson = (path, value) => writeFileSync(path, JSON.stringify(value));

function run(binary, args, expectedError) {
  const result = spawnSync(binary, args, { encoding: 'utf8', timeout: 45_000 });
  if (result.error) throw result.error;
  const { status, stdout, stderr } = result;
  if (expectedError) {
    assert(status !== null && status !== 0 && stderr.includes(expectedError), `${stdout}\n${stderr}`);
    assert(!stderr.includes('backend='), stderr);
  } else {
    assert.equal(status, 0, stderr);
  }
  return result;
}

function buildFixture(author, work, app, { encodeMesh, decodeMesh }) {
  const source = join(work, 'source');
  run(author, ['init', source]);
  const mark = join(source, 'domiro.project.json');
  const config = readJson(mark);
  config.display = { surfaces: [{ id: 'main', viewport: 'desktop', layer: 'regular',
    extent: { mode: 'fixed', unit: 'dip', width: 80, height: 80 } }] };
  writeJson(mark, config);
  for (const name of readdirSync(source, { recursive: true })) {
    if (!name.endsWith('.mesh')) continue;
    const mesh = join(source, name);
    const doc = decodeMesh(readFileSync(mesh));
    for (const face of doc.faces) face.material = 'color.material.json';
    writeFileSync(mesh, encodeMesh(doc));
  }
  writeJson(join(source, 'color.material.json'), { format: 'domiro.material/1', shader: 'color.gdshader' });
  writeFileSync(join(source, 'color.gdshader'),
    'shader_type spatial; render_mode unshaded, cull_disabled;\n' +
    'void fragment() { ALBEDO = vec3(0.1, 0.85, 0.35); }\n');
  run(author, ['build', '--project', source, '--output', app]);
  rmSync(source, { recursive: true });
}

function hasCoverage(bytes) {
  for (let i = 21; i < bytes.length; i += 4) if (bytes[i]) return true;
  return false;
}

function hasAuthoredGreen(bytes) {
  const start = 18 + bytes[0];
  assert.equal((bytes.length - start) % 4, 0);
  for (let i = start; i < bytes.length; i += 4) {
    const g = bytes[i + 1];
    if (g > 225 && g > bytes[i + 2] + 60 && g > bytes[i] + 45 && bytes[i + 3] === 255) return true;
  }
  return false;
}
async function smoke(work, { player, renderer, app, author, backend }) {
  const root = join(work, 'app');
  if (author) buildFixture(realpathSync(author), work, root, await import('../cli/mesh-codec.ts'));
  else {
    const original = realpathSync(app);
    cpSync(original, root, { recursive: true, dereference: true, filter(path) {
      const name = process.platform === 'win32' ? basename(path).toLowerCase() : basename(path);
      return path === original || (!name.endsWith('.exe') && name !== 'launch.cmd');
    } });
  }
  const manifest = join(root, 'app.manifest.json');
  const document = readJson(manifest);
  assert(!('behavior' in document || 'nativeFrame' in document), 'fixture must be shader-only');
  const descriptor = document.shaderPrograms;
  const scene = join(root, 'scene.render');
  const sceneBytes = readFileSync(scene);
  assert.equal(sha(sceneBytes), descriptor.sceneSha256);
  const program = join(root, descriptor.programs[0]);
  const programBytes = readFileSync(program);
  assert.equal(basename(program), `shader-${sha(programBytes)}.dsh`);

  const check = error => run(player, ['--check-manifest', manifest], error);
  function verifyRender({ stderr }, out, error) {
    if (error) return assert(!existsSync(out), `unexpected output: ${out}`);
    assert(stderr.includes(`backend=${backend}`), stderr);
    assert(stderr.includes('known_software=no') && /fallback_reason=\r?\n/.test(stderr), stderr);
    return readFileSync(out);
  }
  function render(name, error) {
    const out = join(work, `${name}.tga`);
    const result = run(player, ['--render-manifest', manifest, '--backend', 'gpu', '--gpu-backend',
      backend, '--output', out], error);
    return verifyRender(result, out, error);
  }

  assert.equal(JSON.parse(check().stdout).materialShader, 1);
  const frame = render('direct');
  assert(frame.equals(render('repeat')), 'non-deterministic Player output');
  const width = frame.readUInt16LE(12), height = frame.readUInt16LE(14);
  assert(frame[16] === 32 && hasCoverage(frame), 'direct render has no covered pixels');

  function standalone(name, error) {
    const out = join(work, `${name}.tga`);
    const result = run(renderer, ['--gpu', '--scene', '--gpu-backend', backend,
      scene, out, String(width), String(height)], error);
    return verifyRender(result, out, error);
  }
  const standaloneFrame = standalone('renderer-direct');
  assert(hasCoverage(standaloneFrame), 'direct Renderer has no covered pixels');
  assert(standaloneFrame.equals(standalone('renderer-repeat')), 'non-deterministic Renderer output');
  if (author) assert(hasAuthoredGreen(frame) && hasAuthoredGreen(standaloneFrame));

  function reject(name, error) {
    check(error);
    render(name, error);
    standalone(`renderer-${name}`, error);
  }
  const otherBytes = Buffer.concat([programBytes, Buffer.from('\n')]);
  writeFileSync(program, otherBytes);
  reject('changed-program', 'shader program SHA-256 mismatch');
  writeFileSync(program, programBytes);
  writeFileSync(scene, Buffer.concat([sceneBytes, Buffer.from('\n')]));
  reject('changed-scene', 'shader scene SHA-256 mismatch');
  writeFileSync(scene, sceneBytes);

  delete document.shaderPrograms;
  writeJson(manifest, document);
  reject('no-inventory', 'require package');
  document.shaderPrograms = descriptor;
  const other = `shader-${sha(otherBytes)}.dsh`;
  writeFileSync(join(root, other), otherBytes);
  // Replace only the ASCII file name, preserving every other byte of the scene.
  const changed = Buffer.from(sceneBytes.toString('latin1').replaceAll(basename(program), other), 'latin1');
  writeFileSync(scene, changed);
  descriptor.sceneSha256 = sha(changed);
  writeJson(manifest, document);
  render('undeclared-program', 'not in authorized package snapshot');
  writeFileSync(scene, sceneBytes);
  descriptor.sceneSha256 = sha(sceneBytes);
  descriptor.programs.push(other);
  writeJson(manifest, document);
  render('unused-program', 'unused authorized shader artifact');
}

const args = argumentsForSmoke();
const work = mkdtempSync(join(tmpdir(), 'domiro-shader-package-'));
try {
  await smoke(work, args);
} finally {
  rmSync(work, { recursive: true, force: true });
}
console.log('Shader package: static check, deterministic direct Player/Renderer, scene/program digest and inventory checks passed');
