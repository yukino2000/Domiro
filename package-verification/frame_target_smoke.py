# SPDX-License-Identifier: MIT
"""Static-only preflight of a copied x64 release and a real ARM64 SDK library.

Cross-compile a benign SDK frame source with private Zig: `zig cc -target
 aarch64-windows-gnu -shared -DDOMIRO_FRAME_BUILD_MODULE -I <sdk> frame.c -o frame.dll`
(or aarch64-linux-gnu.2.28 with -fPIC and .so). Pass that image and a known-good
same-platform x64 package. No module loads or grants.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile


def assert_arm64(data, windows):
    if windows:
        assert data[:2] == b'MZ'
        pe = struct.unpack_from('<I', data, 60)[0]
        assert data[pe:pe + 4] == b'PE\0\0' and struct.unpack_from('<H', data, pe + 4)[0] == 0xaa64
    else:
        assert data[:7] == b'\x7fELF\x02\x01\x01' and struct.unpack_from('<HH', data, 16) == (3, 183)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('app', type=Path)
    parser.add_argument('arm64_image', type=Path)
    parser.add_argument('--host', type=Path, help='optional rebuilt host to stage in the scratch copy')
    parser.add_argument('--player', type=Path, help='optional rebuilt player to stage in the scratch copy')
    args = parser.parse_args()
    windows = sys.platform == 'win32'
    suffix = '.exe' if windows else ''
    image = args.arm64_image.read_bytes()
    assert_arm64(image, windows)
    with tempfile.TemporaryDirectory(prefix='domiro-frame-target-') as temporary:
        app = Path(temporary) / 'app'
        shutil.copytree(args.app, app)
        players = (('domiro-host', args.host), ('domiro-player', args.player))
        for name, binary in players:
            if binary is not None:
                shutil.copy2(binary, app / (name + suffix))
        manifest = app / 'app.manifest.json'
        document = json.loads(manifest.read_bytes())
        module = document['nativeFrame']['modules'][0]
        library = module['library']
        assert library == ('native-frame-0.dll' if windows else 'native-frame-0.so')
        path = app / library
        failures = []

        def check(label, expected=None, excluded=None):
            for name, _ in players:
                result = subprocess.run([app / (name + suffix), '--check-manifest', manifest],
                                        capture_output=True, text=True, timeout=20)
                observed = (result.stderr or result.stdout).strip()
                print(f'{name} {label} [exit {result.returncode}]: {observed}')
                accepted = result.returncode == 0 if expected is None else (
                    result.returncode != 0 and expected in result.stderr and (excluded is None or excluded not in result.stderr)
                )
                if not accepted:
                    failures.append(f'{name} {label}')

        check('x64 control')
        path.write_bytes(image)
        check('unmatched digest', 'native frame module digest mismatch', 'unsupported architecture')

        def stage(data):
            path.write_bytes(data)
            module['sha256'] = hashlib.sha256(data).hexdigest()
            manifest.write_text(json.dumps(document) + '\n', encoding='utf-8')

        stage(image)
        check('ARM64 matched digest', f'nativeFrame.modules[0] ({library}): unsupported architecture (expected x64)')
        stage(image[:32])
        check('truncated image', 'truncated native frame image', 'unsupported architecture')
        assert not failures, ', '.join(failures)


if __name__ == '__main__':
    main()
