# SPDX-License-Identifier: MIT
"""Inspect only the fixture's HWNDs on an inactive desktop; no global input."""
import ctypes as c
from ctypes import wintypes as w
import json
import msvcrt
import os
from pathlib import Path
import runpy
import subprocess
import sys
import time
import uuid

player, app = (Path(arg).resolve(strict=True) for arg in sys.argv[1:3])
backend = sys.argv[3] if len(sys.argv) >= 4 else 'vulkan'
occlusion = len(sys.argv) == 5 and sys.argv[4] == 'occlusion'
assert backend in ('vulkan', 'opengl', 'node-requires-vulkan')
s = runpy.run_path(str(Path(__file__).with_name('windows-overlay-routing-smoke.py')))
u = s['u']
check = s['check']
wait = s['wait']
bind = s['bind']
set_thread = bind(u, 'SetThreadDesktop', w.BOOL, w.HANDLE)
thread_id = bind(s['k'], 'GetCurrentThreadId', w.DWORD)
original = bind(u, 'GetThreadDesktop', w.HANDLE, w.DWORD)(thread_id())
window_from_point = bind(u, 'WindowFromPoint', w.HWND, w.POINT)
client_rect = bind(u, 'GetClientRect', w.BOOL, w.HWND, c.POINTER(w.RECT))
client_to_screen = bind(u, 'ClientToScreen', w.BOOL, w.HWND, c.POINTER(w.POINT))
find = bind(u, 'FindWindowExW', w.HWND, w.HWND, w.HWND, w.LPCWSTR, w.LPCWSTR)
send = bind(u, 'SendMessageW', w.LPARAM, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
print_window = bind(u, 'PrintWindow', w.BOOL, w.HWND, w.HDC, w.UINT)
dpi_for = bind(u, 'GetDpiForWindow', w.UINT, w.HWND)
s['dpi_awareness'](c.c_void_p(-4))


def capture(owned, hwnd, points, window_dc_first=False):
    assert hwnd in owned, 'refusing to capture an HWND not owned by the fixture'
    client = w.RECT()
    check(client_rect(hwnd, c.byref(client)))
    width, height = client.right, client.bottom
    dc = s['compatible_dc'](None)
    check(dc)
    hwnd_dc = s['get_dc'](hwnd)
    try:
        bits = c.c_void_p()
        info = s['BitmapInfo'](size=c.sizeof(s['BitmapInfo']), width=width, height=-height, planes=1, bits=32)
        dib = s['create_dib'](dc, c.byref(info), 0, c.byref(bits), None, 0)
        check(dib)
        old = s['select_object'](dc, dib)
        check(old)
        try:
            c.memset(bits, 0, width * height * 4)
            # PX samples are always from the tested window's own client bitmap.
            copied = window_dc_first and hwnd_dc and s['bitblt'](dc, 0, 0, width, height, hwnd_dc, 0, 0, 0x00CC0020)
            if not copied:
                check(print_window(hwnd, dc, 1) or
                      (hwnd_dc and s['bitblt'](dc, 0, 0, width, height, hwnd_dc, 0, 0, 0x00CC0020)))
            s['flush_gdi']()
            image = c.string_at(bits, width * height * 4)
            return [tuple(image[(y * width + x) * 4:(y * width + x) * 4 + 3][::-1]) for x, y in points]
        finally:
            s['select_object'](dc, old)
            s['delete_object'](dib)
    finally:
        if hwnd_dc:
            s['release_dc'](hwnd, hwnd_dc)
        s['delete_dc'](dc)


run = str(uuid.uuid4())
name = 'DomiroCanvasHost-' + run
manifest = app / 'app.manifest.json'
pipe = rf'\\.\pipe\domiro-{run}'
desktop = s['create_desktop'](name, None, None, 0, 0x01ff, None)
check(desktop)
proc = s['ProcessInfo']()
log = app.parent / 'canvas-player.log'
try:
    start = s['Startup'](cb=c.sizeof(s['Startup']), desktop='WinSta0\\' + name, flags=0x100)
    cmd = c.create_unicode_buffer(subprocess.list2cmdline([str(player), '--manifest', str(manifest), '--run', run,
        '--endpoint', pipe]))
    with log.open('wb') as out, open(os.devnull, 'rb') as none:
        for fd in (out, none):
            os.set_inheritable(fd.fileno(), True)
        start.stdin = msvcrt.get_osfhandle(none.fileno())
        start.stdout = start.stderr = msvcrt.get_osfhandle(out.fileno())
        env_vars = {'SystemRoot': os.environ['SystemRoot']}
        if backend != 'vulkan':
            # Exercise managed Auto negotiation without mutating any system or
            # parent-process Vulkan configuration.
            missing_icd = str(app / 'absent-test-vulkan-icd.json')
            env_vars.update(VK_DRIVER_FILES=missing_icd, VK_ICD_FILENAMES=missing_icd)
        env = c.create_unicode_buffer('\0'.join(f'{k}={v}' for k, v in sorted(env_vars.items(), key=lambda x: x[0].upper()))+'\0\0')
        check(s['create_process'](None, cmd, None, None, True, 0x408, env, str(player.parent), c.byref(start), c.byref(proc)))
    s['close_handle'](proc.thread)
    check(set_thread(desktop))

    if backend == 'node-requires-vulkan':
        assert s['wait_process'](proc.process, 8000) == 0, 'Vulkan-only node package did not fail on unavailable Vulkan'
        code = w.DWORD()
        check(s['exit_code'](proc.process, c.byref(code)))
        diagnostic = log.read_text(errors='replace')
        assert code.value and 'Vulkan' in diagnostic and 'backend=opengl' not in diagnostic, diagnostic
        print(json.dumps({'nativeNodeRejectedWithoutVulkan': True, 'desktopSwitched': False}))
        sys.exit(0)

    def rpc(method, params=None):
        assert s['wait_process'](proc.process, 0) == 0x102, log.read_text(errors='replace')
        return s['rpc'](pipe, run, method, params)

    status = wait(lambda: rpc('runs.status'), 'canvas Player did not become ready')
    assert status['renderer']['backend'] == backend and not status['renderer']['software'], status
    if backend == 'opengl':
        assert status['renderer']['fallbackReason'].startswith('vulkan_'), status
        assert 'interface=WGL' in log.read_text(errors='replace')
    scene = wait(lambda: s['owned_windows'](desktop, proc.pid).get('Domiro.Player.Scene'), 'missing owned scene')
    rpc('actions.call', {'name': 'show', 'arguments': {}})
    panel = wait(lambda: find(scene, None, 'Domiro.NativePanel', None), 'missing authored native panel')
    edit = wait(lambda: find(panel, None, 'EDIT', None), 'missing native edit')
    value = c.create_unicode_buffer('Canvas 编辑 retained')
    assert send(edit, 0x000C, 0, c.addressof(value))
    send(edit, 0x00B1, 2, 7)
    point = w.POINT(3, 3)
    check(client_to_screen(edit, c.byref(point)))
    assert window_from_point(point) == edit
    scale = dpi_for(panel) / 96
    points = [(round(140 * scale), round(28 * scale)), (round(140 * scale), round(84 * scale))]
    own = {scene, panel}
    def control_visible():
        p = capture(own, panel, points)
        return p if p[1] == (38, 69, 103) else None

    before = wait(control_visible, 'control patch was not visible')
    if occlusion:
        probe = [(112, 50), (28, 45), (240, 50), (84, 203), (175, 50)]
        initial = wait(lambda: (p if (p := capture(own, scene, probe, True))[0][1] > 95 and p[3][0] > 190 else None),
                       'missing initial projected contour and SDF')
        rpc('actions.call', {'name': 'change', 'arguments': {}})
        def moved():
            p = capture(own, scene, probe, True)
            return p if p[0][0] > 145 and p[1][1] > initial[1][1] + 8 and p[3][2] > 190 else None
        final = wait(moved, 'relative 2D light and contour motion/visibility did not change live pixels')
        assert initial[2] == final[2] and initial[4] == final[4] and capture(own, panel, points) == before
        got = c.create_unicode_buffer(128)
        send(edit, 0x000D, 128, c.addressof(got))
        assert got.value == value.value and send(edit, 0x00B0, 0, 0) == (7 << 16) | 2
        assert window_from_point(point) == edit
        assert rpc('runs.stop')['state'] == 'stopping'
        assert s['wait_process'](proc.process, 8000) == 0
        code = w.DWORD()
        check(s['exit_code'](proc.process, c.byref(code)))
        assert code.value == 0, log.read_text(errors='replace')
        print(json.dumps({'backend': backend, 'occlusionBefore': initial, 'occlusionAfter': final,
                          'draftPreserved': True, 'desktopSwitched': False}))
        sys.exit(0)
    quad_points = [(65, 53), (132, 53)]
    quad_before = capture(own, scene, quad_points, True)
    if backend == 'opengl':
        clock_points = [(54, 127), (32, 127)]
        clock_before = capture(own, scene, clock_points, True)
        def progressed_clock():
            sample = capture(own, scene, clock_points, True)
            if (sum(abs(a-b) for a,b in zip(sample[0], clock_before[0])) > 30 and
                    sample[1] == clock_before[1] and capture(own, scene, quad_points, True) == quad_before):
                return sample
        clock_after = wait(progressed_clock, 'authored TIME did not animate independently of the timeline')
    rpc('actions.call', {'name': 'change', 'arguments': {}})
    time.sleep(.45)  # Wait for the clip's fixed 350 ms terminal value.
    end = time.monotonic() + 8
    after = None
    quad_after = None
    while time.monotonic() < end:
        p = capture(own, panel, points)
        q = capture(own, scene, quad_points, True)
        node_ok = p[1] == before[1] and (
            p[0] == before[0] if backend == 'opengl' else sum(abs(x-y) for x,y in zip(p[0],before[0])) > 40)
        if (node_ok and sum(abs(x-y) for x,y in zip(q[0],quad_before[0])) > 40 and q[1] == quad_before[1]):
            after = p
            quad_after = q
            break
        time.sleep(.04)
    assert after, {'nodeBefore': before, 'nodeLast': p, 'quadBefore': quad_before, 'quadLast': q}
    got = c.create_unicode_buffer(128)
    send(edit, 0x000D, 128, c.addressof(got))
    assert got.value == value.value and send(edit, 0x00B0, 0, 0) == (7 << 16) | 2
    assert window_from_point(point) == edit and find(panel, None, 'EDIT', None) == edit
    assert rpc('runs.stop')['state'] == 'stopping'
    assert s['wait_process'](proc.process, 8000) == 0
    code = w.DWORD()
    check(s['exit_code'](proc.process, c.byref(code)))
    assert code.value == 0, log.read_text(errors='replace')
    evidence = {'backend': backend, 'nodeRGB': [before[0], after[0]], 'adjacentRGB': after[1], 'sameNativeEdit': True,
        'quadRGB': [quad_before[0], quad_after[0]], 'clippedRGB': quad_after[1],
        'preservedSelection': [2, 7], 'desktopSwitched': False}
    if backend == 'opengl':
        evidence.update(clockRGB=[clock_before[0], clock_after[0]], discardedRGB=clock_after[1])
    print(json.dumps(evidence))
finally:
    set_thread(original)
    if proc.process:
        if s['wait_process'](proc.process, 0) != 0:
            s['terminate'](proc.process, 1)
            s['wait_process'](proc.process, 3000)
        s['close_handle'](proc.process)
    s['close_desktop'](desktop)
