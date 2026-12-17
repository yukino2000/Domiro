# SPDX-License-Identifier: MIT
"""Run on an unlocked Windows GPU desktop: python runtime/tests/rendered_frame_acceptance.py.

Requires built dist/domiro.exe, dist/domiro-player.exe, and a v3 GPU renderer
under dist/native/Release (override with --renderer). Run on the active input
desktop, not from a service, locked session, or private test desktop. Keep
other desktop tests and topmost windows clear of the capture area. No grants.
"""
import argparse
from contextlib import ExitStack
import ctypes as C
from ctypes import wintypes as W
import json
import msvcrt
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tempfile
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]
write_asset = runpy.run_path(str(ROOT / 'scripts/fixture_mesh.py'))['write_asset']


def command(*args):
    return subprocess.check_output([str(a) for a in args], timeout=30, text=True)


def make_package(cli, root, name, lights):
    # Compose the existing render-scene.test.ts material/UV fixture and the
    # windows-multisurface-smoke.py camera marker pattern in a single authored export.
    source, output = root / (name + '-src'), root / name
    source.mkdir()

    def put(file, data):
        write_asset(source / file, data)

    def texture(file, pixels):
        header = struct.pack('<BBBHHBHHHHBB', 0, 0, 2, 0, 0, 0, 0, 0, 2, 1, 32, 0x28)
        (source / file).write_bytes(header + bytes(c for r, g, b in pixels for c in (b, g, r, 255)))

    texture('base.tga', [(255, 255, 255), (128, 255, 255)])
    texture('bake.tga', [(0, 64, 0), (32, 0, 0)])
    for side, alpha, shadow, lit in [('left', 1, [0, .5, 0], [.5, 0, 0]),
                                    ('right', .5, [.5, 0, 0], [0, 0, 1])]:
        put(side + '.material.json', {'format': 'domiro.material/1', 'baseTexture': 'base.tga',
            'lightmap': 'bake.tga', 'baseColorFactor': [1, 1, 1, alpha],
            'alphaMode': 'blend' if alpha < 1 else 'opaque',
            'toonRamp': [{'threshold': -1, 'color': shadow}, {'threshold': .5, 'color': lit}]})
    # A bright back face extends below the foreground so depth isn't inferred from a missing asset.
    put('back.material.json', {'format': 'domiro.material/1', 'baseColorFactor': [0, 1, 0, 1],
                              'toonRamp': [{'threshold': -1, 'color': [1, 1, 1]}]})
    vertices, faces = [], []
    for label, left, right, bottom, top, z, uv, uv2 in [
        ('left', -2, -.2, -1, 1, .5, .25, .75), ('right', .2, 2, -1, 1, 0, .75, .25),
        ('back', -2, -.2, -1.5, .9, -.5, .25, .25),
    ]:
        corners = []
        for i, (x, y) in enumerate([(left, bottom), (right, bottom), (right, top), (left, top)]):
            vertex = f'{label}-{i}'
            vertices.append({'id': vertex, 'position': [x, y, z]})
            corners.append({'vertex': vertex, 'uv': [uv, .5], 'uv2': [uv2, .5], 'normal': [0, 0, 1]})
        faces.append({'id': label, 'material': label + '.material.json', 'corners': corners})
    put('shape.mesh', {'format': 'domiro.mesh/1', 'vertices': vertices, 'faces': faces})
    put('shape.model.json', {'format': 'domiro.model/1', 'meshes': ['shape.mesh']})
    put('shape.scene.json', {'format': 'domiro.scene/1', 'instances': [{'id': 'shape', 'model': 'shape.model.json'}], 'lights': lights})
    put('shift.action.json', {'format': 'domiro.action/1', 'id': 'shift', 'plan': {
        'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': 'cut'}}})
    put('domiro.project.json', {
        'format': 'domiro.project/1', 'application': {'id': 'domiro.rendered-frame-acceptance', 'entryScene': 'shape.scene.json'},
        'display': {'surfaces': [{'id': 'main', 'viewport': 'desktop', 'layer': 'overlay',
            'transparent': True, 'borderless': True, 'resizable': False,
            'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 320, 'height': 240}}]},
        'cameras': [{'id': label, 'projection': 'orthographic', 'eye': [x, 0, 5], 'target': [x, 0, 0], 'up': [0, 1, 0],
                     'orthoHeight': 4, 'near': 1, 'far': 9} for label, x in [('initial', 0), ('shifted', .5)]],
        'viewports': [{'id': 'desktop', 'camera': 'initial'}],
        'actions': {'sources': ['shift.action.json']},
        'mcp': {'tools': [{'name': 'shift', 'action': 'shift', 'description': 'Switch view',
                           'inputSchema': {'type': 'object', 'additionalProperties': False}}]},
        'presentation': {'bindings': [{'action': 'shift', 'marker': 'cut', 'op': 'camera.activate',
                                         'viewport': 'desktop', 'camera': 'shifted'}]},
    })
    command(cli, 'build', '--project', source, '--output', output)
    shutil.rmtree(source)
    return output


def wait_until(read, message, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = read()
        if result is not None:
            return result
        time.sleep(.045)
    raise AssertionError(message())


def bind(dll, name, result, *params):
    f = getattr(dll, name)
    f.argtypes, f.restype = params, result
    return f


def checked(operation, result):
    if not result:
        error = C.get_last_error()
        detail = C.FormatError(error).strip() if error else 'no Win32 extended error'
        raise OSError(f'{operation} failed (Win32 {error}: {detail})')
    return result


def read_reply(connection, peek, method, timeout=5):
    handle = msvcrt.get_osfhandle(connection.fileno())
    deadline = time.monotonic() + timeout
    reply = bytearray()
    available = W.DWORD()
    while time.monotonic() < deadline:
        checked(f'PeekNamedPipe ({method})', peek(handle, None, 0, None, C.byref(available), None))
        if available.value:
            if len(reply) + available.value > 65536:
                raise ValueError(f'oversized RPC reply ({method})')
            chunk = connection.read(available.value)  # Only this client consumes the byte stream.
            if not chunk:
                raise EOFError(f'truncated RPC reply ({method})')
            reply.extend(chunk)
            if b'\n' in reply:
                return json.loads(reply)
        else:
            time.sleep(.01)
    raise TimeoutError(f'player RPC reply timed out ({method})')


class Desktop:
    def __init__(self):
        user = C.WinDLL('user32', use_last_error=True)
        gdi = C.WinDLL('gdi32', use_last_error=True)
        kernel = C.WinDLL('kernel32', use_last_error=True)
        self.peek = bind(kernel, 'PeekNamedPipe', W.BOOL, W.HANDLE, C.c_void_p, W.DWORD,
                         C.POINTER(W.DWORD), C.POINTER(W.DWORD), C.POINTER(W.DWORD))
        open_input = bind(user, 'OpenInputDesktop', W.HANDLE, W.DWORD, W.BOOL, W.DWORD)
        close_desktop = bind(user, 'CloseDesktop', W.BOOL, W.HANDLE)
        thread_desktop = bind(user, 'GetThreadDesktop', W.HANDLE, W.DWORD)
        thread_id = bind(kernel, 'GetCurrentThreadId', W.DWORD)
        object_info = bind(user, 'GetUserObjectInformationW', W.BOOL, W.HANDLE, C.c_int,
                           C.c_void_p, W.DWORD, C.POINTER(W.DWORD))

        def name(handle):
            text = C.create_unicode_buffer(256)
            size = W.DWORD()
            checked('GetUserObjectInformationW(UOI_NAME)', object_info(handle, 2, text, C.sizeof(text), C.byref(size)))
            return text.value

        # Read-only preflight: never switch, unlock, or change permissions.
        active = checked('OpenInputDesktop (requires an unlocked interactive desktop)', open_input(0, False, 1))
        try:
            own = name(checked('GetThreadDesktop', thread_desktop(thread_id())))
            current = name(active)
            if own != current:
                raise RuntimeError(f'smoke desktop {own!r} is not the active input desktop {current!r}')
        finally:
            close_desktop(active)
        metrics = bind(user, 'GetSystemMetrics', C.c_int, C.c_int)
        bind(user, 'SetProcessDpiAwarenessContext', W.BOOL, C.c_void_p)(-4)
        self.screen_extent = metrics(0), metrics(1)
        self.callback = C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
        self.enum = bind(user, 'EnumWindows', W.BOOL, self.callback, W.LPARAM)
        self.pid = bind(user, 'GetWindowThreadProcessId', W.DWORD, W.HWND, C.POINTER(W.DWORD))
        self.cls = bind(user, 'GetClassNameW', C.c_int, W.HWND, W.LPWSTR, C.c_int)
        self.visible = bind(user, 'IsWindowVisible', W.BOOL, W.HWND)
        self.rect = bind(user, 'GetClientRect', W.BOOL, W.HWND, C.POINTER(W.RECT))
        self.origin = bind(user, 'ClientToScreen', W.BOOL, W.HWND, C.POINTER(W.POINT))
        self.place = bind(user, 'SetWindowPos', W.BOOL, W.HWND, W.HWND, C.c_int, C.c_int, C.c_int, C.c_int, W.UINT)
        self.post = bind(user, 'PostMessageW', W.BOOL, W.HWND, W.UINT, W.WPARAM, W.LPARAM)
        self.dc = bind(user, 'GetDC', W.HDC, W.HWND)
        self.release_dc = bind(user, 'ReleaseDC', C.c_int, W.HWND, W.HDC)
        self.bitmap = bind(gdi, 'CreateCompatibleBitmap', W.HBITMAP, W.HDC, C.c_int, C.c_int)
        self.memory = bind(gdi, 'CreateCompatibleDC', W.HDC, W.HDC)
        self.select = bind(gdi, 'SelectObject', W.HGDIOBJ, W.HDC, W.HGDIOBJ)
        self.drop_dc = bind(gdi, 'DeleteDC', W.BOOL, W.HDC)
        self.drop_obj = bind(gdi, 'DeleteObject', W.BOOL, W.HGDIOBJ)
        self.blit = bind(gdi, 'BitBlt', W.BOOL, W.HDC, C.c_int, C.c_int, C.c_int, C.c_int,
                         W.HDC, C.c_int, C.c_int, W.DWORD)
        self.pixel = bind(gdi, 'GetPixel', W.COLORREF, W.HDC, C.c_int, C.c_int)

    def window(self, pid):
        found = []

        @self.callback
        def visitor(hwnd, _):
            owner = W.DWORD()
            self.pid(hwnd, C.byref(owner))
            if owner.value == pid and self.visible(hwnd):
                cls = C.create_unicode_buffer(80)
                self.cls(hwnd, cls, len(cls))
                if cls.value == 'Domiro.Player.Scene':
                    found.append(hwnd)
            return True

        assert self.enum(visitor, 0)
        return found[0] if found else None

    def sample(self, x, y, points, phase):
        with ExitStack() as cleanup:
            src = checked('GetDC(screen)', self.dc(None))
            cleanup.callback(self.release_dc, None, src)
            target = checked('CreateCompatibleDC(screen)', self.memory(src))
            cleanup.callback(self.drop_dc, target)
            bitmap = checked('CreateCompatibleBitmap(1x1)', self.bitmap(src, 1, 1))
            cleanup.callback(self.drop_obj, bitmap)
            old = self.select(target, bitmap)
            checked('SelectObject(bitmap)', old not in (None, 0, C.c_void_p(-1).value))
            cleanup.callback(self.select, target, old)
            colors = {}
            for key, (px, py) in points.items():
                sx, sy = x + px, y + py
                C.set_last_error(0)  # Some GDI capture drivers return FALSE without setting an error.
                checked(f'BitBlt(CAPTUREBLT), {phase}, {key} at screen ({sx},{sy})',
                        self.blit(target, 0, 0, 1, 1, src, sx, sy, 0x40CC0020))
                value = self.pixel(target, 0, 0)
                if value == 0xffffffff:
                    raise RuntimeError(f'GetPixel unavailable: {phase}, {key} at screen ({sx},{sy})')
                colors[key] = tuple((value >> (8 * i)) & 255 for i in range(3))
            return colors


def project(x, y, width, height, shift=0):
    return round(width / 2 + (x - shift) * height / 4), round(height / 2 - y * height / 4)


def offline(renderer, package, work, width, height, shifted):
    path = package / 'scene.render'
    output = work / (package.name + ('-cut.tga' if shifted else '.tga'))
    if shifted:
        # Original package (the live input) is never edited. Alter only the
        # offline oracle's camera row using the exported named camera fields.
        derived = work / (package.name + '-cut')
        derived.mkdir()
        manifest = json.loads((package / 'app.manifest.json').read_text(encoding='utf-8'))
        camera = next(c for c in manifest['cameras'] if c['id'] == 'shifted')
        records = path.read_text(encoding='ascii').splitlines()
        for record in records:
            if record.startswith('texture '):
                file = record.removeprefix('texture ')
                shutil.copyfile(package / file, derived / file)
        values = [*camera['eye'], *camera['target'], *camera.get('up', [0, 1, 0]),
                  camera['orthoHeight'], camera['near'], camera['far']]
        idx = next(i for i, record in enumerate(records) if record.startswith('camera '))
        records[idx] = 'camera ortho ' + ' '.join(map(str, values))
        path = derived / 'scene.render'
        path.write_text('\n'.join(records) + '\n', encoding='ascii')
    command(renderer, '--gpu', '--scene', path, output, width, height)
    image = output.read_bytes()
    assert len(image) == 18 + width * height * 4
    assert image[2] == 2 and image[16:18] == bytes((32, 0x28))
    assert struct.unpack_from('<HH', image, 12) == (width, height)

    def rgba(x, y):
        b, g, r, a = struct.unpack_from('4B', image, 18 + 4 * (y * width + x))
        return r, g, b, a

    return rgba


def check_lighting(ref, w, h, lights):
    left, right, back = [ref(*project(x, y, w, h)) for x, y in [(-1.1, .1), (1.1, .1), (-1.1, -1.3)]]
    assert left[3] == back[3] == 255 and 127 <= right[3] <= 128, (left, right, back)
    assert ref(*project(0, 1.6, w, h)) == (0, 0, 0, 0)
    assert left[2] == 0 and right[1] >= 130 and right[1] <= 145, (left, right)
    # Linear irradiance plus the independent UV2 texel, then sRGB storage.
    key, fill = 'key' in lights, 'fill' in lights
    assert abs(left[0] - srgb(32 / 255 + (.25 if key else 0))) <= 3, left
    assert abs(left[1] - srgb(.25 if fill else 0)) <= 3, left
    assert abs(right[0] - srgb(linear(128) * (.25 if fill else 0))) <= 4, right
    assert abs(right[2] - srgb(.5 if key else 0)) <= 4, right
    assert back[0] == back[2] == 0 and abs(back[1] - srgb(.5 * (key + fill))) <= 3, back
    return {'left': left, 'right': right, 'rear_depth_witness': back}


def srgb(value):
    return round(255 * (12.92 * value if value <= .0031308 else 1.055 * value ** (1 / 2.4) - .055))


def linear(byte):
    value = byte / 255
    return value / 12.92 if value <= .04045 else ((value + .055) / 1.055) ** 2.4


def live_compare(desktop, player, renderer, work, package):
    run = str(uuid.uuid4())
    pipe = rf'\\.\pipe\domiro-{run}'
    manifest = package / 'app.manifest.json'
    assert not any(field in json.loads(manifest.read_text(encoding='utf-8')) for field in ('behavior', 'nativeFrame'))
    logpath = work / (package.name + '.log')
    with logpath.open('w+b') as log:
        process = subprocess.Popen([str(player), '--manifest', str(manifest), '--run', run, '--endpoint', pipe],
                                   cwd=package, stdout=log, stderr=log)
        try:
            def rpc(method, params=None, startup=False):
                assert process.poll() is None, logpath.read_text(errors='replace')
                try:
                    connection = open(pipe, 'r+b', buffering=0)
                except OSError as error:
                    if startup and (isinstance(error, FileNotFoundError) or getattr(error, 'winerror', None) == 231):
                        return None
                    raise
                with connection:
                    connection.write(json.dumps({'id': 1, 'runId': run, 'method': method, 'params': params or {}}).encode() + b'\n')
                    reply = read_reply(connection, desktop.peek, method)
                    assert 'result' in reply, reply
                    return reply['result']

            status = wait_until(lambda: rpc('runs.status', startup=True), lambda: logpath.read_text(errors='replace'))
            assert status['state'] == 'ready' and status['kind'] == 'desktop', status
            hwnd = wait_until(lambda: desktop.window(process.pid), lambda: 'no live player HWND')
            rect = W.RECT()
            assert desktop.rect(hwnd, C.byref(rect))
            w, h = rect.right, rect.bottom
            x, y = 160, 160
            screen_w, screen_h = desktop.screen_extent
            if x + 2 * w + 12 > screen_w or y + h > screen_h:
                raise RuntimeError(f'capture requires both window positions within the primary display; '
                                   f'client={w}x{h}, primary={screen_w}x{screen_h}')
            # Capture the same desktop points with the window moved aside; do
            # not hide it, which can invalidate a layered window's contents.
            assert desktop.place(hwnd, -1, x + w + 12, y, 0, 0, 0x11)
            points = {name: project(px, py, w, h, shift) for name, px, py, shift in [
                ('left', -1.1, .1, 0), ('right', 1.1, .1, 0), ('rear', -1.1, -1.3, 0),
                ('sky', 0, 1.6, 0), ('left_cut', -1.1, .1, .5), ('right_cut', 1.1, .1, .5),
                ('right_edge', 1.8, .1, 0),
            ]}
            time.sleep(.25)
            background = desktop.sample(x, y, points, 'background')
            assert desktop.place(hwnd, -1, x, y, 0, 0, 0x11)
            origin = W.POINT()
            assert desktop.origin(hwnd, C.byref(origin)) and (origin.x, origin.y) == (x, y)

            def compare(ref, phase):
                expected = {name: ref(*pos) for name, pos in points.items()}
                observed = {}

                def sample():
                    assert process.poll() is None, logpath.read_text(errors='replace')
                    observed.update(desktop.sample(x, y, points, phase))
                    errors = []
                    for name, (*rgb, alpha) in expected.items():
                        # Win32 receives premultiplied sRGB bytes from the straight TGA.
                        for s, bg, seen in zip(rgb, background[name], observed[name]):
                            premul = (s * alpha + 127) // 255
                            estimate = premul + (bg * (255 - alpha) + 127) // 255
                            errors.append(abs(estimate - seen))
                    if max(errors) <= 2:
                        return {'max_channel_error': max(errors), 'offline_rgba': expected, 'desktop_rgb': observed}
                    return None

                return wait_until(sample, lambda: f'composited pixels differ: expected {expected}, desktop {observed}, background {background}')

            before = offline(renderer, package, work, w, h, False)
            cut = offline(renderer, package, work, w, h, True)
            assert before(*points['right_edge'])[3] in (127, 128) and cut(*points['right_edge'])[3] == 0
            evidence = {'extent': [w, h], 'screen_origin': [x, y], 'client_points': points,
                        'background_rgb': background, 'before': compare(before, 'before camera action')}
            action = rpc('actions.call', {'name': 'shift', 'arguments': {}})
            evidence['after'] = compare(cut, 'after camera action')
            evidence['execution_id'] = action['executionId']
            rpc('runs.stop')
            assert process.wait(timeout=8) == 0, logpath.read_text(errors='replace')
            return evidence, before
        finally:
            if process.poll() is None:
                hwnd = desktop.window(process.pid)
                if hwnd:
                    desktop.post(hwnd, 0x0010, 0, 0)
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=3)


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('--cli', type=Path, default=ROOT / 'dist/domiro.exe')
    args.add_argument('--renderer', type=Path, default=ROOT / 'dist/native/Release/domiro-render.exe')
    args = args.parse_args()
    cli, renderer = args.cli.resolve(strict=True), args.renderer.resolve(strict=True)
    device = dict(row.split('=', 1) for row in command(renderer, '--gpu-info').splitlines())
    assert device['backend'] in ('vulkan', 'opengl') and device['known_software'] == 'no', device
    key = {'id': 'key', 'type': 'directional', 'direction': [0, 0, 1], 'intensity': .5}
    fill = {'id': 'fill', 'type': 'directional', 'direction': [1, 0, 0], 'intensity': .5}
    with tempfile.TemporaryDirectory(prefix='domiro-rendered-frame-') as tmp:
        work = Path(tmp)
        packages = {name: make_package(cli, work, name, lights) for name, lights in
                    [('two', [key, fill]), ('baked', []), ('key', [key]), ('fill', [fill])]}
        desktop = Desktop()
        evidence = {'device': device, 'source_deleted': True}
        for name, lights in [('two', {'key', 'fill'}), ('baked', set())]:
            package = packages[name]
            info, ref = live_compare(desktop, package / 'domiro-player.exe', renderer, work, package)
            info['oracle_checks'] = check_lighting(ref, *info['extent'], lights)
            evidence[name] = info
        w, h = evidence['two']['extent']
        for light in ('key', 'fill'):
            ref = offline(renderer, packages[light], work, w, h, False)
            evidence[light + '_offline'] = check_lighting(ref, w, h, {light})
        print(json.dumps(evidence, indent=2))


if __name__ == '__main__':
    main()
