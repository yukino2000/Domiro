# SPDX-License-Identifier: MIT
"""Run: python scripts/windows-overlay-routing-smoke.py path/to/domiro-player.exe.
For the authored pet, append --whale path/to/whale-girl-pet/app.manifest.json.
Pass --mask for offscreen WGL pixels and native HWND messages on an inactive desktop.
Pass --scheduling to add looping material animation, GPU/GUI overlap and repeat export checks.

The other modes temporarily switch to a private desktop and restore the original.
"""
import ctypes as c
from ctypes import wintypes as w
import json
import msvcrt
import os
import subprocess
import sys
import struct
import tempfile
import time
import uuid
from pathlib import Path

u, k, g = (c.WinDLL(name, use_last_error=True) for name in ('user32', 'kernel32', 'gdi32'))
WNDPROC = c.WINFUNCTYPE(c.c_ssize_t, w.HWND, w.UINT, w.WPARAM, w.LPARAM)


def bind(lib, name, result, *args):
    f = getattr(lib, name)
    f.restype, f.argtypes = result, args
    return f


class WndClass(c.Structure):
    _fields_ = [('style', w.UINT), ('proc', WNDPROC), ('extra', c.c_int), ('win_extra', c.c_int),
                ('instance', w.HINSTANCE), ('icon', w.HICON), ('cursor', w.HANDLE), ('brush', w.HBRUSH),
                ('menu', w.LPCWSTR), ('name', w.LPCWSTR)]


class Startup(c.Structure):
    _fields_ = [('cb', w.DWORD), ('reserved', w.LPWSTR), ('desktop', w.LPWSTR), ('title', w.LPWSTR),
                *[(name, w.DWORD) for name in ('x', 'y', 'xs', 'ys', 'xc', 'yc', 'fill', 'flags')],
                ('show', w.WORD), ('reserved2size', w.WORD), ('reserved2', c.c_void_p),
                ('stdin', w.HANDLE), ('stdout', w.HANDLE), ('stderr', w.HANDLE)]


class ProcessInfo(c.Structure):
    _fields_ = [('process', w.HANDLE), ('thread', w.HANDLE), ('pid', w.DWORD), ('tid', w.DWORD)]


class GuiInfo(c.Structure):
    _fields_ = [('size', w.DWORD), ('flags', w.DWORD),
                *[(name, w.HWND) for name in ('active', 'focus', 'capture', 'menu', 'move', 'caret')], ('rect', w.RECT)]


class BitmapInfo(c.Structure):
    _fields_ = [('size', w.DWORD), ('width', w.LONG), ('height', w.LONG), ('planes', w.WORD),
                ('bits', w.WORD), ('compression', w.DWORD), ('image_size', w.DWORD),
                ('xppm', w.LONG), ('yppm', w.LONG), ('colors', w.DWORD), ('important', w.DWORD)]


create_desktop = bind(u, 'CreateDesktopW', w.HANDLE, w.LPCWSTR, w.LPCWSTR, c.c_void_p, w.DWORD, w.DWORD, c.c_void_p)
open_desktop = bind(u, 'OpenDesktopW', w.HANDLE, w.LPCWSTR, w.DWORD, w.BOOL, w.DWORD)
switch_desktop = bind(u, 'SwitchDesktop', w.BOOL, w.HANDLE)
close_desktop = bind(u, 'CloseDesktop', w.BOOL, w.HANDLE)
open_input_desktop = bind(u, 'OpenInputDesktop', w.HANDLE, w.DWORD, w.BOOL, w.DWORD)
get_desktop_name = bind(u, 'GetUserObjectInformationW', w.BOOL, w.HANDLE, c.c_int, c.c_void_p, w.DWORD, c.POINTER(w.DWORD))
create_process = bind(k, 'CreateProcessW', w.BOOL, w.LPCWSTR, w.LPWSTR, c.c_void_p, c.c_void_p, w.BOOL, w.DWORD,
                      c.c_void_p, w.LPCWSTR, c.POINTER(Startup), c.POINTER(ProcessInfo))
close_handle = bind(k, 'CloseHandle', w.BOOL, w.HANDLE)
wait_process = bind(k, 'WaitForSingleObject', w.DWORD, w.HANDLE, w.DWORD)
terminate = bind(k, 'TerminateProcess', w.BOOL, w.HANDLE, w.UINT)
exit_code = bind(k, 'GetExitCodeProcess', w.BOOL, w.HANDLE, c.POINTER(w.DWORD))
get_module = bind(k, 'GetModuleHandleW', w.HMODULE, w.LPCWSTR)
register_class = bind(u, 'RegisterClassW', w.ATOM, c.POINTER(WndClass))
create_window = bind(u, 'CreateWindowExW', w.HWND, w.DWORD, w.LPCWSTR, w.LPCWSTR, w.DWORD, c.c_int, c.c_int,
                     c.c_int, c.c_int, w.HWND, w.HMENU, w.HINSTANCE, c.c_void_p)
