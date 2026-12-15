# SPDX-License-Identifier: MIT
"""Check native images without loading them."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('driver', type=Path, help='domiro-native-motion-test')
    parser.add_argument('images', type=Path, nargs='+', help='real frame SDK libraries')
    args = parser.parse_args()
    win = sys.platform == 'win32'
    extension = 'dll' if win else 'so'
    for image in args.images:
        with tempfile.TemporaryDirectory(prefix='domiro-frame-audit-') as tmp:
            root = Path(tmp)
            manifest = root / 'app.manifest.json'
            library = root / ('native-frame-0.' + extension)
            document = {'format': 'domiro.app/1', 'projectId': 'audit', 'tools': [],
                        'behaviorModels': [{'id': 'self', 'triangleOffset': 0, 'triangleCount': 1, 'translation': [0, 0, 0]}],
                        'nativeFrame': {'format': 'domiro.app.native-frame/1', 'modules': [
                            {'model': 'self', 'library': library.name, 'sha256': '', 'refs': []}]}}

            def stage(data):
                library.write_bytes(data)
                document['nativeFrame']['modules'][0]['sha256'] = hashlib.sha256(data).hexdigest()
                manifest.write_text(json.dumps(document), encoding='utf-8')

            def check(mode, diagnostic=None):
                child = subprocess.run([str(args.driver.resolve()), mode, str(manifest)], capture_output=True, text=True, timeout=8)
                assert child.returncode == 0 and (not diagnostic or diagnostic in child.stdout), child.stdout + child.stderr

            data = image.read_bytes()
            stage(data)
            check('validate')
            row = document['nativeFrame']['modules'][0]
            if win:
                # Missing and empty lists both expose no native actions; IDs match exactly.
                row['actions'] = []
                stage(data)
                check('validate')
                names = [f'action.{n}' for n in range(62)] + ['A' * 128, 'é' * 64]
                document['tools'] = [{'name': name} for name in names]
                row['actions'] = names
                stage(data)
                check('validate')
                for invalid, diagnostic in [
                    (None, 'invalid native frame actions list'),
                    ('action.0', 'invalid native frame actions list'),
                    (names + ['extra'], 'invalid native frame actions list'),
                    ([1], 'invalid native frame action ID'),
                    ([''], 'invalid native frame action ID'),
                    (['native*'], 'invalid native frame action ID'),
                    (['x\0'], 'invalid native frame action ID'),
                    (['é' * 65], 'invalid native frame action ID'),
                    (['action.0', 'action.0'], 'duplicate native frame action ID'),
                    (['Action.0'], 'exactly one declared tool'),
                    (['missing'], 'exactly one declared tool'),
                ]:
                    row['actions'] = invalid
                    stage(data)
                    check('validate-denied', diagnostic)
                row['actions'] = ['action.0']
                document['tools'].append({'name': 'action.0'})
                stage(data)
                check('validate-denied', 'exactly one declared tool')
                document['tools'] = []
            else:
                row['actions'] = []
                stage(data)
                check('validate-denied', 'supported only on Windows')
            del row['actions']
            stage(data)
            library.write_bytes(data + b'changed')
            check('validate-denied', 'digest mismatch')
            bad = bytearray(data)
            if win:
                # Rewrite the first dependency name without modifying any code or loading the image.
                pe = struct.unpack_from('<I', bad, 60)[0]
                section_count, size = struct.unpack_from('<H12xH', bad, pe + 6)
                table = pe + 24 + size
                sections = [struct.unpack_from('<III', bad, table + 40 * j + 12) for j in range(section_count)]

                def raw(rva):
                    return next(offset + rva - address for address, length, offset in sections if address <= rva < address + length)

                imports = raw(struct.unpack_from('<I', bad, pe + 144)[0])
                name = raw(struct.unpack_from('<I', bad, imports + 12)[0])
                bad[name] = ord('z')
            else:
                # Turn the first DT_NEEDED into an unsupported search-path entry.
                ph = struct.unpack_from('<Q', bad, 32)[0]
                ph_size, ph_count = struct.unpack_from('<HH', bad, 54)
                for offset in range(ph, ph + ph_size * ph_count, ph_size):
                    kind, dynamic, size = struct.unpack_from('<I4xQ16xQ', bad, offset)
                    if kind == 2:
                        entries = range(dynamic, dynamic + size, 16)
                        needed = next((p for p in entries if struct.unpack_from('<Q', bad, p)[0] == 1), dynamic)
                        struct.pack_into('<Q', bad, needed, 29)
                        break
                else:
                    raise AssertionError('test library has no dynamic metadata')
            stage(bad)
            check('validate-denied', 'unsafe native frame dependency')
    print(f'native frame audit: {len(args.images)} real images checked without loading')


if __name__ == '__main__':
    main()
