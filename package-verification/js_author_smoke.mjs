// SPDX-License-Identifier: MIT
// Build and start a synthetic JS application without opening a desktop.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import { mkdtempSync, readFileSync, realpathSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

function run(command, ...argv) {
  const result = spawnSync(command, argv, { encoding: 'utf8', timeout: 30_000 });
  if (result.error) throw result.error;
  assert.equal(result.signal, null, result.stderr);
  return result;
}

const args = process.argv.slice(2);
const usage = 'Usage: node js_author_smoke.mjs <cli>';
if (args.includes('--help') || args.includes('-h')) {
  console.log(`${usage}\n  cli  staged CLI with its matched components`);
  process.exit(0);
}
if (args.length !== 1) {
  console.error(usage);
  process.exit(2);
}

const cli = realpathSync(args[0]);
const windows = process.platform === 'win32';
const mount = 'authored JS mount reached';
const root = mkdtempSync(join(tmpdir(), 'domiro-js-author-'));
try {
  const project = join(root, 'source');
  const app = join(root, 'release');
  const initialized = run(cli, 'init', project);
  assert.equal(initialized.status, 0, initialized.stderr);
  const marker = join(project, 'domiro.project.json');
  const data = JSON.parse(readFileSync(marker, 'utf8'));
  data.behaviors = { modules: [{ model: 'desk-01', module: 'smoke.js' }] };
  writeFileSync(marker, JSON.stringify(data));
  writeFileSync(join(project, 'smoke.js'), `() => { throw Error("${mount}") }`);

  const built = run(cli, 'build', '--project', project, '--output', app);
  assert.equal(built.status, 0, built.stderr);
  renameSync(project, join(root, 'removed-source'));
  const manifest = join(app, 'app.manifest.json');
  const host = join(app, windows ? 'domiro-host.exe' : 'domiro-host');
  const checked = run(host, '--check-manifest', manifest);
  assert.equal(checked.status, 0, checked.stderr);
  assert.ok(!checked.stderr.includes(mount), checked.stderr);

  const id = randomUUID();
  const endpoint = windows ? String.raw`\\.\pipe\domiro-js-author-${id}` : join(root, 'run.sock');
  const started = run(host, '--manifest', manifest, '--run', id, '--endpoint', endpoint);
  assert.notEqual(started.status, 0, started.stderr);
  assert.ok(started.stderr.includes(mount), started.stderr);
} finally {
  rmSync(root, { recursive: true, force: true, maxRetries: 3 });
}
console.log('Public author build and source-free direct JS startup passed');
