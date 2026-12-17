# SPDX-License-Identifier: MIT
"""Use the repository's actual author codec for native smoke fixtures."""
import json
from pathlib import Path
import subprocess


def write_asset(path, data):
    if data.get('format') == 'domiro.mesh/1':
        encode = "import {encodeMesh} from './cli/mesh-codec.ts'; process.stdout.write(encodeMesh(await Bun.stdin.json()))"
        output = subprocess.check_output(['bun', '-e', encode], cwd=Path(__file__).resolve().parents[1],
                                         input=json.dumps(data, allow_nan=False).encode('utf-8'))
        path.write_bytes(output)
    else:
        path.write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')
