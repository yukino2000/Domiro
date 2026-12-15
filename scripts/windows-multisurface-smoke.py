# SPDX-License-Identifier: MIT
"""Private Win32 desktop smoke: python scripts/windows-multisurface-smoke.py <domiro-player.exe>."""
import ctypes as c
from ctypes import wintypes as w
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import uuid


def until(check, detail):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(.05)
    raise AssertionError(detail)


def fixture(folder):
    (folder / 'scene.tri').write_text('DOMIRO_TRIANGLES 1\n-1 -1 0 1 -1 0 1 1 0\n-1 -1 0 1 1 0 -1 1 0\n')
    surfaces = [
        {'id': name, 'viewport': viewport, 'layer': 'regular',
         'extent': {'mode': 'fixed', 'unit': 'dip', 'width': width, 'height': height}}
        for name, viewport, width, height in [('main', 'primary', 320, 240), ('aux', 'detail', 250, 190)]
    ]
    actions = {
        'zoom': {'op': 'camera.activate', 'viewport': 'detail', 'camera': 'tight'},
        'zoom-main': {'op': 'camera.activate', 'viewport': 'primary', 'camera': 'tight'},
        'hide-aux': {'op': 'surface.hide', 'surface': 'aux'},
        'show-aux': {'op': 'surface.show', 'surface': 'aux'},
        'hide-main': {'op': 'surface.hide', 'surface': 'main'},
        'show-main': {'op': 'surface.show', 'surface': 'main'},
    }
    manifest = {
        'format': 'domiro.app/1', 'projectId': 'windows-multisurface-smoke', 'scene': 'scene.tri',
        'display': {'surfaces': surfaces},
        'cameras': [{'id': name, 'projection': 'orthographic', 'eye': [0, 0, 5], 'target': [0, 0, 0],
                     'orthoHeight': height} for name, height in [('normal', 4), ('wide', 9), ('tight', 2.1)]],
        'viewports': [{'id': 'primary', 'camera': 'normal'}, {'id': 'detail', 'camera': 'wide'}],
        'tools': [{'name': name, 'description': '', 'inputSchema': {'type': 'object', 'additionalProperties': False},
                   'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': name}}}
                  for name in actions],
        'presentation': {'bindings': [dict(action=name, marker=name, **binding) for name, binding in actions.items()]},
    }
    # Both plans own only the secondary camera. If the background plan survives
    # preemption, its delayed marker restores wide and visibly undoes the zoom.
    channel = {'target': 'detail', 'name': 'camera'}
    zoom = manifest['tools'][0]
    assert zoom['name'] == 'zoom'
    zoom['plan']['channels'] = [channel]
    manifest['tools'].append({'name': 'idle-camera', 'description': 'Delayed wide camera',
        'inputSchema': zoom['inputSchema'], 'plan': {'lane': 'background', 'channels': [channel],
        'root': {'op': 'sequence', 'children': [{'op': 'wait', 'durationMs': 1200},
                                                {'op': 'emit', 'marker': 'restore'}]}}})
    manifest['presentation']['bindings'].append({'action': 'idle-camera', 'marker': 'restore',
        'op': 'camera.activate', 'viewport': 'detail', 'camera': 'wide'})
    grant = {'offset': 0, 'count': 2}
    manifest['interaction'] = {
        'grabs': [{'instance': 'square', 'mesh': 'square', 'face': 'front',
                   'mode': 'static', 'ranges': [grant], 'moveRanges': [grant]}],
        'rigs': [],
    }
    path = folder / 'app.manifest.json'
    path.write_text(json.dumps(manifest), encoding='utf-8')
    return path


