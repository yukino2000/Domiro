// SPDX-License-Identifier: MIT
// Verify static admission and direct headless JS startup on a synthetic release.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { hash, randomUUID } from 'node:crypto';
import {
  appendFileSync, copyFileSync, cpSync, mkdirSync, mkdtempSync, readFileSync,
  realpathSync, rmSync, writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, join } from 'node:path';

const args = process.argv.slice(2);
const usage = 'Usage: node smoke.mjs <host> <component>';
if (args.includes('--help') || args.includes('-h')) {
  console.log(`${usage}\n  host       staged engine-free domiro-host\n  component  verified JS-only QuickJS component`);
  process.exit(0);
}
if (args.length !== 2) {
  console.error(usage);
  process.exit(2);
}

const installed = realpathSync(args[0]);
const runtime = realpathSync(args[1]);
const windows = process.platform === 'win32';
const mount = 'smoke mount reached';
const root = mkdtempSync(join(tmpdir(), 'domiro-js-release-'));
try {
  const app = join(root, 'release');
  mkdirSync(app);
  const host = join(app, basename(installed));
  const component = join(app, windows ? 'domiro-behavior-runtime.dll' : 'libdomiro-behavior-runtime.so');
  copyFileSync(installed, host);
  copyFileSync(runtime, component);
  const manifest = join(app, 'app.manifest.json');
  const source = join(app, 'behavior.source.json');
  const componentSha256 = hash('sha256', readFileSync(component));

  function writeRelease(capabilities) {
    // JSON.stringify omits undefined, so the baseline has no capabilities key.
    const input = {
      format: 'domiro.behavior.input/1', releaseId: 'a'.repeat(64),
      scene: { models: [{ id: 'desk', position: [0, 0, 0] }] },
      behaviors: [{
        model: 'desk', label: 'test.js', source: `() => { throw Error("${mount}") }`,
        refs: [], capabilities,
      }],
      fixedStep: { dt: 0.25, steps: 2 },
    };
    writeFileSync(source, JSON.stringify(input) + '\n');
    writeFileSync(manifest, JSON.stringify({
      format: 'domiro.app/1', projectId: 'release-smoke', tools: [],
      behavior: {
        format: 'domiro.app.behavior/1', source: basename(source),
        sha256: hash('sha256', readFileSync(source)), componentSha256,
      },
    }) + '\n');
  }

  function run(...argv) {
    const result = spawnSync(host, argv, { encoding: 'utf8', timeout: 15_000 });
    if (result.error) throw result.error;
    assert.equal(result.signal, null, result.stderr);
    return result;
  }

  function checkRelease(diagnostic) {
    const checked = run('--check-manifest', manifest);
    assert.ok(!checked.stderr.includes(mount), checked.stderr);
    if (diagnostic) {
      assert.notEqual(checked.status, 0, checked.stderr);
      assert.ok(checked.stderr.includes(diagnostic), checked.stderr);
    } else {
      assert.equal(checked.status, 0, checked.stderr);
    }
    checkStartup(manifest, diagnostic);
  }

  function checkStartup(target, diagnostic) {
    const id = randomUUID();
    const endpoint = windows ? String.raw`\\.\pipe\domiro-release-smoke-${id}` : join(root, 'run.sock');
    const started = run('--manifest', target, '--run', id, '--endpoint', endpoint);
    // Valid releases fail only at the deliberate mount exception.
    assert.notEqual(started.status, 0, started.stderr);
    assert.ok(started.stderr.includes(diagnostic ?? mount), started.stderr);
    if (diagnostic) assert.ok(!started.stderr.includes(mount), started.stderr);
  }

  writeRelease();
  checkRelease();
  for (const [capabilities, diagnostic] of [
    [{ events: [], actions: [] }, null],
    [{ events: ['unknown'], actions: [] }, 'undeclared'],
    [{ events: ['*'], actions: [] }, 'invalid'],
    [{ events: [], actions: [], positions: 'read' }, null],
    [{ events: [], actions: [], positions: 'write' }, 'capabilities.positions'],
    [{ events: [], actions: [], positions: null }, 'capabilities.positions'],
    [{ events: [], positions: 'read' }, 'invalid release behavior capabilities'],
    [{ events: [], actions: [], other: 'read' }, 'invalid release behavior capabilities'],
  ]) {
    writeRelease(capabilities);
    checkRelease(diagnostic);
  }

  writeRelease();
  const moved = join(root, 'copy');
  cpSync(app, moved, { recursive: true });
  checkStartup(join(moved, basename(manifest)));
  for (const [file, diagnostic] of [
    [source, 'source digest mismatch'],
    [component, 'runtime component digest mismatch'],
  ]) {
    const original = readFileSync(file);
    appendFileSync(file, '\n');
    checkRelease(diagnostic);
    writeFileSync(file, original);
  }
  checkStartup(manifest);
} finally {
  rmSync(root, { recursive: true, force: true, maxRetries: 3 });
}
console.log('JS release: static check does not execute; direct/copied package executes; invalid capabilities and tamper fail before mount');
