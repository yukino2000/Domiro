# SPDX-License-Identifier: MIT
"""Build a synthetic native frame module, then run its motion from the release."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def run(*args):
    return subprocess.run(args, capture_output=True, text=True, timeout=120)


def write_json(path, data):
    path.write_text(json.dumps(data), encoding='utf-8')


# Deliberately use C++ syntax so this exercises the author's C++ compiler path.
FRAME_SOURCE = r'''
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
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cli', type=Path, help='staged CLI beside the locked native compiler')
    parser.add_argument('motion', type=Path, help='domiro-native-motion-test')
    args = parser.parse_args()
    cli, motion = (p.resolve(strict=True) for p in (args.cli, args.motion))
    with tempfile.TemporaryDirectory(prefix='domiro-native-author-') as temp:
        root = Path(temp)
        project, app = root / 'source', root / 'release'
        initialized = run(cli, 'init', project)
        assert initialized.returncode == 0, initialized.stderr
        marker = project / 'domiro.project.json'
        data = json.loads(marker.read_text(encoding='utf-8'))
        scene_file = project / data['application']['entryScene']
        scene = json.loads(scene_file.read_text(encoding='utf-8'))
        model = scene['instances'][0]['model']
        scene['instances'] = [{'id': key, 'model': model, 'transform': {'translation': [3, 4, 0]}} for key in ('self', 'target')]
        write_json(scene_file, scene)
        data['nativeFrame'] = {'modules': [{'model': 'self', 'sources': ['motion.cpp'],
                                          'refs': [{'alias': 'w', 'model': 'target', 'writable': True}]}]}
        write_json(marker, data)
        (project / 'motion.cpp').write_text(FRAME_SOURCE, encoding='utf-8')
        built = run(cli, 'build', '--project', project, '--output', app)
        assert built.returncode == 0, built.stderr
        shutil.rmtree(project)
        manifest = app / 'app.manifest.json'
        document = json.loads(manifest.read_text(encoding='utf-8'))
        assert 'behavior' not in document, 'unexpected JS dependency'
        assert document['nativeFrame']['modules'][0]['model'] == 'self'
        image = app / document['nativeFrame']['modules'][0]['library']
        host = app / ('domiro-host.exe' if os.name == 'nt' else 'domiro-host')

        def check(mode, expected=''):
            proc = run(motion, mode, manifest)
            assert proc.returncode == 0 and expected in proc.stdout, proc.stdout + proc.stderr

        checked = run(host, '--check-manifest', manifest)
        assert checked.returncode == 0, checked.stderr
        check('move', 'native ticks=9 self.x=12 ref.y=22')
        image.write_bytes(image.read_bytes() + b'\n')
        check('validate-denied', 'native frame module digest mismatch')
        check('denied', 'native frame module digest mismatch')
    print('Public native author build, source-free module execution and pre-load tamper rejection passed')


if __name__ == '__main__':
    main()