def smoke(binary, folder, stop_via_close):
    user, gdi = c.windll.user32, c.windll.gdi32
    user.SetProcessDpiAwarenessContext.argtypes = [c.c_void_p]
    user.SetProcessDpiAwarenessContext(c.c_void_p(-4))
    user.GetClientRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
    user.GetWindowRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
    user.GetDC.argtypes, user.GetDC.restype = [w.HWND], w.HDC
    user.ReleaseDC.argtypes = [w.HWND, w.HDC]
    user.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
    user.SetWindowPos.argtypes = [w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT]
    user.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
    user.GetWindowTextW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
    user.IsWindow.argtypes = [w.HWND]
    user.IsWindowVisible.argtypes = [w.HWND]
    user.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
    user.SendMessageTimeoutW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM, w.UINT, w.UINT,
                                         c.POINTER(c.c_size_t)]
    user.SendMessageTimeoutW.restype = c.c_ssize_t
    gdi.GetPixel.argtypes, gdi.GetPixel.restype = [w.HDC, c.c_int, c.c_int], w.COLORREF
    visit_type = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    user.EnumWindows.argtypes = [visit_type, w.LPARAM]
    kernel = c.WinDLL('kernel32', use_last_error=True)
    kernel.WaitNamedPipeW.argtypes = [w.LPCWSTR, w.DWORD]
    kernel.WaitNamedPipeW.restype = w.BOOL
    run = str(uuid.uuid4())
    pipe = rf'\\.\pipe\domiro-{run}'
    manifest = fixture(folder)
    with (folder / 'player.log').open('w+b') as log:
        process = subprocess.Popen([binary, '--manifest', manifest, '--run', run, '--endpoint', pipe], stdout=log, stderr=log)
        class GuiThreadInfo(c.Structure):
            _fields_ = [('cbSize', w.DWORD), ('flags', w.DWORD),
                        *[(name, w.HWND) for name in ('active', 'focus', 'capture', 'menu', 'move', 'caret')],
                        ('caret_rect', w.RECT)]

        user.GetGUIThreadInfo.argtypes = [w.DWORD, c.POINTER(GuiThreadInfo)]
        try:
            def rpc(method, params=None, startup=False):
                assert process.poll() is None, (folder / 'player.log').read_text(errors='replace')
                def connect():
                    if not kernel.WaitNamedPipeW(pipe, 40):
                        error = c.get_last_error()
                        if error in (2, 121, 231):
                            return None
                        raise c.WinError(error)
                    try:
                        return open(pipe, 'r+b', buffering=0)
                    except OSError as error:
                        if error.errno in (2, 22):
                            return None
                        raise
                connection = connect() if startup else until(connect, f'Run pipe unavailable: {method}')
                if connection is None:
                    return None
                with connection:
                    request = {'id': 1, 'method': method, 'runId': run, 'params': params or {}}
                    connection.write(json.dumps(request).encode() + b'\n')
                    reply = json.loads(connection.readline())
                    assert 'result' in reply, reply
                    return reply['result']

            def windows():
                found = {}

                @visit_type
                def visit(hwnd, _):
                    pid = w.DWORD()
                    user.GetWindowThreadProcessId(hwnd, c.byref(pid))
                    if pid.value == process.pid:
                        cls, title = c.create_unicode_buffer(128), c.create_unicode_buffer(128)
                        user.GetClassNameW(hwnd, cls, len(cls))
                        user.GetWindowTextW(hwnd, title, len(title))
                        if cls.value == 'Domiro.Player.Scene':
                            found[title.value] = hwnd
                    return True

                assert user.EnumWindows(visit, 0)
                return found

            live = until(lambda: rpc('runs.status', startup=True), 'Run pipe did not become ready')
            assert live['state'] == 'ready' and live['kind'] == 'desktop' and live['runId'] == run, live
            surface_windows = windows()
            assert set(surface_windows) == {'Domiro', 'Domiro - aux'}, surface_windows
            main, aux = surface_windows['Domiro'], surface_windows['Domiro - aux']

            def size(hwnd):
                box = w.RECT()
                assert user.GetClientRect(hwnd, c.byref(box))
                return box.right, box.bottom

            assert all(user.IsWindowVisible(h) for h in (main, aux))
            assert size(main) != size(aux)
            assert live['surfaces'] == [dict(id=name, layer='window', width=size(hwnd)[0], height=size(hwnd)[1])
                                        for name, hwnd in [('main', main), ('aux', aux)]], live
            # Keep the HWNDs uncovered and separate; GDI samples the presented client, not a render file.
            assert user.SetWindowPos(main, -1, 20, 80, 0, 0, 0x0011)
            assert user.SetWindowPos(aux, -1, size(main)[0] + 110, 80, 0, 0, 0x0011)

            def pixels(hwnd):
                width, height = size(hwnd)
                dc = user.GetDC(hwnd)
                assert dc
                try:
                    return tuple(gdi.GetPixel(dc, width * x // 16, height * y // 16)
                                 for y in range(1, 16) for x in range(1, 16))
                finally:
                    user.ReleaseDC(hwnd, dc)

            def valid_pixels(hwnd):
                values = pixels(hwnd)
                return values if len(set(values)) > 1 and 0xFFFFFFFF not in values else None

            primary = until(lambda: valid_pixels(main), 'primary has no presented geometry')
            detail = until(lambda: valid_pixels(aux), 'secondary has no presented geometry')
            assert primary != detail

            def sample(hwnd, x, y):
                dc = user.GetDC(hwnd)
                assert dc
                try:
                    return gdi.GetPixel(dc, x, y)
                finally:
                    user.ReleaseDC(hwnd, dc)

            def point(offset):
                width, height = size(main)
                return round(width / 2 + height * offset), height // 2

            def describe(id_, hwnd):
                width, height = size(hwnd)
                return dict(id=id_, layer='window', width=width, height=height)

            # True HWND client resize, not a renderer override or synthetic WM_SIZE.
            old_size = size(main)
            outer = w.RECT()
            assert user.GetWindowRect(main, c.byref(outer))
            assert user.SetWindowPos(main, None, 0, 0, outer.right - outer.left + 60,
                                     outer.bottom - outer.top + 60, 0x0016)
            resized = tuple(dim + 60 for dim in old_size)
            until(lambda: size(main) == resized, 'native client was not resized')
            actual = [describe('main', main), describe('aux', aux)]
            until(lambda: rpc('runs.status')['surfaces'] == actual, 'Run surface size remained stale after resize')
            near, far = point(.20), point(.30)
            assert near[0] > old_size[0] / 2 + old_size[1] / 4  # Outside the old rendered square.
            bg = sample(main, 2, 2)
            assert bg != 0xffffffff and sample(main, *near) not in (bg, 0xffffffff)
            assert sample(main, *far) == bg
            assert actual[1] == live['surfaces'][1] and pixels(aux) == detail
            primary = pixels(main)

            def fire(name):
                return rpc('actions.call', {'name': name, 'arguments': {}})

            old = fire('idle-camera')
            assert old['state'] == 'running'
            new = fire('zoom')
            until(lambda: (p := valid_pixels(aux)) and p != detail, 'secondary camera did not update')
            assert pixels(main) == primary, 'secondary camera also changed primary'
            def state(execution):
                return rpc('actions.status', {'executionId': execution['executionId']})

            retired = state(old)
            assert retired['state'] == 'cancelled' and retired['cancellation'] == 'interrupted', retired
            until(lambda: state(new)['state'] == 'succeeded', 'foreground camera did not complete')
            tight = pixels(aux)
            until(lambda: rpc('runs.status')['uptimeMs'] > retired['acceptedAtMs'] + 1200 + 150,
                  'Run clock did not pass superseded camera deadline')
            assert pixels(aux) == tight and pixels(main) == primary
            journal = rpc('runs.watch', {'after': 0})['events']
            markers = [(event['executionId'], event['marker']) for event in journal if event['type'] == 'execution.marker']
            assert markers == [(new['executionId'], 'zoom')], markers
            fire('hide-aux')
            until(lambda: not user.IsWindowVisible(aux), 'target secondary did not hide')
            assert user.IsWindowVisible(main)
            fire('show-aux')
            until(lambda: user.IsWindowVisible(aux), 'target secondary did not show')
            assert windows() == surface_windows
            assert user.PostMessageW(aux, 0x0010, 0, 0)  # WM_CLOSE as the title-bar close would.
            until(lambda: not user.IsWindowVisible(aux), 'secondary close did not hide')
            assert user.IsWindow(aux) and user.IsWindowVisible(main) and rpc('runs.status')['state'] == 'ready'
            fire('show-aux')
            until(lambda: user.IsWindowVisible(aux), 'closed secondary did not reopen')
            fire('hide-main')
            until(lambda: not user.IsWindowVisible(main), 'target primary did not hide')
            assert user.IsWindowVisible(aux)
            fire('show-main')
            until(lambda: user.IsWindowVisible(main), 'target primary did not show')
            assert windows() == surface_windows
            def capture_owner():
                info = GuiThreadInfo(cbSize=c.sizeof(GuiThreadInfo))
                assert user.GetGUIThreadInfo(user.GetWindowThreadProcessId(main, None), c.byref(info))
                return info.capture

            def send_pointer(hwnd, message, at, mask=0):
                x, y = at
                assert user.PostMessageW(hwnd, message, mask, x | (y << 16))

            # The resized renderer says this pixel is background. Targeted
            # HWND messages (no global input) must respect that projection.
            x, y = far
            assert user.SendMessageTimeoutW(main, 0x0201, 1, x | (y << 16), 0x0002, 2000, None)
            assert not capture_owner(), 'background unexpectedly hit the resized view'
            fire('zoom-main')
            until(lambda: sample(main, *far) not in (bg, 0xffffffff), 'resized camera did not cover probe pixel')
            send_pointer(main, 0x0201, far, 1)
            until(lambda: capture_owner() == main, 'rendered probe did not hit the resized projection')
            send_pointer(main, 0x0202, far)
            until(lambda: not capture_owner(), 'projected grip did not release')
            assert rpc('runs.status')['surfaces'] == actual

            def press(hwnd):
                width, height = size(hwnd)
                assert user.PostMessageW(hwnd, 0x0201, 1, (width // 2) | (height // 2 << 16))

            press(main)
            until(lambda: capture_owner() == main, 'primary did not acquire native capture')
            press(aux)
            assert user.PostMessageW(aux, 0x001F, 0, 0)  # WM_CANCELMODE on a non-owner
            fire('hide-aux')
            until(lambda: not user.IsWindowVisible(aux), 'non-owner did not hide')
            assert capture_owner() == main, 'unrelated surface canceled or stole native capture'
            fire('hide-main')
            until(lambda: not user.IsWindowVisible(main) and not capture_owner(), 'owner hide left capture active')
            fire('show-aux')
            until(lambda: user.IsWindowVisible(aux), 'secondary did not reappear')
            press(aux)
            until(lambda: capture_owner() == aux, 'secondary could not acquire released capture')
            assert user.PostMessageW(aux, 0x0202, 0, 0)
            until(lambda: not capture_owner(), 'owner button up left capture active')
            fire('show-main')
            until(lambda: user.IsWindowVisible(main), 'primary did not reappear')
            if stop_via_close:
                assert user.PostMessageW(main, 0x0010, 0, 0)
            else:
                assert rpc('runs.stop')['state'] == 'stopping'
            assert process.wait(timeout=8) == 0, (folder / 'player.log').read_text(errors='replace')
            assert not user.IsWindow(main) and not user.IsWindow(aux)
            print(json.dumps({'surfaceSizes': live['surfaces'], 'afterNativeResize': actual,
                              'resizedPaintAndCameraGripAgree': True, 'independentCameraAndVisibility': True,
                              'noCameraRestoreAfterPreemption': True,
                              'secondaryCloseRetainedHwnd': True, 'exclusiveCapture': True,
                              'shutdown': 'primary WM_CLOSE' if stop_via_close else 'runs.stop',
                              'destroyedBoth': True}))
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=8)


def isolated(binary):
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location('private_desktop', Path(__file__).with_name('windows-overlay-routing-smoke.py'))
    win = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(win)
    name = 'DomiroSizeSmoke-' + uuid.uuid4().hex
    original = win.open_input_desktop(0, False, 0x0100)
    win.check(original)
    desktop = win.create_desktop(name, None, None, 0, 0x01ff, None)
    process = win.ProcessInfo()
    try:
        win.check(desktop)
        win.check(win.switch_desktop(desktop))
        startup = win.Startup(cb=c.sizeof(win.Startup), desktop='WinSta0\\' + name)
        params = c.create_unicode_buffer(subprocess.list2cmdline([sys.executable, str(Path(__file__).resolve()),
                                                                  '--private-driver', str(binary)]))
        win.check(win.create_process(None, params, None, None, False, 0, None, None, c.byref(startup), c.byref(process)))
        assert win.wait_process(process.process, 60000) == 0, 'private desktop test timed out'
        code = w.DWORD()
        win.check(win.exit_code(process.process, c.byref(code)))
        return code.value
    finally:
        win.switch_desktop(original)
        if process.process:
            if win.wait_process(process.process, 0) != 0:
                win.terminate(process.process, 1)
                win.wait_process(process.process, 2000)
            win.close_handle(process.process)
            win.close_handle(process.thread)
        if desktop:
            win.close_desktop(desktop)
        win.close_desktop(original)


if __name__ == '__main__':
    if sys.platform != 'win32':
        raise SystemExit(__doc__)
    if len(sys.argv) == 3 and sys.argv[1] == '--private-driver':
        with tempfile.TemporaryDirectory(prefix='domiro-multi-') as directory:
            for close in (False, True):
                folder = Path(directory) / ('close' if close else 'rpc')
                folder.mkdir()
                smoke(Path(sys.argv[2]).resolve(strict=True), folder, close)
    elif len(sys.argv) == 2:
        raise SystemExit(isolated(Path(sys.argv[1]).resolve(strict=True)))
    else:
        raise SystemExit(__doc__)