def_proc = bind(u, 'DefWindowProcW', c.c_ssize_t, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
call_proc = bind(u, 'CallWindowProcW', c.c_ssize_t, c.c_void_p, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
subclass = bind(u, 'SetWindowLongPtrW', c.c_void_p, w.HWND, c.c_int, c.c_void_p)
get_message = bind(u, 'GetMessageW', c.c_int, c.POINTER(w.MSG), w.HWND, w.UINT, w.UINT)
translate = bind(u, 'TranslateMessage', w.BOOL, c.POINTER(w.MSG))
dispatch = bind(u, 'DispatchMessageW', c.c_ssize_t, c.POINTER(w.MSG))
post_quit = bind(u, 'PostQuitMessage', None, c.c_int)
get_info = bind(u, 'GetGUIThreadInfo', w.BOOL, w.DWORD, c.POINTER(GuiInfo))
window_thread = bind(u, 'GetWindowThreadProcessId', w.DWORD, w.HWND, c.POINTER(w.DWORD))
window_rect = bind(u, 'GetWindowRect', w.BOOL, w.HWND, c.POINTER(w.RECT))
is_visible = bind(u, 'IsWindowVisible', w.BOOL, w.HWND)
foreground = bind(u, 'GetForegroundWindow', w.HWND)
window_at = bind(u, 'WindowFromPoint', w.HWND, w.POINT)
metrics = bind(u, 'GetSystemMetrics', c.c_int, c.c_int)
dpi_awareness = bind(u, 'SetProcessDpiAwarenessContext', w.BOOL, c.c_void_p)
set_cursor = bind(u, 'SetCursorPos', w.BOOL, c.c_int, c.c_int)
mouse = bind(u, 'mouse_event', None, w.DWORD, w.DWORD, w.DWORD, w.DWORD, c.c_size_t)
post_message = bind(u, 'PostMessageW', w.BOOL, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
send_message_timeout = bind(u, 'SendMessageTimeoutW', c.c_ssize_t, w.HWND, w.UINT, w.WPARAM, w.LPARAM,
                            w.UINT, w.UINT, c.POINTER(c.c_size_t))
performance_counter = bind(k, 'QueryPerformanceCounter', w.BOOL, c.POINTER(c.c_longlong))
get_window_long = bind(u, 'GetWindowLongPtrW', c.c_ssize_t, w.HWND, c.c_int)
get_dc = bind(u, 'GetDC', w.HDC, w.HWND)
release_dc = bind(u, 'ReleaseDC', c.c_int, w.HWND, w.HDC)
get_pixel = bind(g, 'GetPixel', w.COLORREF, w.HDC, c.c_int, c.c_int)
compatible_dc = bind(g, 'CreateCompatibleDC', w.HDC, w.HDC)
create_dib = bind(g, 'CreateDIBSection', w.HBITMAP, w.HDC, c.POINTER(BitmapInfo), w.UINT,
                  c.POINTER(c.c_void_p), w.HANDLE, w.DWORD)
select_object = bind(g, 'SelectObject', w.HANDLE, w.HDC, w.HANDLE)
bitblt = bind(g, 'BitBlt', w.BOOL, w.HDC, c.c_int, c.c_int, c.c_int, c.c_int,
              w.HDC, c.c_int, c.c_int, w.DWORD)
flush_gdi = bind(g, 'GdiFlush', w.BOOL)
delete_dc = bind(g, 'DeleteDC', w.BOOL, w.HDC)
delete_object = bind(g, 'DeleteObject', w.BOOL, w.HANDLE)
get_class = bind(u, 'GetClassNameW', c.c_int, w.HWND, w.LPWSTR, c.c_int)
ENUM = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
enum_windows = bind(u, 'EnumDesktopWindows', w.BOOL, w.HANDLE, ENUM, w.LPARAM)


def check(ok):
    if not ok:
        raise c.WinError(c.get_last_error())


def wait(test, message):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        value = test()
        if value:
            return value
        time.sleep(.035)
    raise AssertionError(message)


def confirm_desktop(name):
    current = open_input_desktop(0, False, 1)
    check(current)
    try:
        title = c.create_unicode_buffer(128)
        check(get_desktop_name(current, 2, title, c.sizeof(title), None))
        assert title.value == name, 'refusing to synthesize input outside test desktop'
    finally:
        close_desktop(current)


def move_real(name, point):
    confirm_desktop(name)
    check(set_cursor(*point))


def send_real(name, flag):
    confirm_desktop(name)
    mouse(flag, 0, 0, 0, 0)


def rpc(pipe, run, method, params=None):
    try:
        f = open(pipe, 'r+b', buffering=0)
    except OSError:
        if method == 'runs.status':
            return None
        raise
    with f:
        f.write(json.dumps({'id': 1, 'method': method, 'runId': run, 'params': params or {}}).encode() + b'\n')
        return json.loads(f.readline())['result']


def native_capture(hwnd):
    state = GuiInfo(size=c.sizeof(GuiInfo))
    check(get_info(window_thread(hwnd, None), c.byref(state)))
    return state.capture

def owned_windows(desktop, pid):
    found = {}
    @ENUM
    def visit(hwnd, _):
        owner = w.DWORD()
        window_thread(hwnd, c.byref(owner))
        if owner.value == pid:
            name = c.create_unicode_buffer(128)
            get_class(hwnd, name, len(name))
            found[name.value] = hwnd
        return True
    check(enum_windows(desktop, visit, 0))
    return found


def input_desktop_windows(pid):
    desktop = open_input_desktop(0, False, 0x0101)
    check(desktop)
    try:
        return owned_windows(desktop, pid)
    finally:
        close_desktop(desktop)



def background(log):
    # Independent process: one real native button under the whole test overlay.
    instance = get_module(None)
    @WNDPROC
    def proc(hwnd, msg, wp, lp):
        if msg == 2:
            post_quit(0)
            return 0
        return def_proc(hwnd, msg, wp, lp)
    cls = WndClass(proc=proc, instance=instance, brush=6, name='Domiro.OverlaySmoke.Background')
    check(register_class(c.byref(cls)))
    top = create_window(0, cls.name, 'Domiro overlay test backing', 0x90000000, 0, 0, 560, 400, None, None, instance, None)
    check(top)
    child = create_window(0, 'BUTTON', 'Independent input backing', 0x50000000, 0, 0, 560, 400, top, None, instance, None)
    check(child)
    old_proc = None
    @WNDPROC
    def button_proc(hwnd, msg, wp, lp):
        if msg == 0x0201:
            with log.open('a') as out:
                out.write(f'{lp & 65535},{(lp >> 16) & 65535}\n')
        return call_proc(old_proc, hwnd, msg, wp, lp)
    old_proc = subclass(child, -4, c.cast(button_proc, c.c_void_p))
    check(old_proc)
    log.write_text('ready\n')
    msg = w.MSG()
    while get_message(c.byref(msg), None, 0, 0) > 0:
        translate(c.byref(msg))
        dispatch(c.byref(msg))


def fixture(folder, grants):
    folder.mkdir()
    tris, material = [], []
    def quad(left, top, right, bottom, z, mat):
        points = [(left, bottom, z), (right, bottom, z), (right, top, z), (left, top, z)]
        for tri in ((0, 1, 2), (0, 2, 3)):
            corners = [points[i] for i in tri]
            tris.append(' '.join(str(v) for point in corners for v in point))
            material.append(f'triangle {mat} ' + ' '.join(' '.join(map(str, p)) + ' 0 0 1 0 0 0 0' for p in corners))
    quad(-2.4, 1.3, -.5, .1, 0, 0)  # left: granted opaque
    quad(.5, 1.3, 2.4, .1, 0, 1)    # right: opaque without a grant
    quad(-2.4, -.35, -.5, -1.3, 0, 2)  # rendered low-alpha shadow/halo
    quad(-.95, .65, -.65, .35, .5, 1)  # ungranted foreground on granted geometry
    (folder / 'scene.tri').write_text('DOMIRO_TRIANGLES 1\n' + '\n'.join(tris) + '\n')
    (folder / 'scene.render').write_text('DOMIRO_SCENE 1\n' + '\n'.join([
        'camera ortho 0 0 5 0 0 0 0 1 0 4 .1 100', 'light 0 0 -1 1 1 1 1',
        'material opaque 1 .2 .2 1 -1 -1', 'material opaque .2 1 .2 1 -1 -1',
        'material blend .15 .15 .15 .32 -1 -1', *material]) + '\n')
    manifest = {'format': 'domiro.app/1', 'projectId': 'overlay-smoke', 'scene': 'scene.tri', 'renderScene': 'scene.render', 'tools': [],
                'display': {'surfaces': [{'id': 'overlay', 'viewport': 'screen', 'layer': 'overlay',
                            'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 360, 'height': 240}}]}}
    manifest['tools'] = [
        {'name': name, 'description': '', 'inputSchema': {'type': 'object', 'additionalProperties': False},
         'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': name}}}
        for name in ('hide', 'show')
    ]
    manifest['presentation'] = {'bindings': [
        {'action': name, 'marker': name, 'op': 'surface.' + name, 'surface': 'overlay'} for name in ('hide', 'show')
    ]}
    if grants:
        ranges = [{'offset': 0, 'count': 2}, {'offset': 4, 'count': 2}]
        manifest['interaction'] = {'grabs': [{'instance': 'pet', 'mesh': 'pet', 'face': 'front',
                                             'mode': 'static', 'ranges': ranges, 'moveRanges': ranges}], 'rigs': []}
    path = folder / 'app.manifest.json'
    path.write_text(json.dumps(manifest))
    return path


def mask_fixture(folder, scheduling=False):
    folder.mkdir()
    tris, rows = [], []

    def quad(left, top, right, bottom, z_left, z_right, slot):
        # x/y are defined on the z=1 camera plane; varying the physical z
        # makes both texture coordinates and depth genuinely perspective.
        points = []
        for x, y, z, uv in ((left, bottom, z_left, (0, 0)), (right, bottom, z_right, (1, 0)),
                             (right, top, z_right, (1, 1)), (left, top, z_left, (0, 1))):
            scale = (5-z) / 4
            points.append(((x*scale, y*scale, z), uv))
        for indices in ((0, 1, 2), (0, 2, 3)):
            corners = [points[i] for i in indices]
            tris.append(' '.join(str(v) for p, uv in corners for v in p))
            rows.append(f'triangle {slot} ' + ' '.join(' '.join(map(str, (*p, 0, 0, 1, *uv, 0, 0)))
                                                       for p, uv in corners))

    quad(-1.2, .65, 1.2, .20, 0, 0, 0)  # Granted green rear behind both hole and opaque front.
    quad(-1.2, .18, 1.2, -.20, 0, 0, 1)  # Opaque blue rear without a grant.
    quad(-1.2, .65, 1.2, -.65, 1, .25, 2)  # Ungranted texture cutout.
    # The left half alternates 0 and 255, which must mip down below cutoff;
    # without mips some of the visible rear pixels would instead be red.
    size = 1024
    header = struct.pack('<BBBHHBHHHHBB', 0, 0, 2, 0, 0, 0, 0, 0, size, 2, 32, 0x28)
    row = b''.join(bytes((255, 255, 255, 255 if x >= size//2 or x % 2 else 0)) for x in range(size))
    (folder / 'cutout.tga').write_bytes(header + row * 2)
    (folder / 'scene.tri').write_text('DOMIRO_TRIANGLES 1\n' + '\n'.join(tris) + '\n')
    (folder / 'scene.render').write_text('\n'.join([
        'DOMIRO_SCENE 6', 'camera perspective 0 0 5 0 0 0 0 1 0 45 .1 100', 'texture cutout.tga',
        'material opaque 0 1 0 1 -1 -1 frag 1 baseColor',
        f'material {"blend" if scheduling else "opaque"} 0 0 1 1 -1 -1 frag 1 baseColor',
        'material mask 1 0 0 .5 0 -1 frag 1 baseColor BASE_SAMPLER clampToEdge clampToEdge nearestMipmapNearest nearest MASK .5',
        *rows, '']))
    ranges = [{'offset': 0, 'count': 2}]
    manifest = {
        'format': 'domiro.app/1', 'projectId': 'mask-overlay-smoke', 'scene': 'scene.tri',
        'renderScene': 'scene.render', 'materialMask': True, 'tools': [],
        'display': {'surfaces': [{'id': 'overlay', 'viewport': 'screen', 'layer': 'overlay',
                                  'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 360, 'height': 240}}]},
        'interaction': {'grabs': [{'instance': 'rear', 'mesh': 'rear', 'face': 'front',
                                   'mode': 'static', 'ranges': ranges, 'moveRanges': ranges}], 'rigs': []},
    }
    manifest['events'] = [
        {'type': f'rear.{phase}', 'description': '', 'scope': 'current-user', 'visibility': 'public', 'payload': {},
         'payloadSchema': {'type': 'object', 'properties': {}, 'required': [], 'additionalProperties': False},
         'publisher': {'grab': {'instance': 'rear', 'phase': phase}}}
        for phase in ('pressed', 'released', 'cancelled')
    ]
    if scheduling:
        manifest['tools'] = [
            {'name': 'pulse', 'description': '', 'inputSchema': {'type': 'object', 'additionalProperties': False},
             'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': 'pulse'}}}
        ]
        manifest['presentation'] = {'bindings': [
            {'action': 'pulse', 'marker': 'pulse', 'op': 'property.play', 'clip': 'pulse', 'loop': True}
        ]}
        manifest['propertyClips'] = [
            {'id': 'pulse', 'duration': .4, 'tracks': [
                {'target': {'kind': 'material.opacity', 'id': 'background', 'slot': 1},
                 'keys': [{'time': 0, 'value': 1}, {'time': .2, 'value': .1}, {'time': .4, 'value': 1}]}
            ]}
        ]
    path = folder / 'app.manifest.json'
    path.write_text(json.dumps(manifest))
    return path


def verify(binary, folder, whale=None, mask=False, scheduling=False):
    test_name = 'DomiroOverlaySmoke-' + uuid.uuid4().hex
    original = None if mask else open_input_desktop(0, False, 0x0100)
    if not mask:
        check(original)
    desktop = create_desktop(test_name, None, None, 0, 0x01ff, None)
    check(desktop)
    processes = []
    profile = folder / 'scheduling.tsv'
    def launch(args, output=None):
        startup = Startup(cb=c.sizeof(Startup), desktop='WinSta0\\' + test_name)
        info = ProcessInfo()
        cmd = c.create_unicode_buffer(subprocess.list2cmdline([str(x) for x in args]))
        if output is None:
            check(create_process(None, cmd, None, None, False, 0, None, None, c.byref(startup), c.byref(info)))
        else:
            with output.open('wb') as logfile, open(os.devnull, 'rb') as null:
                for stream in (logfile, null):
                    os.set_inheritable(stream.fileno(), True)
                startup.flags = 0x100  # STARTF_USESTDHANDLES
                startup.stdin = msvcrt.get_osfhandle(null.fileno())
                startup.stdout = startup.stderr = msvcrt.get_osfhandle(logfile.fileno())
                child_profile = f'DOMIRO_WIN_PROFILE_FRAMES={profile}\0' if scheduling else ''
                env = c.create_unicode_buffer(f'{child_profile}SystemRoot={os.environ["SystemRoot"]}\0\0')
                # Same argv, executable directory, minimal environment and
                # detached lifetime as the desktop CLI; keep stderr for proof.
                check(create_process(None, cmd, None, None, True, 0x408, env, str(args[0].parent),
                                     c.byref(startup), c.byref(info)))
        close_handle(info.thread)
        processes.append(info.process)
        return info

    # Driver runs on isolated desktop too so cursor operations cannot affect the original.
    try:
        if mask:
            path = mask_fixture(folder / 'mask', scheduling)
            checked = subprocess.run([binary, '--check-manifest', path], capture_output=True, timeout=30)
            assert checked.returncode == 0, checked.stderr.decode(errors='replace')
            capabilities = json.loads(checked.stdout)
            assert capabilities['format'] == 'domiro.player-check/1' and capabilities['materialMask'] == 1, capabilities
            rendered = folder / 'mask.tga'
            result = subprocess.run([binary, '--render-manifest', path, '--output', rendered, '--backend', 'gpu'],
                                    capture_output=True, timeout=30)
            assert result.returncode == 0, result.stderr.decode(errors='replace')
            if scheduling:
                repeat = folder / 'repeat.tga'
                exported = subprocess.run([binary, '--render-manifest', path, '--output', repeat, '--backend', 'gpu'],
                                          capture_output=True, timeout=30)
                assert exported.returncode == 0, exported.stderr.decode(errors='replace')
                assert repeat.read_bytes() == rendered.read_bytes(), 'offline output changed between identical renders'
            bg, log = 0, rendered
            cases = [(path, '--mask-driver', ['scheduling'] if scheduling else [])]
        else:
            check(switch_desktop(desktop))
            log = folder / 'button.log'
            backdrop = launch([sys.executable, __file__, '--background', log])
            wait(log.exists, 'background did not initialize')
            bg = wait(lambda: owned_windows(desktop, backdrop.pid).get('Domiro.OverlaySmoke.Background'),
                      'missing separate background HWND')
            cases = [(whale, '--whale-driver', [])] if whale else [
                (fixture(folder / f'case-{grants}', grants), '--driver', [str(int(grants))])
                for grants in (False, True)]
        for index, (path, mode, args) in enumerate(cases):
            run = str(uuid.uuid4())
            pipe = rf'\\.\pipe\domiro-{run}'
            player_log = folder / f'player-{index}.log'
            app = launch([binary, '--manifest', path, '--run', run, '--endpoint', pipe], player_log)
            ready = folder / f'out-{index}.json'
            driver = launch([sys.executable, __file__, mode, test_name, pipe, run, str(app.pid), str(bg), log, ready, *args])
            driver_finished = wait_process(driver.process, 60000) == 0
            result = json.loads(ready.read_text()) if ready.exists() else None
            code = w.DWORD()
            check(exit_code(app.process, c.byref(code)))
            assert driver_finished and result and result.get('ok'), {
                'pid': app.pid, 'exitCode': hex(code.value), 'probeFinished': driver_finished,
                'playerLog': player_log.read_text(errors='replace'), 'result': result,
            }
            assert wait_process(app.process, 8000) == 0
            check(exit_code(app.process, c.byref(code)))
            assert code.value == 0, player_log.read_text(errors='replace')
            if scheduling:
                samples = result.pop('nativeRoundTrips')
                rows = [row.split('\t') for row in profile.read_text().splitlines()]
                frames = [row for row in rows if row[0] in ('frame', 'end')]
                color_reads = sum(row[:2] == ['span', 'scene_readback'] for row in rows)
                coverage_reads = sum(row[:2] == ['span', 'coverage_readback'] for row in rows)
                if result['compositorWindow']:
                    assert coverage_reads and not color_reads, (coverage_reads, color_reads)
                else:
                    assert color_reads and not coverage_reads, (coverage_reads, color_reads)
                work = {row[3]: (int(row[4]), int(row[5])) for row in frames if row[:3] == ['frame', 'render_worker', 'worker']}
                presents = [row for row in frames if row[:3] == ['frame', 'present', 'gui']]
                assert frames[-1] == ['end', 'complete'] and len(presents) >= 4, frames
                assert all(row[3] in work and work[row[3]][1] <= int(row[4]) for row in presents), presents
                overlap = sum(any(start < before <= after < end for start, end in work.values())
                              for before, after in samples)
                assert overlap, 'no complete HWND input dispatch during worker draw'
                result.update(renderWorkerFrames=len(work), guiPresents=len(presents), inputRoundTripsDuringDraw=overlap,
                              offlineRepeatIdentical=True, sceneColorReadbacks=color_reads,
                              coverageReadbacks=coverage_reads)
            result.update(exitCode=code.value, playerLog=player_log.read_text(errors='replace'))
            print(json.dumps(result))
    finally:
        if original:
            switch_desktop(original)
        for process in reversed(processes):
            if wait_process(process, 0) != 0:
                terminate(process, 1)
                wait_process(process, 3000)
            close_handle(process)
        close_desktop(desktop)
        if original:
            close_desktop(original)


def driver(name, pipe, run, pid, bg, log, out, grants):
    def call(method, params=None):
        return rpc(pipe, run, method, params)

    try:
        status = wait(lambda: call('runs.status'), 'overlay Run did not publish readiness')
        assert status['runId'] == run and [s['id'] for s in status['surfaces']] == ['overlay'], status
        width, height = status['surfaces'][0]['width'], status['surfaces'][0]['height']
        windows = input_desktop_windows(pid)
        visual = windows['Domiro.Player.Scene']
        pick = windows.get('Domiro.Player.OverlayInput')
        assert bool(pick) == grants and is_visible(visual)
        rect = w.RECT()
        check(window_rect(visual, c.byref(rect)))
        initial = (rect.left, rect.top)
        def xy(x, y):
            return initial[0] + round(width / 2 + x * height / 4), initial[1] + round(height / 2 - y * height / 4)
        def move(x, y):
            move_real(name, xy(x, y))
        def send(flag):
            send_real(name, flag)
        def click(x, y):
            move(x, y)
            send(2)
            send(4)
        def color(x, y):
            confirm_desktop(name)
            dc = get_dc(None)
            check(dc)
            try:
                value = get_pixel(dc, *xy(x, y))
                assert value != 0xFFFFFFFF, 'cannot sample isolated desktop pixel'
                return value
            finally:
                release_dc(None, dc)

        def visibility(visible):
            call('actions.call', {'name': 'show' if visible else 'hide', 'arguments': {}})
            wait(lambda: bool(is_visible(visual)) == visible and
                 (not pick or bool(is_visible(pick)) == visible), 'overlay pair did not change visibility')

        samples = [(-1.65, .85), (1.5, .8), (-1.5, -.8), (0, -1.65)]
        def sample_frame():
            return [color(*point) for point in samples]
        # A native button's hot state changes its backdrop color. Move out
        # before comparing DWM samples, including between the two test Runs.
        move(0, 2.25)
        visibility(False)
        time.sleep(.2)
        backing = sample_frame()
        visibility(True)
        def composited():
            frame = sample_frame()
            return frame if frame[3] == backing[3] and all(a != b for a, b in zip(frame[:3], backing[:3])) else None
        shown = wait(composited, 'overlay not visibly composited on private desktop')
        def backing_count():
            return len(log.read_text().splitlines()) - 1
        for x, y in ((1.5, .8), (-.8, .5), (-1.5, -.8), (0, -1.65)):
            before = backing_count()
            click(x, y)
            wait(lambda: backing_count() == before + 1, f'background missed ungranted pixel ({x},{y})')
            assert foreground() == bg, 'overlay focused or background not foreground'
        before = backing_count()
        move(-1.65, .85)
        send(2)
        if grants:
            wait(lambda: native_capture(pick) == pick, 'granted press did not capture its input HWND')
            assert foreground() == bg and backing_count() == before, 'granted press forwarded or focused overlay'
            move(-1.35, .85)
            time.sleep(.12)
            send(4)
            wait(lambda: not native_capture(pick), 'capture remained after in-region release')
            # A separate press exits the input region without activating the
            # overlay. On Win32 background capture may be region-limited.
            move(-1.35, .85)
            send(2)
            wait(lambda: native_capture(pick) == pick, 'second granted press did not capture')
            move(2.7, -1.65)
            send(4)
            wait(lambda: not native_capture(pick), 'capture remained after release')
            assert backing_count() == before
        else:
            wait(lambda: backing_count() == before + 1, 'opaque ungranted pet pixel blocked click')
            send(4)
        check(window_rect(visual, c.byref(rect)))
        assert (rect.left, rect.top) == initial and foreground() == bg
        assert call('runs.stop')['state'] == 'stopping'
        out.write_text(json.dumps({'ok': True, 'granted': grants, 'crossProcessBacking': True,
                                   'nativeOpaqueAndSoftSamples': shown[:3], 'nativeBackdropSamples': backing[:3],
                                   'noActivationOrWindowMove': True, 'acceptedNativeCapture': grants}))
    except Exception as error:
        import traceback
        out.write_text(json.dumps({'ok': False, 'error': str(error), 'trace': traceback.format_exc()}))
        raise

def mask_driver(name, pipe, run, pid, rendered, out, scheduling=False):
    try:
        status = wait(lambda: rpc(pipe, run, 'runs.status'), 'MASK Run did not publish readiness')
        surface = status['surfaces'][0]
        width, height = surface['width'], surface['height']
        desktop = open_desktop(name, 0, False, 0x0101)
        check(desktop)
        try:
            windows = owned_windows(desktop, pid)
        finally:
            close_desktop(desktop)
        assert is_visible(windows['Domiro.Player.Scene'])
        compositor_window = bool(get_window_long(windows['Domiro.Player.Scene'], -20) & 0x00200000)
        pick = windows['Domiro.Player.OverlayInput']
        assert is_visible(pick)

        def xy(point, w, h):
            scale = h / (8 * (2 ** .5 - 1))  # FOV 45°, four units from camera.
            return round(w/2 + point[0]*scale), round(h/2 - point[1]*scale)

        tga = rendered.read_bytes()
        fw, fh, bpp, flags = struct.unpack_from('<HHBB', tga, 12)
        assert bpp == 32
        def pixel(point):
            x, y = xy(point, fw, fh)
            if not flags & 0x20:
                y = fh - 1 - y
            i = 18 + (y * fw + x) * 4
            return tga[i:i + 4].hex()

        points = {'retainedForeground': (.85, .4), 'grantedRear': (-.8, .4),
                  'ungrantedRear': (-.8, 0), 'emptyHole': (-.8, -.4)}
        samples = {key: pixel(p) for key, p in points.items()}
        assert samples == {'retainedForeground': '0000ffff', 'grantedRear': '00ff00ff',
                           'ungrantedRear': 'ff0000ff', 'emptyHole': '00000000'}, samples
        strip = [pixel((-1.0 + i/40, .4)) for i in range(20)]
        assert strip == ['00ff00ff'] * 20, ('MASK bypassed minification filtering', strip)

        def click(label):
            x, y = xy(points[label], width, height)
            lp = x | (y << 16)
            check(post_message(pick, 0x0201, 1, lp))  # WM_LBUTTONDOWN; no physical mouse injection.
            check(post_message(pick, 0x0202, 0, lp))  # WM_LBUTTONUP

        def events():
            return [event['type'] for event in rpc(pipe, run, 'runs.connect', {'after': 0})['events']]

        samples_timing = []
        if scheduling:
            native_thread = window_thread(pick, None)
            assert native_thread and native_thread == window_thread(windows['Domiro.Player.Scene'], None)
            started = rpc(pipe, run, 'actions.call', {'name': 'pulse', 'arguments': {}})
            wait(lambda: rpc(pipe, run, 'actions.status', {'executionId': started['executionId']})['state'] == 'succeeded',
                 'looping animation did not start')
            x, y = xy(points['emptyHole'], width, height)
            lp = x | (y << 16)
            end = time.monotonic() + 1.4
            before, after, ignored = c.c_longlong(), c.c_longlong(), c.c_size_t()
            while time.monotonic() < end:
                check(performance_counter(c.byref(before)))
                check(send_message_timeout(pick, 0x0201, 1, lp, 2, 1000, c.byref(ignored)))
                check(performance_counter(c.byref(after)))
                samples_timing.append((before.value, after.value))
                time.sleep(.002)
            assert not events(), 'moving scene admitted an ungranted click'
        for label in ('retainedForeground', 'ungrantedRear', 'emptyHole'):
            click(label)
        click('grantedRear')
        actual = wait(events, 'behind-hole WM_LBUTTONDOWN did not capture rear grant')
        if actual == ['rear.pressed']:
            actual = wait(lambda: e if len(e := events()) >= 2 else None, 'rear release was not observed')
        assert actual == ['rear.pressed', 'rear.released'], actual
        assert rpc(pipe, run, 'runs.stop')['state'] == 'stopping'
        out.write_text(json.dumps({'ok': True, 'nativeGripEvents': actual, 'desktopSwitched': False,
                                  'perspectiveMinifiedRearPixels': len(strip), 'Bgra': samples,
                                  **({'nativeRoundTrips': samples_timing, 'compositorWindow': compositor_window}
                                     if scheduling else {})}))
    except Exception as error:
        import traceback
        out.write_text(json.dumps({'ok': False, 'error': str(error), 'trace': traceback.format_exc()}))
        raise



def whale_driver(name, pipe, run, pid, bg, log, out):
    def call(method, params=None):
        return rpc(pipe, run, method, params)

    evidence = {}
    down = False
    try:
        status = wait(lambda: call('runs.status'), 'whale Run did not publish readiness')
        assert status['projectId'] == 'example.whale-girl' and [s['id'] for s in status['surfaces']] == ['pet'], status
        def finish_action(name):
            started = call('actions.call', {'name': name, 'arguments': {}})
            def succeeded():
                action = call('actions.status', {'executionId': started['executionId']})
                return action if action['state'] == 'succeeded' else None
            return wait(succeeded, f'whale action {name} did not succeed')

        finish_action('front')
        surfaces = input_desktop_windows(pid)
        visual = surfaces['Domiro.Player.Scene']
        pick = surfaces['Domiro.Player.OverlayInput']
        rect = w.RECT()
        check(window_rect(visual, c.byref(rect)))
        origin = (rect.left, rect.top, rect.right, rect.bottom)
        width, height = rect.right - rect.left, rect.bottom - rect.top
        assert is_visible(visual) and is_visible(pick) and foreground() == bg
        # Use native layered hit-testing to locate the live authored fringe;
        # neither hard-code an opaque pixel nor replace the artwork/grants.
        def fringe():
            center = rect.left + width // 2
            for dx in range(0, width // 8, 4):
                for x in (center - dx, center + dx):
                    for y in range(rect.top + height // 8, rect.top + height // 2, 4):
                        if all(window_at(w.POINT(x + a, y + b)) == pick
                               for a, b in ((0, 0), (-3, 0), (3, 0), (0, -3), (0, 3))):
                            return (x, y)

        def sample_pet():
            confirm_desktop(name)
            screen = get_dc(None)
            check(screen)
            dc = bitmap = previous = None
            try:
                dc = compatible_dc(screen)
                check(dc)
                info = BitmapInfo(size=c.sizeof(BitmapInfo), width=width, height=-height, planes=1, bits=32)
                pixels = c.c_void_p()
                bitmap = create_dib(dc, c.byref(info), 0, c.byref(pixels), None, 0)
                check(bitmap)
                previous = select_object(dc, bitmap)
                check(previous)
                check(bitblt(dc, 0, 0, width, height, screen, rect.left, rect.top, 0x40CC0020))
                check(flush_gdi())
                values = (c.c_uint32 * (width * height)).from_address(pixels.value)
                blue = []
                for y in range(4, height, 8):
                    for x in range(4, width, 8):
                        value = values[y * width + x]
                        b, g, r = value & 255, (value >> 8) & 255, (value >> 16) & 255
                        if b > r + 24 and b > g + 12:
                            blue.append((x + rect.left, y + rect.top))
                if not blue:
                    return (0, 0, 0)
                return (len(blue), round(sum(x for x, _ in blue) / len(blue), 1),
                        round(sum(y for _, y in blue) / len(blue), 1))
            finally:
                if previous:
                    select_object(dc, previous)
                if bitmap:
                    delete_object(bitmap)
                if dc:
                    delete_dc(dc)
                release_dc(None, screen)

        parked = wait(lambda: (s if (s := sample_pet())[0] > 80 else None), 'whale not composited')
        evidence['parkedBlueSamples'] = parked
        for attempt in range(10):
            before = len(log.read_text().splitlines())
            start = wait(fringe, 'native whale fringe grant was not visible')
            move_real(name, start)
            time.sleep(.025)
            send_real(name, 2)
            down = True
            try:
                deadline = time.monotonic() + .4
                while native_capture(pick) != pick and time.monotonic() < deadline:
                    time.sleep(.01)
                if native_capture(pick) == pick:
                    break
            finally:
                if native_capture(pick) != pick:
                    send_real(name, 4)
                    down = False
        assert down, 'actual authored fringe press did not capture'
        evidence['press'] = start
        evidence['pressAttempts'] = attempt + 1
        assert foreground() == bg and len(log.read_text().splitlines()) == before
        far = (min(metrics(0) - 1, rect.right + width), min(metrics(1) - 1, rect.bottom + height))
        assert far[0] > rect.right + width // 2 and far[1] > rect.bottom + height // 2, far
        evidence['far'] = far
        held_since = time.monotonic()
        width_screen, height_screen = metrics(0), metrics(1)
        corners = [far, (0, height_screen - 2), (width_screen - 2, 0), (0, 0)]
        sweep = 0
        while time.monotonic() - held_since < 9:
            end = corners[sweep % len(corners)]
            for n in range(1, 21):
                move_real(name, (start[0] + (end[0] - start[0]) * n // 20,
                                 start[1] + (end[1] - start[1]) * n // 20))
                time.sleep(.006)
            assert native_capture(pick) == pick and call('runs.status')['state'] == 'ready'
            move_real(name, start)
            time.sleep(.04)
            sweep += 1
        move_real(name, far)
        for _ in range(4):
            time.sleep(.5)
            assert native_capture(pick) == pick and call('runs.status')['state'] == 'ready'
        evidence.update(heldSeconds=round(time.monotonic() - held_since, 2), sweeps=sweep)
        evidence['farHeldBlueSamples'] = sample_pet()
        assert evidence['farHeldBlueSamples'][0] <= parked[0] // 4, 'pointer range was artificially clipped'
        def returned():
            current = sample_pet()
            return current if current[0] >= parked[0] // 2 and abs(current[1] - parked[1]) < 12 and abs(current[2] - parked[2]) < 12 else None
        move_real(name, start)
        # The held rig need not match the unheld animation silhouette.
        def visible_again():
            current = sample_pet()
            return current if current[0] >= parked[0] // 2 else None
        evidence['returnedWhileHeld'] = wait(visible_again, 'whale did not return when the held pointer moved back')
        assert native_capture(pick) == pick and call('runs.status')['state'] == 'ready'
        move_real(name, far)
        time.sleep(.45)
        send_real(name, 4)
        down = False
        wait(lambda: not native_capture(pick), 'capture remained after release far outside overlay')
        evidence['releasedBlueSamples'] = wait(returned, 'whale did not return to scene after release')
        check(window_rect(visual, c.byref(rect)))
        assert (rect.left, rect.top, rect.right, rect.bottom) == origin and foreground() == bg
        assert len(log.read_text().splitlines()) == before, 'captured drag forwarded a pointer press'
        move_real(name, wait(fringe, 'whale grant unavailable after release'))
        send_real(name, 2)
        down = True
        wait(lambda: native_capture(pick) == pick, 'second authored press did not capture')
        move_real(name, far)
        time.sleep(.45)
        confirm_desktop(name)
        check(post_message(pick, 0x001F, 0, 0))  # WM_CANCELMODE on this private HWND
        wait(lambda: not native_capture(pick), 'WM_CANCELMODE did not end capture')
        send_real(name, 4)
        down = False
        evidence['cancelledBlueSamples'] = wait(returned, 'whale did not recover after capture cancellation')
        tools = {tool['name'] for tool in call('actions.list')['tools']}
        motion = 'wave' if 'wave' in tools else 'greet'
        evidence['actionAfterDrag'] = {motion: finish_action(motion)['state']}
        assert call('runs.status')['state'] == 'ready' and call('runs.stop')['state'] == 'stopping'
        evidence['ok'] = True
    except Exception as error:
        import traceback
        evidence.update(ok=False, error=str(error), trace=traceback.format_exc())
        raise
    finally:
        try:
            if down:
                send_real(name, 4)
        finally:
            out.write_text(json.dumps(evidence))


if __name__ == '__main__':
    if sys.platform != 'win32':
        raise SystemExit(__doc__)
    dpi_awareness(c.c_void_p(-4))  # DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    if sys.argv[1:2] == ['--background']:
        background(Path(sys.argv[2]))
    elif sys.argv[1:2] == ['--driver']:
        name, pipe, run, pid, bg, log, out, grants = sys.argv[2:]
        driver(name, pipe, run, int(pid), int(bg), Path(log), Path(out), bool(int(grants)))
    elif sys.argv[1:2] == ['--whale-driver']:
        import faulthandler
        faulthandler.dump_traceback_later(25)
        name, pipe, run, pid, bg, log, out = sys.argv[2:]
        whale_driver(name, pipe, run, int(pid), int(bg), Path(log), Path(out))
    elif sys.argv[1:2] == ['--mask-driver']:
        name, pipe, run, pid, _, rendered, out, *flags = sys.argv[2:]
        mask_driver(name, pipe, run, int(pid), Path(rendered), Path(out), flags == ['scheduling'])
    elif len(sys.argv) == 3 and sys.argv[2] in ('--mask', '--scheduling'):
        with tempfile.TemporaryDirectory(prefix='domiro-mask-overlay-') as root:
            verify(Path(sys.argv[1]).resolve(strict=True), Path(root), mask=True, scheduling=sys.argv[2] == '--scheduling')
    elif len(sys.argv) == 4 and sys.argv[2] == '--whale':
        with tempfile.TemporaryDirectory(prefix='domiro-overlay-') as root:
            verify(Path(sys.argv[1]).resolve(strict=True), Path(root), Path(sys.argv[3]).resolve(strict=True))
    elif len(sys.argv) == 2:
        with tempfile.TemporaryDirectory(prefix='domiro-overlay-') as root:
            verify(Path(sys.argv[1]).resolve(strict=True), Path(root))
    else:
        raise SystemExit(__doc__)
