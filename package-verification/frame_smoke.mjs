// SPDX-License-Identifier: MIT
// Check native images without loading them.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { appendFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';

const { values, positionals } = parseArgs({
    options: { help: { type: 'boolean', short: 'h' } },
    allowPositionals: true,
});
if (values.help || positionals.length < 2) {
    const usage = 'Usage: node frame_smoke.mjs <domiro-native-motion-test> <frame-sdk-library> [...]';
    if (values.help) console.log(usage);
    else console.error(usage);
    process.exit(values.help ? 0 : 2);
}
const [driverPath, ...images] = positionals;
const driver = resolve(driverPath);
const windows = process.platform === 'win32';

// Rewrite the first dependency name without modifying any code or loading the image.
function changePEImport(data) {
    const pe = data.readUInt32LE(60);
    const sectionCount = data.readUInt16LE(pe + 6);
    const table = pe + 24 + data.readUInt16LE(pe + 20);
    function raw(rva) {
        for (let j = 0; j < sectionCount; j++) {
            const section = table + 40 * j;
            const address = data.readUInt32LE(section + 12);
            const length = data.readUInt32LE(section + 16);
            if (address <= rva && rva < address + length) {
                return data.readUInt32LE(section + 20) + rva - address;
            }
        }
        assert.fail('test library import is outside the PE sections');
    }
    const imports = raw(data.readUInt32LE(pe + 144));
    const name = raw(data.readUInt32LE(imports + 12));
    data.writeUInt8('z'.charCodeAt(0), name);
}

// Turn the first DT_NEEDED (or first dynamic entry) into a DT_RUNPATH.
function changeELFDependency(data) {
    const table = Number(data.readBigUInt64LE(32));
    const entrySize = data.readUInt16LE(54);
    const count = data.readUInt16LE(56);
    for (let i = 0; i < count; i++) {
        const header = table + i * entrySize;
        if (data.readUInt32LE(header) !== 2) continue; // PT_DYNAMIC
        const dynamic = Number(data.readBigUInt64LE(header + 8));
        const size = Number(data.readBigUInt64LE(header + 32));
        let needed = dynamic;
        for (let p = dynamic; p < dynamic + size; p += 16) {
            if (data.readBigUInt64LE(p) === 1n) {
                needed = p;
                break;
            }
        }
        data.writeBigUInt64LE(29n, needed);
        return;
    }
    assert.fail('test library has no dynamic metadata');
}

function audit(root, data) {
    const manifest = join(root, 'app.manifest.json');
    const row = { model: 'self', library: windows ? 'native-frame-0.dll' : 'native-frame-0.so', sha256: '', refs: [] };
    const library = join(root, row.library);
    const document = {
        format: 'domiro.app/1', projectId: 'audit', tools: [],
        behaviorModels: [{ id: 'self', triangleOffset: 0, triangleCount: 1, translation: [0, 0, 0] }],
        nativeFrame: { format: 'domiro.app.native-frame/1', modules: [row] },
    };

    function stage() {
        writeFileSync(library, data);
        row.sha256 = createHash('sha256').update(data).digest('hex');
    }

    function check(mode, diagnostic) {
        writeFileSync(manifest, JSON.stringify(document));
        const result = spawnSync(driver, [mode, manifest], { encoding: 'utf8', timeout: 8_000 });
        if (result.error) throw result.error;
        assert.equal(result.status, 0, result.stdout + result.stderr);
        if (diagnostic) assert(result.stdout.includes(diagnostic), `Expected ${diagnostic}: ${result.stdout}${result.stderr}`);
    }

    stage();
    check('validate');
    // Missing and empty lists both expose no native actions; IDs match exactly.
    row.actions = [];
    check('validate');
    const names = Array.from({ length: 62 }, (_, n) => `action.${n}`);
    names.push('A'.repeat(128), 'é'.repeat(64));
    document.tools = names.map(name => ({ name }));
    row.actions = names;
    check('validate');
    for (const [invalid, diagnostic] of [
        [null, 'invalid native frame actions list'],
        ['action.0', 'invalid native frame actions list'],
        [[...names, 'extra'], 'invalid native frame actions list'],
        [[1], 'invalid native frame action ID'],
        [[''], 'invalid native frame action ID'],
        [['native*'], 'invalid native frame action ID'],
        [['x\0'], 'invalid native frame action ID'],
        [['é'.repeat(65)], 'invalid native frame action ID'],
        [['action.0', 'action.0'], 'duplicate native frame action ID'],
        [['Action.0'], 'exactly one declared tool'],
        [['missing'], 'exactly one declared tool'],
    ]) {
        row.actions = invalid;
        check('validate-denied', diagnostic);
    }
    row.actions = ['action.0'];
    document.tools.push({ name: 'action.0' });
    check('validate-denied', 'exactly one declared tool');
    document.tools = [];
    delete row.actions;

    appendFileSync(library, 'changed');
    check('validate-denied', 'digest mismatch');
    if (windows) changePEImport(data);
    else changeELFDependency(data);
    stage();
    check('validate-denied', 'unsafe native frame dependency');
}

for (const image of images) {
    const root = mkdtempSync(join(tmpdir(), 'domiro-frame-audit-'));
    try {
        audit(root, readFileSync(image));
    } finally {
        rmSync(root, { recursive: true, force: true, maxRetries: 3 });
    }
}
console.log(`native frame audit: ${images.length} real images checked without loading`);
