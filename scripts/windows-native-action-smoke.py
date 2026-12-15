# SPDX-License-Identifier: MIT
"""Windows R14: stage a real C frame release and prove camera pixels.

Stage: python scripts/windows-native-action-smoke.py stage <new-dir> --player <exe> --host <exe> --zig <exe>
Verify module integrity without a desktop: python scripts/windows-native-action-smoke.py integrity <dir>
Observe camera pixels: python scripts/windows-native-action-smoke.py observe <dir>
The pixel observer requires an unlocked desktop; staging and integrity checks do not.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
import msvcrt
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import uuid

HERE = Path(__file__).resolve().parent
ACTION_NAMES = ('zoom', 'blocked-wide', 'denial-checked')
GRANTS = [ACTION_NAMES[0], ACTION_NAMES[2]]
PAYLOAD = ('app/app.manifest.json', 'app/scene.tri', 'app/native-frame-0.dll',
           'app/domiro-player.exe', 'app/domiro-host.exe', 'fixture.c')


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def report(path, value):
    path.write_text(json.dumps(value, indent=2) + '\n', encoding='utf-8')


def run(argv, expect=0, timeout=20, env=None):
    proc = subprocess.run(argv, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding='utf-8', timeout=timeout, env=env)
    assert proc.returncode == expect, (argv, proc.returncode, proc.stdout, proc.stderr)
    return proc


def command(root, binary, *arguments):
    return [root / 'app' / f'domiro-{binary}.exe', *arguments]


def manifest(root):
    return root / 'app' / 'app.manifest.json'


def fixture(digest):
    def tool(name):
        return {'name': name, 'description': name, 'inputSchema': {'type': 'object', 'additionalProperties': False},
                'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': name}}}

    return {'format': 'domiro.app/1', 'projectId': 'windows-native-action-smoke', 'scene': 'scene.tri',
            'display': {'surfaces': [{'id': 'main', 'viewport': 'primary', 'layer': 'regular',
                'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 360, 'height': 240}}]},
            'cameras': [{'id': name, 'projection': 'orthographic', 'eye': [0, 0, 5], 'target': [0, 0, 0],
                         'orthoHeight': height} for name, height in [('wide', 4), ('tight', 2.4)]],
            'viewports': [{'id': 'primary', 'camera': 'wide'}], 'tools': [tool(name) for name in ACTION_NAMES],
            'presentation': {'bindings': [{'action': action, 'marker': action, 'op': 'camera.activate',
                                          'viewport': 'primary', 'camera': camera}
                                         for action, camera in zip(ACTION_NAMES, ('tight', 'wide'))]},
            'behaviorModels': [{'id': 'square', 'triangleOffset': 0, 'triangleCount': 2, 'translation': [0, 0, 0]}],
            'nativeFrame': {'format': 'domiro.app.native-frame/1', 'modules': [
                {'model': 'square', 'library': 'native-frame-0.dll', 'sha256': digest, 'refs': [], 'actions': GRANTS}]}}


def managed(root, run_id):
    return command(root, 'player', '--manifest', manifest(root), '--run', run_id,
                   '--endpoint', rf'\\.\pipe\domiro-{run_id}')


def verify(root):
    expected = json.loads((root / 'SHA256.json').read_text(encoding='utf-8'))
    actual = {leaf: sha(root / leaf) for leaf in PAYLOAD}
    assert expected == actual, (expected, actual)
    assert set(item.name for item in (root / 'app').iterdir()) == {Path(leaf).name for leaf in PAYLOAD if '/' in leaf}
    assert json.loads(manifest(root).read_text(encoding='utf-8')) == fixture(actual['app/native-frame-0.dll'])
    return actual


def rejected(argv, diagnostic):
    refusal = run(argv, expect=1)
    assert diagnostic in refusal.stderr, (diagnostic, refusal.stderr)
    return {'exit': refusal.returncode, 'stderr': refusal.stderr.strip()}


def integrity(root):
    verify(root)
    # Change the module digest in a disposable copy, not the staged fixture.
    with tempfile.TemporaryDirectory(prefix='tamper-', dir=root) as scratch:
        variant = Path(scratch)
        shutil.copytree(root / 'app', variant / 'app')
        image = variant / 'app' / 'native-frame-0.dll'
        image.write_bytes(image.read_bytes() + b'\0')
        rows = {}
        for binary in ('host', 'player'):
            rows[binary] = rejected(command(variant, binary, '--check-manifest', manifest(variant)),
                                    'native frame module digest mismatch')
        run_id = str(uuid.uuid4())
        rows['directLaunch'] = rejected(managed(variant, run_id), 'native frame module digest mismatch')
        try:
            open(rf'\\.\pipe\domiro-{run_id}', 'rb').close()
        except FileNotFoundError:
            pass
        else:
            raise AssertionError('tampered fixture left a live Run endpoint')
    report(root / 'integrity.json', rows)
    return rows


def print_operator_steps(root):
    def ps(*args):
        return ' '.join("'" + str(arg).replace("'", "''") + "'" for arg in args)

    print('Inspect fixture.c, app/app.manifest.json and SHA256.json to identify the staged fixture.')
    print('On an unlocked desktop (do not move, minimize or cover the test window):')
    print('  & ' + ps(sys.executable, Path(__file__).resolve(), 'observe', root))
    print('Repeat the headless integrity checks:')
    print('  & ' + ps(sys.executable, Path(__file__).resolve(), 'integrity', root))
    print('Archive evidence if needed, then remove the temporary folder:')
    print('  Remove-Item -LiteralPath ' + ps(root) + ' -Recurse')


def stage(root, args):
    root.mkdir()  # Do not overwrite a different fixture.
    app = root / 'app'
    app.mkdir()
    for binary in ('player', 'host'):
        shutil.copyfile(getattr(args, binary).resolve(strict=True), app / f'domiro-{binary}.exe')
    source = root / 'fixture.c'
    shutil.copyfile(HERE / 'windows-native-action-smoke.c', source)
    include = HERE.parent / 'native-behavior' / 'include'
    # Zig emits build-only import libraries and PDBs; never put those in app/.
    with tempfile.TemporaryDirectory(prefix='build-', dir=root) as scratch:
        dll = Path(scratch) / 'native-frame-0.dll'
        env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(Path(scratch) / 'global'), ZIG_LOCAL_CACHE_DIR=str(Path(scratch) / 'local'))
        run([args.zig.resolve(strict=True), 'cc', '-target', 'x86_64-windows-gnu', '-shared', '-O2',
             '-std=c11', '-Wall', '-Wextra', '-Werror', '-DDOMIRO_FRAME_BUILD_MODULE', '-I', include, source, '-o', dll],
            timeout=120, env=env)
        shutil.copyfile(dll, app / dll.name)
    (app / 'scene.tri').write_text('DOMIRO_TRIANGLES 1\n-1 -1 0 1 -1 0 1 1 0\n-1 -1 0 1 1 0 -1 1 0\n', encoding='utf-8')
    report(manifest(root), fixture(sha(app / 'native-frame-0.dll')))
    report(root / 'SHA256.json', {leaf: sha(root / leaf) for leaf in PAYLOAD})
    host = json.loads(run(command(root, 'host', '--capabilities')).stdout)
    player = json.loads(run(command(root, 'player', '--check-manifest', manifest(root))).stdout)
    assert host.get('nativeFrameActions') == player.get('nativeFrameActions') == 1, (host, player)
    run(command(root, 'host', '--check-manifest', manifest(root)))
    refusals = integrity(root)
    report(root / 'preflight.json', {'player': player, 'host': host, 'integrity': refusals})
    print(f'Preflight inputs staged: {root}')
    print(f'Manifest SHA-256: {sha(manifest(root))}')
    print_operator_steps(root)


def bind(lib, name, restype, *argtypes):
    fn = getattr(lib, name)
    fn.restype, fn.argtypes = restype, argtypes
    return fn


def until(check, what, seconds=10):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if value := check():
            return value
        time.sleep(.04)
    raise AssertionError(what)


class Desktop:
    def __init__(self):
        user, gdi, kernel = (c.WinDLL(name, use_last_error=True) for name in ('user32', 'gdi32', 'kernel32'))
        bind(user, 'SetProcessDPIAware', w.BOOL)()
        self.find = bind(user, 'FindWindowExW', w.HWND, w.HWND, w.HWND, w.LPCWSTR, w.LPCWSTR)
        self.owner = bind(user, 'GetWindowThreadProcessId', w.DWORD, w.HWND, c.POINTER(w.DWORD))
        self.visible = bind(user, 'IsWindowVisible', w.BOOL, w.HWND)
        self.position = bind(user, 'SetWindowPos', w.BOOL, w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT)
        self.get_rect = bind(user, 'GetClientRect', w.BOOL, w.HWND, c.POINTER(w.RECT))
        self.get_dc = bind(user, 'GetDC', w.HDC, w.HWND)
        self.release_dc = bind(user, 'ReleaseDC', c.c_int, w.HWND, w.HDC)
        self.create_dc = bind(gdi, 'CreateCompatibleDC', w.HDC, w.HDC)
        self.create_dib = bind(gdi, 'CreateDIBSection', w.HBITMAP, w.HDC, c.c_void_p, w.UINT,
                               c.POINTER(c.c_void_p), w.HANDLE, w.DWORD)
        self.select = bind(gdi, 'SelectObject', w.HANDLE, w.HDC, w.HANDLE)
        self.delete_bitmap = bind(gdi, 'DeleteObject', w.BOOL, w.HANDLE)
        self.delete_dc = bind(gdi, 'DeleteDC', w.BOOL, w.HDC)
        self.copy = bind(gdi, 'BitBlt', w.BOOL, w.HDC, c.c_int, c.c_int, c.c_int, c.c_int,
                         w.HDC, c.c_int, c.c_int, w.DWORD)
        self.flush = bind(gdi, 'GdiFlush', w.BOOL)
        self.wait_pipe = bind(kernel, 'WaitNamedPipeW', w.BOOL, w.LPCWSTR, w.DWORD)
        self.peek = bind(kernel, 'PeekNamedPipe', w.BOOL, w.HANDLE, c.c_void_p, w.DWORD,
                         c.POINTER(w.DWORD), c.POINTER(w.DWORD), c.POINTER(w.DWORD))

    def window(self, pid):
        hwnd = None
        while hwnd := self.find(None, hwnd, 'Domiro.Player.Scene', None):
            owner = w.DWORD()
            self.owner(hwnd, c.byref(owner))
            if owner.value == pid and self.visible(hwnd):
                return hwnd
        return None

    def rpc(self, child, run_id, method, params=None):
        name = rf'\\.\pipe\domiro-{run_id}'

        def connect():
            assert child.poll() is None, f'Player exited with status {child.returncode}; see player.log'
            if self.wait_pipe(name, 50):
                try:
                    return open(name, 'r+b', buffering=0)
                except OSError as error:
                    if error.errno in (2, 22):
                        return None
                    raise
            code = c.get_last_error()
            if code not in (2, 121, 231):
                raise c.WinError(code)
            return None

        with until(connect, f'No production Run pipe: {method}') as pipe:
            pipe.write(json.dumps({'id': 1, 'runId': run_id, 'method': method, 'params': params or {}}).encode() + b'\n')
            handle = msvcrt.get_osfhandle(pipe.fileno())
            buffer = bytearray()

            def receive():
                available = w.DWORD()
                if not self.peek(handle, None, 0, None, c.byref(available), None):
                    raise c.WinError(c.get_last_error())
                if available.value:
                    buffer.extend(pipe.read(available.value))
                    if b'\n' in buffer:
                        return json.loads(buffer.partition(b'\n')[0])
                return None

            reply = until(receive, f'No Run RPC reply: {method}', 3)
        assert reply.get('id') == 1 and 'result' in reply, reply
        return reply['result']

    def picture(self, hwnd):
        rect = w.RECT()
        assert self.visible(hwnd) and self.get_rect(hwnd, c.byref(rect)), 'test window is not visible'
        width, height = rect.right, rect.bottom
        assert width > 0 and height > 0
        info = struct.pack('<IiiHHIIiiII', 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
        dc = self.get_dc(hwnd)
        assert dc
        try:
            memory = self.create_dc(dc)
            assert memory
            try:
                bits = c.c_void_p()
                bitmap = self.create_dib(memory, c.c_char_p(info), 0, c.byref(bits), None, 0)
                assert bitmap and bits.value
                try:
                    previous = self.select(memory, bitmap)
                    assert previous
                    try:
                        assert self.copy(memory, 0, 0, width, height, dc, 0, 0, 0x00CC0020), 'client capture failed'
                        assert self.flush(), 'client capture flush failed'
                        pixels = c.string_at(bits, 4 * width * height)
                    finally:
                        self.select(memory, previous)
                finally:
                    self.delete_bitmap(bitmap)
            finally:
                self.delete_dc(memory)
        finally:
            self.release_dc(hwnd, dc)
        # DIB's fourth channel is unused: compare displayed BGR only.
        normalized = bytearray(pixels)
        normalized[3::4] = bytes(width * height)
        return width, height, bytes(normalized)


def camera(picture, zoomed):
    width, height, pixels = picture

    def at(x, y):
        i = 4 * (y * width + x)
        return pixels[i:i + 3]

    bg = at(2, 2)
    center = at(width // 2, height // 2)
    shoulders = [at(width // 2 + round(sign * .31 * height), height // 2) for sign in (-1, 1)]
    outer = [at(width // 2 + round(sign * .48 * height), height // 2) for sign in (-1, 1)]
    return center != bg and all((point != bg) == zoomed for point in shoulders) and outer == [bg, bg]


def save_bmp(path, picture):
    width, height, pixels = picture
    header = struct.pack('<2sIHHI', b'BM', 54 + len(pixels), 0, 0, 54)
    info = struct.pack('<IiiHHIIiiII', 40, width, -height, 1, 32, 0, len(pixels), 0, 0, 0, 0)
    path.write_bytes(header + info + pixels)


def observe(root):
    hashes = verify(root)
    out = root / ('visual-' + str(uuid.uuid4()))
    out.mkdir()
    observe_pixels(root, out, hashes)


def observe_pixels(root, out, hashes):
    desktop = Desktop()
    run_id = str(uuid.uuid4())
    with (out / 'player.log').open('wb') as log, subprocess.Popen(
            managed(root, run_id), cwd=root / 'app', stdout=log, stderr=log, stdin=subprocess.DEVNULL) as child:
        def rpc(method, params=None):
            return desktop.rpc(child, run_id, method, params)

        def markers():
            journal = rpc('runs.watch', {'after': 0})
            assert 'gap' not in journal, journal
            return [(event['name'], event['marker']) for event in journal['events'] if event['type'] == 'execution.marker']

        try:
            live = rpc('runs.status')
            assert live['runId'] == run_id and live['state'] == 'ready' and live['kind'] == 'desktop', live
            hwnd = until(lambda: desktop.window(child.pid), 'Player-owned visible HWND not found')
            assert desktop.position(hwnd, -1, 45, 70, 0, 0, 0x0011)  # topmost, no resize or activation

            def sample(zoomed):
                pic = desktop.picture(hwnd)
                return pic if camera(pic, zoomed) else None

            before = until(lambda: sample(False), 'No visible wide-camera baseline', 4)
            assert markers() == [], 'Baseline must precede the first native action'
            save_bmp(out / '01-before.bmp', before)
            after = until(lambda: sample(True), 'Allowlisted native zoom did not expand visible geometry')
            save_bmp(out / '02-allowlisted-zoom.bmp', after)
            assert before != after
            expected_before = [('zoom', 'zoom')]
            assert markers() == expected_before, 'Expected the zoom alone before testing denial'
            expected_final = expected_before + [('denial-checked', 'denial-checked')]
            deadline = time.monotonic() + 12
            while True:
                assert desktop.picture(hwnd) == after, 'Unallowlisted camera or same-callback position write changed pixels'
                seen = markers()
                assert seen in (expected_before, expected_final), seen
                if seen == expected_final:
                    break
                assert time.monotonic() < deadline, 'DLL did not report DOMIRO_FRAME_ACTION_DENIED'
                time.sleep(.08)
            for _ in range(10):
                time.sleep(.08)
                assert desktop.picture(hwnd) == after and markers() == expected_final, 'Denied path had a delayed side effect'
            save_bmp(out / '03-after-denial.bmp', desktop.picture(hwnd))
            assert (out / '02-allowlisted-zoom.bmp').read_bytes() == (out / '03-after-denial.bmp').read_bytes()
            assert rpc('runs.stop')['state'] == 'stopping'
            assert child.wait(timeout=8) == 0
            changed = sum(before[2][i:i + 3] != after[2][i:i + 3] for i in range(0, len(after[2]), 4))
            report(out / 'result.json', {'runId': run_id, 'manifestSha256': hashes['app/app.manifest.json'],
                   'dllSha256': hashes['app/native-frame-0.dll'], 'clientPixels': list(after[:2]),
                   'zoomChangedPixels': changed, 'afterDenialChangedPixels': 0, 'markers': seen, 'stop': 'clean'})
            print(f'Genuine HWND pixels: zoom changed {changed}; denial changed 0. Evidence: {out}')
        finally:
            if child.poll() is None:
                child.kill()


def main():
    if not __debug__:
        raise SystemExit('Run this smoke without Python optimization (assertions are required).')
    assert sys.platform == 'win32' and struct.calcsize('P') == 8, 'Windows x64 only'
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest='mode', required=True)
    for mode in ('stage', 'integrity', 'observe'):
        child = modes.add_parser(mode)
        child.add_argument('directory', type=Path)
        if mode == 'stage':
            for name in ('player', 'host', 'zig'):
                child.add_argument('--' + name, type=Path, required=True)
    args = parser.parse_args()
    root = args.directory.resolve()
    if args.mode == 'stage':
        stage(root, args)
    elif args.mode == 'integrity':
        print(json.dumps(integrity(root)))
    else:
        observe(root)


if __name__ == '__main__':
    main()
