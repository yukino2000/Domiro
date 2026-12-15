'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { test } = require('node:test');
const { assemble, assets } = require('./assemble-zig.cjs');
const { host } = require('./payload.cjs');

test('refuses altered upstream archives without publishing tools, notices or lock', { skip: !assets[host] }, () => {
  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'domiro-assembler-test-'));
  try {
    const payload = path.join(scratch, 'payload');
    const cache = path.join(scratch, 'cache');
    fs.mkdirSync(path.join(payload, 'licenses'), { recursive: true });
    fs.mkdirSync(cache);
    const archive = path.join(cache, assets[host].zig[0]);
    fs.writeFileSync(archive, 'not the upstream archive');
    const manifest = path.join(payload, 'domiro.payload.json');
    const original = JSON.stringify({ format: 'domiro.payload/1', target: host, behaviorHosts: ['native'] });
    fs.writeFileSync(manifest, original);
    assert.throws(() => assemble(payload, cache), error => error.message.includes(archive));
    assert.equal(fs.readFileSync(manifest, 'utf8'), original);
    assert.deepEqual(fs.readdirSync(payload).sort(), ['domiro.payload.json', 'licenses']);
    assert.deepEqual(fs.readdirSync(path.join(payload, 'licenses')), []);
  } finally {
    fs.rmSync(scratch, { force: true, recursive: true });
  }
});
