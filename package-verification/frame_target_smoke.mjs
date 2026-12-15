// SPDX-License-Identifier: MIT
// Static-only preflight of a copied x64 release and a real same-platform ARM64 SDK library.
// Build the fixture with private Zig: zig cc -target aarch64-windows-gnu -shared
// -DDOMIRO_FRAME_BUILD_MODULE -I <sdk> frame.c -o frame.dll
// (or aarch64-linux-gnu.2.28 with -fPIC and .so). No module loads or grants.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { copyFileSync, cpSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { parseArgs } from 'node:util';

const { values, positionals } = parseArgs({
    options: {
        host: { type: 'string' },
        player: { type: 'string' },
        help: { type: 'boolean', short: 'h' },
    },
    allowPositionals: true,
});
if (values.help || positionals.length !== 2) {
    const usage = 'Usage: node frame_target_smoke.mjs <app> <arm64_image> [--host <binary>] [--player <binary>]\n' +
        'Optional rebuilt binaries are staged in a temporary copy of the x64 release.';
    if (values.help) console.log(usage);
    else console.error(usage);
    process.exit(values.help ? 0 : 2);
}
const [release, arm64Image] = positionals;
const windows = process.platform === 'win32';
const suffix = windows ? '.exe' : '';
const image = readFileSync(arm64Image);
if (windows) {
    assert.equal(image.toString('latin1', 0, 2), 'MZ');
    const pe = image.readUInt32LE(60);
    assert.equal(image.toString('latin1', pe, pe + 4), 'PE\0\0');
    assert.equal(image.readUInt16LE(pe + 4), 0xaa64);
} else {
    assert.equal(image.toString('latin1', 0, 7), '\x7fELF\x02\x01\x01');
    assert.equal(image.readUInt16LE(16), 3);
    assert.equal(image.readUInt16LE(18), 183);
}

const root = mkdtempSync(join(tmpdir(), 'domiro-frame-target-'));
try {
    const app = join(root, 'app');
    cpSync(release, app, { recursive: true, dereference: true });
    const players = [['domiro-host', values.host], ['domiro-player', values.player]];
    for (const [name, binary] of players) {
        if (binary !== undefined) copyFileSync(binary, join(app, name + suffix));
    }
    const manifest = join(app, 'app.manifest.json');
    const document = JSON.parse(readFileSync(manifest, 'utf8'));
    const module = document.nativeFrame.modules[0];
    const { library } = module;
    assert.equal(library, windows ? 'native-frame-0.dll' : 'native-frame-0.so');
    const path = join(app, library);
    const failures = [];

    function check(label, expected, excluded) {
        for (const [name] of players) {
            const result = spawnSync(join(app, name + suffix), ['--check-manifest', manifest], {
                encoding: 'utf8', timeout: 20_000,
            });
            if (result.error) throw result.error;
            const { status, stderr, stdout } = result;
            console.log(`${name} ${label} [exit ${status}]: ${(stderr || stdout).trim()}`);
            const accepted = expected === undefined ? status === 0 :
                status !== null && status !== 0 && stderr.includes(expected) && (!excluded || !stderr.includes(excluded));
            if (!accepted) failures.push(`${name} ${label}`);
        }
    }

    function stage(data) {
        writeFileSync(path, data);
        module.sha256 = createHash('sha256').update(data).digest('hex');
        writeFileSync(manifest, JSON.stringify(document) + '\n');
    }

    check('x64 control');
    writeFileSync(path, image);
    check('unmatched digest', 'native frame module digest mismatch', 'unsupported architecture');
    stage(image);
    check('ARM64 matched digest', `nativeFrame.modules[0] (${library}): unsupported architecture (expected x64)`);
    stage(image.subarray(0, 32));
    check('truncated image', 'truncated native frame image', 'unsupported architecture');
    assert.equal(failures.length, 0, failures.join(', '));
} finally {
    rmSync(root, { recursive: true, force: true, maxRetries: 3 });
}
