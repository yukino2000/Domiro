'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { test } = require('node:test');
const { pathToFileURL } = require('node:url');
const { engineFiles } = require('./engine-catalogue.cjs');
const { host } = require('./payload.cjs');

const windows = host === 'win32-x64';

function fixture(t) {
  const work = fs.mkdtempSync(path.join(os.tmpdir(), 'domiro-pack-test-'));
  t.after(() => fs.rmSync(work, { force: true, recursive: true }));
  const payload = path.join(work, 'payload');
  const output = path.join(work, 'tarballs');
  const catalogue = path.join(work, 'engines.json');
  const env = { ...process.env, npm_config_cache: path.join(work, 'npm-cache') };
  fs.mkdirSync(path.join(payload, 'bin'), { recursive: true });
  fs.mkdirSync(path.join(payload, 'licenses'));

  // Minimum valid headers for the packer's architecture check. Never execute these files.
  const binary = Buffer.alloc(96);
  if (windows) {
    binary.writeUInt16LE(0x5a4d);
    binary.writeUInt32LE(64, 60);
    binary.writeUInt32LE(0x4550, 64);
    binary.writeUInt16LE(0x8664, 68);
    binary.writeUInt16LE(2, 86);
    binary.writeUInt16LE(0x20b, 88);
  } else {
    binary.writeUInt32BE(0x7f454c46);
    binary[4] = 2;
    binary[5] = 1;
    binary.writeUInt16LE(2, 16);
    binary.writeUInt16LE(62, 18);
  }
  const executables = ['domiro-host', 'domiro-player'];
  if (windows) executables.push('domiro');
  for (const name of executables) {
    fs.writeFileSync(path.join(payload, 'bin', `${name}${windows ? '.exe' : ''}`), binary, { mode: 0o755 });
  }
  fs.writeFileSync(path.join(payload, 'bin', 'domiro_cli.mjs'), 'export {};\n');
  const notice = { version: 'fixture', files: ['licenses/NOTICE.txt'] };
  fs.writeFileSync(path.join(payload, notice.files[0]), 'Test fixture notice\n');
  const notices = { domiro: notice, 'nlohmann-json': notice };
  function setVersion(version) {
    fs.writeFileSync(path.join(payload, 'domiro.payload.json'), JSON.stringify({
      format: 'domiro.payload/1', target: host, version, notices,
    }));
  }
  function setCatalogue(url) {
    const { compiler, component } = engineFiles(host);
    const files = [compiler, component, 'licenses/domiro-behavior/NOTICE.txt'].map(path => ({
      path, url, size: 10, sha256: 'a'.repeat(64),
    }));
    const bytes = `${JSON.stringify({ version: 1, platforms: { [host]: { js: { files } } } }, null, 2)}\n`;
    fs.writeFileSync(catalogue, bytes);
    return bytes;
  }
  function pack(...args) {
    const run = spawnSync(process.execPath, [path.join(__dirname, 'pack.cjs'), payload, output, ...args], { env, encoding: 'utf8' });
    assert.ifError(run.error);
    return run;
  }
  function fromPlatform(version, file) {
    const run = spawnSync(windows ? 'tar.exe' : 'tar', ['-xOf', path.join(output, `domiro-${host}-${version}.tgz`), `package/${file}`], { encoding: 'utf8' });
    assert.ifError(run.error);
    assert.equal(run.status, 0, run.stderr);
    return run.stdout;
  }
  return { work, output, catalogue, setVersion, setCatalogue, pack, fromPlatform };
}

const skip = !['win32-x64', 'linux-x64'].includes(host);
const optIn = '--allow-local-engine-mirror';

test('file mirrors require a boolean opt-in and a local-only version', { skip }, t => {
  const f = fixture(t);
  // A deliberately absent file: the packer embeds pins but never opens mirror files.
  const bytes = f.setCatalogue(pathToFileURL(path.join(f.work, 'not-fetched')).href);
  f.setVersion('1.2.3');
  const release = f.pack('--engines', f.catalogue, optIn);
  assert.equal(release.status, 1);
  assert.match(release.stderr, /requires a 0\.0\.0-local/);
  f.setVersion('0.0.0-local.pack-test');
  const denied = f.pack('--engines', f.catalogue);
  assert.equal(denied.status, 1);
  assert.match(denied.stderr, /expected path, HTTPS URL/);
  assert.equal(f.pack(optIn).status, 1);
  assert.equal(f.pack(optIn, '--engines', f.catalogue, optIn).status, 1);
  assert.equal(fs.existsSync(f.output), false);

  const allowed = f.pack(optIn, '--engines', f.catalogue);
  assert.equal(allowed.status, 0, allowed.stderr);
  assert.equal(f.fromPlatform('0.0.0-local.pack-test', 'bin/engines.json'), bytes);
});

test('HTTPS remains supported without the fixture flag; remote file authorities stay rejected', { skip }, t => {
  const f = fixture(t);
  f.setVersion('0.0.0-local.pack-test');
  f.setCatalogue('file://mirror.example.invalid/share/file');
  const denied = f.pack('--engines', f.catalogue, optIn);
  assert.equal(denied.status, 1);
  assert.match(denied.stderr, /HTTPS or local file URL/);
  f.setVersion('1.2.3');
  const bytes = f.setCatalogue('https://mirror.example.invalid/file');
  const allowed = f.pack('--engines', f.catalogue);
  assert.equal(allowed.status, 0, allowed.stderr);
  assert.equal(f.fromPlatform('1.2.3', 'bin/engines.json'), bytes);
});
