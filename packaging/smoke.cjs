'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { parseEngineCatalogue, engineFiles } = require('./engine-catalogue.cjs');
const { install } = require('./install.cjs');
const { npm, run } = require('./process.cjs');
const { host } = require('./payload.cjs');

function smoke(tarballs, version, distribution, nodeDir, node) {
  // Preserve the rest of the environment, but do not leak a differently cased
  // Path through Windows' case-insensitive environment lookup.
  const cleanEnv = Object.fromEntries(Object.entries(process.env).filter(([name]) =>
    process.platform === 'win32' ? name.toUpperCase() !== 'PATH' : name !== 'PATH'));
  cleanEnv.PATH = nodeDir;
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'domiro-install-smoke-'));
  try {
    for (const manager of ['npm', 'bun']) {
      const prefix = path.join(root, manager);
      install(tarballs, version, prefix, manager);
      const packageFile = path.join(prefix, 'package.json');
      const local = JSON.parse(fs.readFileSync(packageFile, 'utf8'));
      local.scripts = { smoke: 'domiro' };
      fs.writeFileSync(packageFile, JSON.stringify(local));
      const opts = { cwd: prefix, encoding: 'utf8', stdio: ['ignore', 'pipe', 'inherit'] };
      const invoke = (...args) => manager === 'npm'
        ? npm(['run', '--offline', '--silent', 'smoke', '--', ...args], opts)
        : run('bun', ['run', 'smoke', ...args], opts);
      const info = JSON.parse(invoke('--package-info'));
      assert.equal(info.version, version);
      assert.equal(info.target, host);
      assert.equal(info.distribution, distribution);
      assert.equal(info.releaseQualified, false);
      const gpu = JSON.parse(invoke('gpu', 'info'));
      assert.equal(gpu.scope, 'device-probe');
      assert.ok(['vulkan', 'opengl'].includes(gpu.renderer.backend));
      invoke('init', 'project');
      const inspected = JSON.parse(invoke('config', 'list', '--project', 'project'));
      assert.equal(inspected.groups.application.id, inspected.projectId);
      assert.ok(inspected.groups.application.entryScene);
      invoke('scene', 'render', '--project', 'project', '--output', 'scene.tga');
      const pixels = fs.readFileSync(path.join(prefix, 'scene.tga'));
      assert.ok(pixels.length > 18 && [2, 10].includes(pixels[2]), 'renderer did not create an RGB TGA');
      const marker = path.join(prefix, 'project', 'domiro.project.json');
      const visual = JSON.parse(fs.readFileSync(marker, 'utf8'));
      visual.display = { surfaces: [{ id: 'main', viewport: 'desktop', layer: 'regular',
        extent: { mode: 'fixed', width: 320, height: 240, unit: 'dip' } }] };
      fs.writeFileSync(marker, JSON.stringify(visual));
      invoke('build', '--project', 'project', '--output', 'visual-app');
      const ext = host === 'win32-x64' ? '.exe' : '';
      const standalone = path.join(prefix, 'visual-app');
      const player = path.join(standalone, `domiro-player${ext}`);
      const application = path.join(standalone, 'app.manifest.json');
      run(player, ['--render-manifest', application, '--backend', 'cpu', '--output', path.join(prefix, 'visual.tga')], opts);
      const frame = fs.readFileSync(path.join(prefix, 'visual.tga'));
      assert.ok(frame.length > 18 && [2, 10].includes(frame[2]), 'installed player did not render a standalone visual app');
      const { compiler, component } = engineFiles(host);
      const helper = `domiro-prepare-behavior-cache${ext}`;
      const shaderTools = [`domiro-godot-shader${ext}`, `glslangValidator${ext}`];
      for (const name of [component, compiler, helper, ...shaderTools, 'domiro_cli.mjs', `domiro${ext}`, 'engines.json', 'toolchain', 'behavior.source.json']) {
        assert.ok(!fs.existsSync(path.join(standalone, name)), `pure visual apps must not ship ${name}`);
      }
      const native = path.join(prefix, 'node_modules', '@domiro', host);
      const bin = path.join(native, 'bin');
      assert.ok(!fs.existsSync(path.join(bin, `domiro-render${ext}`)), 'authoring package must not duplicate the Player renderer');
      assert.ok(fs.statSync(path.join(bin, 'domiro_cli.mjs')).isFile(), 'platform package must ship the CLI module');
      if (ext) assert.ok(fs.statSync(path.join(bin, 'domiro.exe')).isFile(), 'Windows needs the CLI launcher');
      else assert.ok(!fs.existsSync(path.join(bin, 'domiro')), 'Linux must not ship a native domiro CLI');
      const engineFilesInBase = [compiler, component, helper, path.join('licenses', 'domiro-behavior')];
      for (const name of engineFilesInBase) {
        assert.ok(!fs.existsSync(path.join(native, 'bin', name)), `base platform package must not ship ${name}`);
      }
      const catalogue = path.join(native, 'bin', 'engines.json');
      if (fs.existsSync(catalogue)) {
        assert.ok(Object.hasOwn(parseEngineCatalogue(JSON.parse(fs.readFileSync(catalogue, 'utf8'))).platforms, host));
      }
      for (const manifest of [path.join(native, 'package.json'), path.join(prefix, 'node_modules', 'domiro', 'package.json')]) {
        assert.equal(JSON.parse(fs.readFileSync(manifest, 'utf8')).scripts, undefined, 'package must not have lifecycle scripts');
      }
      if (info.shaderTools) {
        const swatches = path.resolve(__dirname, '../examples/animated-uniform');
        const inspection = JSON.parse(invoke('scene', 'inspect', '--project', swatches));
        const tint = inspection.materials.flatMap(m => m.shader?.uniforms || []).find(u => u.name === 'tint');
        assert.equal(tint?.scope, 'material', 'installed CLI did not reflect the sample material');
        const [adapter, validator] = shaderTools.map(name => path.join(native, 'bin', name));
        const fragment = path.join(prefix, 'material.frag');
        const spirv = path.join(prefix, 'material.spv');
        for (const suffix of ['gdshader', 'shader']) {
          const source = path.join(prefix, `material.${suffix}`);
          fs.writeFileSync(source, 'shader_type spatial; void fragment(){ ALBEDO = vec3(0.25,0.5,1.0); }');
          const generated = JSON.parse(run(adapter, [source], opts));
          assert.equal(generated.mode, 'spatial');
          assert.match(generated.stages.fragment, /domiro_albedo/);
          fs.writeFileSync(fragment, `#version 450\nlayout(location=0) out vec4 color;
void main() { vec3 domiro_albedo; ${generated.stages.fragment}\ncolor = vec4(domiro_albedo,1.0); }`);
          run(validator, ['-V', fragment, '-o', spirv], opts);
          assert.equal(fs.readFileSync(spirv).readUInt32LE(), 0x07230203);
          fs.unlinkSync(spirv);
        }
      }
      // Clean runs can discover only the explicitly supplied Node directory.
      const launcher = path.join(prefix, 'node_modules', 'domiro', 'launcher.cjs');
      const clean = { ...opts, env: cleanEnv };
      if (distribution === 'core') {
        const result = spawnSync(node, [launcher, 'native', 'smoke'], { ...clean, stdio: 'pipe' });
        assert.equal(result.status, 1);
        assert.match(result.stderr, /no verified private C\/C\+\+ toolchain/);
      } else {
        const cleanInvoke = (...args) => run(node, [launcher, ...args], clean);
        for (const lang of ['c', 'cpp']) {
          const name = `module-${lang}${host === 'win32-x64' ? '.dll' : '.so'}`;
          const source = path.join(prefix, `project/counter.${lang}`);
          fs.copyFileSync(path.join(native, 'sdk', 'examples', `counter.${lang}`), source);
          cleanInvoke('native', 'build', name, source);
          const library = path.join(prefix, name);
          const runner = path.join(native, 'bin', `domiro-native-behavior${host === 'win32-x64' ? '.exe' : ''}`);
          const payload = JSON.stringify({ library, initial: 11, deltas: [7, -8, 98] });
          const answer = run(runner, ['--stdin-v1'], { ...clean, stdio: ['pipe', 'pipe', 'inherit'], input: payload });
          assert.deepEqual(JSON.parse(answer), { values: [18, 10, 108] });
        }
        const frameSource = path.join(prefix, 'project', 'frame.c');
        fs.copyFileSync(path.join(__dirname, '../native-behavior/tests/fixture.c'), frameSource);
        const adapter = path.join(native, 'native.cjs');
        const frameOutput = path.join(prefix, `frame${host === 'win32-x64' ? '.dll' : '.so'}`);
        const buildFrame = `const [adapter, root, output, source] = process.argv.slice(1);
          console.log(JSON.stringify(require(adapter).buildNativeFrame(root, output, [source])));`;
        const built = JSON.parse(run(node, ['-e', buildFrame, adapter, native, frameOutput, frameSource], clean));
        assert.equal(built.output, frameOutput);
        assert.equal(built.toolchainLockSha256, info.toolchainLockSha256);
        const header = path.join(native, 'sdk/include/domiro_frame_behavior.h');
        const badOutput = path.join(prefix, `tampered${host === 'win32-x64' ? '.dll' : '.so'}`);
        fs.appendFileSync(header, '\n/* tampered SDK */\n');
        const rejected = spawnSync(node, ['-e', buildFrame, adapter, native, badOutput, frameSource], { ...clean, stdio: 'pipe' });
        assert.equal(rejected.status, 1);
        assert.match(rejected.stderr, /native frame SDK header digest mismatch/);
        assert.ok(!fs.existsSync(badOutput));
      }
      console.log(`${manager}: installed immutable local tarballs; installed shim initialized, inspected and rendered an editable project (${distribution})`);
    }
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
}

try {
  const [dir, version, ...args] = process.argv.slice(2);
  const distribution = args[0] === '--node-dir' ? 'core' : args.shift();
  const [flag, nodeDir, ...extra] = args;
  if (!dir || !version || !['core', 'toolchain-candidate'].includes(distribution) ||
      flag !== '--node-dir' || !nodeDir || extra.length) {
    throw Error('usage: node packaging/smoke.cjs <tarball-dir> <version> [core|toolchain-candidate] --node-dir <absolute-node-dir>');
  }
  const windows = process.platform === 'win32';
  if (!path.isAbsolute(nodeDir) || nodeDir.includes(path.delimiter) ||
      (windows && (path.parse(nodeDir).root.length === 1 || nodeDir.includes('"')))) {
    throw Error('--node-dir must be a fully qualified absolute directory usable as a single PATH entry');
  }
  const node = path.join(nodeDir, windows ? 'node.exe' : 'node');
  if (!fs.statSync(node, { throwIfNoEntry: false })?.isFile()) throw Error(`--node-dir must contain ${path.basename(node)}`);
  smoke(path.resolve(dir), version, distribution, nodeDir, node);
} catch (error) {
  console.error(`smoke: ${error.message}`);
  process.exitCode = 1;
}
