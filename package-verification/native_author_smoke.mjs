// SPDX-License-Identifier: MIT
// Build a synthetic native frame module, then run its motion from the release.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { appendFileSync, mkdtempSync, readFileSync, realpathSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { parseArgs } from 'node:util';

const { values, positionals } = parseArgs({
    options: { help: { type: 'boolean', short: 'h' } },
    allowPositionals: true,
});
if (values.help || positionals.length !== 2) {
    const usage = 'Usage: node native_author_smoke.mjs <staged-cli> <domiro-native-motion-test>\n' +
        'Build a native frame module with the compiler beside the staged CLI, then run its motion from the release.';
    if (values.help) console.log(usage);
    else console.error(usage);
    process.exit(values.help ? 0 : 2);
}
const [cli, motion] = positionals.map(path => realpathSync(path));

function run(command, ...args) {
    const result = spawnSync(command, args, { encoding: 'utf8', timeout: 120_000 });
    if (result.error) throw result.error;
    assert.equal(result.status, 0, result.stdout + result.stderr);
    return result.stdout;
}

// Deliberately use C++ syntax so this exercises the author's C++ compiler path.
const frameSource = String.raw`
#include "domiro_frame_behavior.h"

static DomiroFrameResult DOMIRO_FRAME_CALL mount(const DomiroFrameCreate* model, void** state) {
    if (model->ref_count != 1 || !model->refs[0].writable) return DOMIRO_FRAME_CALLBACK_FAILED;
    *state = nullptr;
    return DOMIRO_FRAME_OK;
}

static DomiroFrameResult DOMIRO_FRAME_CALL update(void*, const DomiroFrameStep* frame) {
    if (frame->ref_count != 1 || !frame->refs[0].alive) return DOMIRO_FRAME_CALLBACK_FAILED;
    DomiroFramePositionWrite rows[] = {{frame->self.handle, frame->self.position},
                                      {frame->refs[0].handle, frame->refs[0].position}};
    rows[0].position.x += 60 * frame->dt_seconds;
    rows[1].position.y += 120 * frame->dt_seconds;
    return frame->stage_positions(frame->write_context, rows, 2);
}

static void DOMIRO_FRAME_CALL unmount(void*) {}

const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static constexpr DomiroFrameModuleApi api{DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), mount, update, unmount};
    return abi == DOMIRO_FRAME_ABI_VERSION ? &api : nullptr;
}
`;

const root = mkdtempSync(join(tmpdir(), 'domiro-native-author-'));
try {
    const project = join(root, 'source');
    const app = join(root, 'release');
    run(cli, 'init', project);
    const marker = join(project, 'domiro.project.json');
    const data = JSON.parse(readFileSync(marker, 'utf8'));
    const sceneFile = join(project, data.application.entryScene);
    const scene = JSON.parse(readFileSync(sceneFile, 'utf8'));
    const { model } = scene.instances[0];
    scene.instances = ['self', 'target'].map(id => ({ id, model, transform: { translation: [3, 4, 0] } }));
    writeFileSync(sceneFile, JSON.stringify(scene));
    data.nativeFrame = { modules: [{
        model: 'self', sources: ['motion.cpp'], refs: [{ alias: 'w', model: 'target', writable: true }],
    }] };
    writeFileSync(marker, JSON.stringify(data));
    writeFileSync(join(project, 'motion.cpp'), frameSource);
    run(cli, 'build', '--project', project, '--output', app);
    rmSync(project, { recursive: true });

    const manifest = join(app, 'app.manifest.json');
    const document = JSON.parse(readFileSync(manifest, 'utf8'));
    assert(!('behavior' in document), 'unexpected JS dependency');
    const module = document.nativeFrame.modules[0];
    assert.equal(module.model, 'self');
    const host = join(app, process.platform === 'win32' ? 'domiro-host.exe' : 'domiro-host');
    run(host, '--check-manifest', manifest);
    assert.match(run(motion, 'move', manifest), /native ticks=9 self\.x=12 ref\.y=22/);
    appendFileSync(join(app, module.library), '\n');
    for (const mode of ['validate-denied', 'denied']) {
        assert.match(run(motion, mode, manifest), /native frame module digest mismatch/);
    }
} finally {
    rmSync(root, { recursive: true, force: true, maxRetries: 3 });
}
console.log('Public native author build, source-free module execution and pre-load tamper rejection passed');
