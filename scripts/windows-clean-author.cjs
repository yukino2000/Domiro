// T13/B05: verifies supplied author archives, builds fixtures, never executes them.
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { createHash } = require('node:crypto');
const { install } = require('../packaging/install.cjs');
const { packageToolchain } = require('../packaging/native.cjs');
const { digest, ver, sha } = require('../packaging/payload.cjs');
const fixtures = ['static', 'script', 'native'];
const read = file => JSON.parse(fs.readFileSync(file, 'utf8'));
const write = (file, value) => fs.writeFileSync(file, JSON.stringify(value, null, 2) + '\n');
const root = path.resolve(__dirname, '..');

function run(file, args) {
  const { status, error } = spawnSync(file, args, { stdio: 'inherit', timeout: 300_000,
    env: { ...process.env, PATH: path.join(process.env.SystemRoot, 'System32') } });
  if (status !== 0 || error) throw Error(`${path.basename(file)} ${args[0]} failed: ${error?.message ?? status}`);
}

function project(cli, folder, kind) {
  // Same geometry, transforms and behavior sources as clean-behavior-author.py.
  run(cli, ['init', folder]);
  const marker = path.join(folder, 'domiro.project.json');
  const config = read(marker);
  config.application.id = `clean.behavior.${kind}`;
  config.display = { surfaces: [{ id: 'main', viewport: 'desktop', layer: 'regular',
    extent: { mode: 'fixed', unit: 'dip', width: 320, height: 240 }, borderless: true, resizable: false }] };
  config.camera = { projection: 'orthographic', orthoHeight: 8, eye: [0, 0, 12] };
  const sceneFile = path.join(folder, config.application.entryScene);
  const scene = read(sceneFile);
  const instance = scene.instances[0];
  instance.transform = { translation: [-2, 0, 0] };
  if (kind === 'script') {
    instance.transform.translation[1] = 1.5;
    scene.instances.push({ ...instance, id: 'second', transform: { translation: [2, -1.5, 0] } });
    fs.writeFileSync(path.join(folder, 'move.js'), `self => (scene, dt) => {
    const [[x,y,z]] = scene.readPositions([self]);
    scene.writePositions([[self, Math.min(2, x + 2 * dt), y, z]]);
}\n`);
    fs.writeFileSync(path.join(folder, 'move.ts'), `(self: number) => (scene: any, dt: number) => {
    const [[x,y,z]] = scene.readPositions([self]);
    const bound: number = -2;
    scene.writePositions([[self, Math.max(bound, x - 2 * dt), y, z]]);
}\n`);
    config.behaviors = { modules: [{ model: instance.id, module: 'move.js' }, { model: 'second', module: 'move.ts' }] };
  } else if (kind === 'native') {
    fs.writeFileSync(path.join(folder, 'frame.c'), `#include "domiro_frame_behavior.h"
static DomiroFrameResult DOMIRO_FRAME_CALL mount(const DomiroFrameCreate* in, void** state) {
    (void)in;
    *state = 0;
    return DOMIRO_FRAME_OK;
}
static DomiroFrameResult DOMIRO_FRAME_CALL update(void* state, const DomiroFrameStep* step) {
    (void)state;
    DomiroFramePositionWrite write = {step->self.handle, step->self.position};
    if (write.position.x < 2.0) write.position.x += 2.0 * step->dt_seconds;
    return step->stage_positions(step->write_context, &write, 1);
}
static void DOMIRO_FRAME_CALL unmount(void* state) { (void)state; }
const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), mount, update, unmount};
    return abi == DOMIRO_FRAME_ABI_VERSION ? &api : 0;
}\n`);
    config.nativeFrame = { modules: [{ model: instance.id, sources: ['frame.c'] }] };
  }
  write(sceneFile, scene);
  write(marker, config);
}

function main([mode, target, ...args]) {
  if (process.platform !== 'win32' || process.arch !== 'x64' || !target) throw Error('Windows x64 and a fresh work directory required');
  const work = path.resolve(target);
  const prefix = path.join(work, 'author-install');
  const platform = path.join(prefix, 'node_modules/@domiro/win32-x64');
  const bin = path.join(platform, 'bin');
  const cli = path.join(bin, 'domiro.exe');
  if (mode === 'prepare' && args.length === 5) {
    const [directory, version, manager, thinSha256, platformSha256] = args;
    if (!['npm', 'bun'].includes(manager)) throw Error('Choose npm or bun for the offline install');
    if (!ver.test(version) || ![thinSha256, platformSha256].every(hash => sha.test(hash))) {
      throw Error('Expected a candidate version and two independently reviewed SHA-256 digests');
    }
    const archives = path.resolve(directory);
    for (const [file, hash] of [[`domiro-${version}.tgz`, thinSha256], [`domiro-win32-x64-${version}.tgz`, platformSha256]]) {
      if (digest(path.join(archives, file)) !== hash) throw Error(`Wrong candidate archive: ${file}`);
    }
    fs.mkdirSync(work);
    install(archives, version, prefix, manager);
    if (!packageToolchain(platform).sdkFrameSha256) throw Error('Installed Windows archive lacks verified frame SDK');
    fs.mkdirSync(path.join(work, 'transfer'));
    fs.copyFileSync(path.join(root, 'scripts/windows-clean-consumer.ps1'), path.join(work, 'transfer/windows-clean-consumer.ps1'));
    for (const kind of fixtures) project(cli, path.join(work, `source-${kind}`), kind);
  } else if (mode === 'export' && args.length === 1 && fixtures.includes(args[0])) {
    const [kind] = args;
    const source = path.join(work, `source-${kind}`);
    const transfer = path.join(work, 'transfer');
    const output = path.join(transfer, kind);
    run(cli, ['build', '--project', source, '--output', output]);
    const hashes = {};
    for (const entry of fs.readdirSync(output, { withFileTypes: true })) {
      if (!entry.isFile() || !/^[A-Za-z0-9_.-]+$/.test(entry.name)) throw Error(`Unexpected export entry: ${entry.name}`);
      hashes[entry.name] = digest(path.join(output, entry.name));
    }
    const ledger = path.join(transfer, `${kind}.sha256.json`);
    fs.writeFileSync(ledger, JSON.stringify(hashes, null, 2) + '\n', { flag: 'wx' });
    for (const file of [ledger, path.join(transfer, 'windows-clean-consumer.ps1')]) {
      console.log(`${createHash('sha256').update(fs.readFileSync(file)).digest('hex')}  ${file}`);
    }
  } else {
    throw Error('Usage: windows-clean-author.cjs prepare <fresh-work> <tarball-dir> <version> <npm|bun> <thin-sha256> <platform-sha256> | export <work> <static|script|native>');
  }
}
try { main(process.argv.slice(2)); } catch (error) { console.error(error.message); process.exitCode = 1; }
