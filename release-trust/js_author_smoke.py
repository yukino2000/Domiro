# SPDX-License-Identifier: MIT
"""Build and start a synthetic JS application without opening a desktop."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import uuid


def run(*args):
    return subprocess.run(args, capture_output=True, text=True, timeout=30)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cli', type=Path, help='staged CLI with its matched components')
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)
    windows = os.name == 'nt'
    with tempfile.TemporaryDirectory(prefix='domiro-js-author-') as scratch:
        root = Path(scratch)
        project, app = root / 'source', root / 'release'
        initialized = run(cli, 'init', project)
        assert initialized.returncode == 0, initialized.stderr
        marker = project / 'domiro.project.json'
        data = json.loads(marker.read_text(encoding='utf-8'))
        data['behaviors'] = {'modules': [{'model': 'desk-01', 'module': 'smoke.js'}]}
        marker.write_text(json.dumps(data), encoding='utf-8')
        (project / 'smoke.js').write_text('() => { throw Error("authored JS mount reached") }', encoding='utf-8')
        built = run(cli, 'build', '--project', project, '--output', app)
        assert built.returncode == 0, built.stderr
        project.rename(root / 'removed-source')
        manifest = app / 'app.manifest.json'
        host = app / ('domiro-host.exe' if windows else 'domiro-host')
        checked = run(host, '--check-manifest', manifest)
        assert checked.returncode == 0 and 'authored JS mount reached' not in checked.stderr, checked.stderr
        run_id = str(uuid.uuid4())
        endpoint = r'\\.\pipe\domiro-js-author-' + run_id if windows else root / 'run.sock'
        started = run(host, '--manifest', manifest, '--run', run_id, '--endpoint', endpoint)
        assert started.returncode and 'authored JS mount reached' in started.stderr, started.stderr
    print('Public author build and source-free direct JS startup passed')


if __name__ == '__main__':
    main()
