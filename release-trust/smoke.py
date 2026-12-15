# SPDX-License-Identifier: MIT
"""Verify static admission and direct headless JS startup on a synthetic release."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import uuid


def digest(data):
    return hashlib.sha256(data).hexdigest()


def write_json(path, data):
    path.write_text(json.dumps(data) + '\n', encoding='utf-8')


def run(args):
    return subprocess.run(args, capture_output=True, text=True, timeout=15)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('host', type=Path, help='staged engine-free domiro-host')
    parser.add_argument('component', type=Path, help='verified JS-only QuickJS component')
    args = parser.parse_args()
    installed = args.host.resolve(strict=True)
    windows = os.name == 'nt'
    library = 'domiro-behavior-runtime.dll' if windows else 'libdomiro-behavior-runtime.so'
    with tempfile.TemporaryDirectory(prefix='domiro-js-release-') as tmp:
        root = Path(tmp)
        app = root / 'release'
        app.mkdir()
        host, component = app / installed.name, app / library
        shutil.copy2(installed, host)
        shutil.copyfile(args.component.resolve(strict=True), component)
        manifest = app / 'app.manifest.json'
        source = app / 'behavior.source.json'
        write_json(source, {
            'format': 'domiro.behavior.input/1', 'releaseId': 'a' * 64,
            'scene': {'models': [{'id': 'desk', 'position': [0, 0, 0]}]},
            'behaviors': [{'model': 'desk', 'label': 'test.js',
                           'source': '() => { throw Error("smoke mount reached") }', 'refs': []}],
            'fixedStep': {'dt': 0.25, 'steps': 2},
        })
        write_json(manifest, {'format': 'domiro.app/1', 'projectId': 'release-smoke', 'tools': [], 'behavior': {
            'format': 'domiro.app.behavior/1', 'source': source.name,
            'sha256': digest(source.read_bytes()), 'componentSha256': digest(component.read_bytes()),
        }})

        def direct(target=manifest):
            run_id = str(uuid.uuid4())
            endpoint = r'\\.\pipe\domiro-release-smoke-' + run_id if windows else root / 'run.sock'
            return run([host, '--manifest', target, '--run', run_id, '--endpoint', endpoint])

        def static(diagnostic=None):
            result = run([host, '--check-manifest', manifest])
            assert 'smoke mount reached' not in result.stderr, result.stderr
            if diagnostic:
                assert result.returncode and diagnostic in result.stderr, result.stderr
            else:
                assert result.returncode == 0, result.stderr

        def executes(path=manifest):
            result = direct(path)
            assert result.returncode and 'smoke mount reached' in result.stderr, result.stderr

        static()
        executes()
        original_manifest, original_source = manifest.read_bytes(), source.read_bytes()
        for capabilities, diagnostic in [
            ({'events': [], 'actions': []}, None),
            ({'events': ['unknown'], 'actions': []}, 'undeclared'),
            ({'events': ['*'], 'actions': []}, 'invalid'),
            ({'events': [], 'actions': [], 'positions': 'read'}, None),
            ({'events': [], 'actions': [], 'positions': 'write'}, 'capabilities.positions'),
            ({'events': [], 'actions': [], 'positions': None}, 'capabilities.positions'),
            ({'events': [], 'positions': 'read'}, 'invalid release behavior capabilities'),
            ({'events': [], 'actions': [], 'other': 'read'}, 'invalid release behavior capabilities'),
        ]:
            source_data = json.loads(original_source)
            source_data['behaviors'][0]['capabilities'] = capabilities
            write_json(source, source_data)
            manifest_data = json.loads(original_manifest)
            manifest_data['behavior']['sha256'] = digest(source.read_bytes())
            write_json(manifest, manifest_data)
            static(diagnostic)
            if diagnostic is None:
                executes()
            else:
                denied = direct()
                assert denied.returncode and diagnostic in denied.stderr and 'smoke mount reached' not in denied.stderr, denied.stderr
        manifest.write_bytes(original_manifest)
        source.write_bytes(original_source)
        moved = shutil.copytree(app, root / 'copy')
        executes(moved / manifest.name)
        for file, diagnostic in [(source, 'source digest mismatch'), (component, 'runtime component digest mismatch')]:
            original = file.read_bytes()
            file.write_bytes(original + b'\n')
            static(diagnostic)
            denied = direct()
            assert denied.returncode and diagnostic in denied.stderr and 'smoke mount reached' not in denied.stderr, denied.stderr
            file.write_bytes(original)
        executes()
    print('JS release: static check does not execute; direct/copied package executes; invalid capabilities and tamper fail before mount')


if __name__ == '__main__':
    main()
