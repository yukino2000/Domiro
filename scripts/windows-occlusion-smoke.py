# SPDX-License-Identifier: MIT
"""Win11 DWM smoke; no pointer, keyboard, or Explorer manipulation.

In an MSVC developer prompt, from the repo root:
  cmake -S player -B <scratch> -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_CXX_FLAGS=/EHsc /DDOMIRO_WIN_OCCLUSION_SMOKE"
  cmake --build <scratch> --target domiro-player
  python scripts/windows-occlusion-smoke.py <scratch>/domiro-player.exe

Temporarily activates a private desktop and restores the prior desktop on exit.
An independent process supplies a real HWND in place of Explorer's WorkerW in
this build/desktop only. This does not claim to verify physical Explorer.
"""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
import time
import uuid

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('win_desktop', Path(__file__).with_name('windows-overlay-routing-smoke.py'))
win = importlib.util.module_from_spec(spec)
spec.loader.exec_module(win)
c, w = win.c, win.w
set_pos = win.bind(win.u, 'SetWindowPos', w.BOOL, w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT)
get_title = win.bind(win.u, 'GetWindowTextW', c.c_int, w.HWND, w.LPWSTR, c.c_int)
metrics = win.bind(win.u, 'GetSystemMetrics', c.c_int, c.c_int)
dpi = win.bind(win.u, 'SetProcessDpiAwarenessContext', w.BOOL, w.HANDLE)
find_child = win.bind(win.u, 'FindWindowExW', w.HWND, w.HWND, w.HWND, w.LPCWSTR, w.LPCWSTR)
get_ancestor = win.bind(win.u, 'GetAncestor', w.HWND, w.HWND, w.UINT)
is_iconic = win.bind(win.u, 'IsIconic', w.BOOL, w.HWND)
is_window = win.bind(win.u, 'IsWindow', w.BOOL, w.HWND)
get_window = win.bind(win.u, 'GetWindow', w.HWND, w.HWND, w.UINT)


def backdrop(ready):
    dpi(-4)
    instance = win.get_module(None)
    cls = win.WndClass(proc=win.WNDPROC(win.def_proc), instance=instance, brush=6,
                       name='Domiro.OcclusionSmoke.Parent')
    win.check(win.register_class(c.byref(cls)))
    window = win.create_window(0, cls.name, 'Synthetic wallpaper parent (not Explorer)', 0x96000000,
                               0, 0, metrics(0), metrics(1), None, None, instance, None)
    win.check(window)
    # A pre-existing wallpaper child must stay behind the newly mounted scene.
    win.check(win.create_window(0, 'STATIC', 'Existing wallpaper', 0x50000000,
                                0, 0, 1, 1, window, None, instance, None))
    ready.write_text(str(window))
    msg = w.MSG()
    while win.get_message(c.byref(msg), None, 0, 0) > 0:
        win.translate(c.byref(msg))
        win.dispatch(c.byref(msg))


def fixture(folder):
    (folder / 'scene.tri').write_text('DOMIRO_TRIANGLES 1\n-1 -1 0 1 -1 0 1 1 0\n-1 -1 0 1 1 0 -1 1 0\n')
    surfaces = [{'id': key, 'viewport': key, 'layer': layer, 'extent': {'mode': 'monitor'}}
                for key, layer in [('wall', 'wallpaper'), ('cover', 'regular')]]
    surfaces.append({'id': 'peer', 'viewport': 'peer', 'layer': 'regular', 'borderless': True,
                     'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 250, 'height': 180}})
    actions = {f'{view}-{camera}': {'op': 'camera.activate', 'viewport': view, 'camera': camera}
               for view in ('wall', 'peer') for camera in ('wide', 'tight')}
    actions['animate'] = {'op': 'animation.play', 'instance': 'box', 'clip': 'move'}
    data = {'format': 'domiro.app/1', 'projectId': 'windows-wallpaper-occlusion', 'scene': 'scene.tri',
            'display': {'surfaces': surfaces},
            'cameras': [{'id': key, 'projection': 'orthographic', 'eye': [0, 0, 5], 'target': [0, 0, 0],
                         'orthoHeight': h} for key, h in [('wide', 9), ('tight', 3)]],
            'viewports': [{'id': key, 'camera': 'wide'} for key in ('wall', 'cover', 'peer')],
            'tools': [{'name': key, 'description': '', 'inputSchema': {'type': 'object', 'additionalProperties': False},
                       'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': key}}}
                      for key in actions],
            'presentation': {'bindings': [dict(action=key, marker=key, **binding) for key, binding in actions.items()]}}
    # One actual shared scene, CPU rasterized into the three native surfaces.
    verts = [[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]]
    identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0]
    pose = {'format': 'domiro.pose/1',
            'mesh': {'path': 'box', 'vertices': [
                {'sourceVertexId': f'v{i}', 'position': p, 'uv': [0, 0], 'weights': {'root': 1}}
                for i, p in enumerate(verts)], 'triangles': [
                {'faceId': 'front', 'indices': face} for face in ([0, 1, 2], [0, 2, 3])]},
            'rig': {'format': 'domiro.rig/1', 'id': 'rig', 'joints': [{'id': 'root', 'parent': None}]},
            'skin': {'format': 'domiro.skin/1', 'rig': 'rig', 'mesh': 'box',
                     'modelFromRig': identity + [0, 0, 0, 1], 'inverseBind': {'root': identity + [0, 0, 0, 1]}},
            'clips': {'move': {'format': 'domiro.clip/1', 'rig': 'rig', 'duration': .65,
                               'tracks': [{'joint': 'root', 'translation': [
                                   {'time': 0, 'value': [0, 0, 0]}, {'time': .65, 'value': [2, 0, 0]}]}]}}}
    payload = json.dumps(pose).encode()
    resource = f'pose-{hashlib.sha256(payload).hexdigest()}.json'
    (folder / resource).write_bytes(payload)
    data['deformation'] = [{'instance': 'box', 'mesh': 'box', 'resource': resource, 'triangleOffset': 0,
                            'triangleCount': 2, 'transform': identity, 'clips': ['move']}]
    path = folder / 'app.manifest.json'
    path.write_text(json.dumps(data))
    return path


def drive(run, pipe, pid, parent, trace):
    dpi(-4)
    def rpc(method, params=None):
        try:
            f = open(pipe, 'r+b', buffering=0)
        except OSError:
            if method == 'runs.status':
                return None
            raise
        with f:
            request = {'id': 1, 'method': method, 'runId': run, 'params': params or {}}
            f.write(json.dumps(request).encode() + b'\n')
            response = json.loads(f.readline())
            assert 'result' in response, response
            return response['result']

    def frames(key):
        if not trace.exists():
            return []
        with trace.open() as file:
            return [tuple(map(int, line.split()[1:])) for line in file
                    if line.endswith('\n') and line.startswith(key + ' ')]

    def fire(name):
        rpc('actions.call', {'name': name, 'arguments': {}})

    live = win.wait(lambda: rpc('runs.status'), 'player did not publish Run readiness')
    assert live['state'] == 'ready' and live['runId'] == run
    assert [(s['id'], s['layer']) for s in live['surfaces']] == [('wall', 'wallpaper'), ('cover', 'window'), ('peer', 'window')]
    size = live['surfaces'][0]['width'], live['surfaces'][0]['height']
    windows = {}
    @win.ENUM
    def visit(hwnd, _):
        owner, title = w.DWORD(), c.create_unicode_buffer(128)
        win.window_thread(hwnd, c.byref(owner))
        if owner.value == pid and get_title(hwnd, title, len(title)):
            windows[title.value] = hwnd
        return True
    desktop = win.open_input_desktop(0, False, 1)
    win.check(desktop)
    try:
        win.check(win.enum_windows(desktop, visit, 0))
    finally:
        win.close_desktop(desktop)
    cover, peer = windows['Domiro - cover'], windows['Domiro - peer']
    wall = find_child(parent, None, 'Domiro.Player.Scene', 'Domiro')
    assert wall and get_ancestor(wall, 2) == parent
    assert not get_window(wall, 3), 'wallpaper mounted below another child'
    win.check(set_pos(cover, None, 0, 0, *size, 0x10))
    win.check(set_pos(peer, -1, 12, 12, 0, 0, 0x11))

    def all_mapped():
        assert all(win.is_visible(hwnd) and not is_iconic(hwnd) for hwnd in (parent, wall, cover, peer))

    def native_rect(hwnd):
        bounds = w.RECT()
        win.check(win.window_rect(hwnd, c.byref(bounds)))
        return bounds.left, bounds.top, bounds.right, bounds.bottom

    def peer_pixel():
        handle = win.get_dc(peer)
        win.check(handle)
        try:
            # With the authored wide camera this is background; tight shows geometry here.
            return win.get_pixel(handle, 100, 48)
        finally:
            win.release_dc(peer, handle)

    # Partial cover is not complete coverage: establish both known render outputs.
    win.check(set_pos(cover, None, 1, 0, *size, 0x14))
    all_mapped()
    assert native_rect(cover)[0] == native_rect(wall)[0] + 1
    count = len(frames('wall'))
    fire('wall-tight')
    tight = win.wait(lambda: (f := frames('wall'))[count:] and f[-1], 'partial cover suppressed wallpaper draw')
    count = len(frames('wall'))
    fire('wall-wide')
    wide = win.wait(lambda: (f := frames('wall'))[count:] and f[-1], 'partial cover lost second camera draw')
    assert tight[0] > wide[0] > 0, (tight, wide)
    pixel = win.wait(lambda: (p := peer_pixel()) != 0xffffffff and (p,), 'cannot sample visible peer')[0]

    win.check(set_pos(cover, None, 0, 0, *size, 0x14))
    all_mapped()
    assert native_rect(cover) == native_rect(wall)
    upper = get_window(parent, 3)  # GW_HWNDPREV
    while upper and upper != cover:
        upper = get_window(upper, 3)
    assert upper == cover
    time.sleep(.25)
    peer_before = len(frames('peer'))
    before = len(frames('wall'))
    for i in range(6):
        sample = len(frames('peer'))
        fire('wall-wide' if i % 2 == 0 else 'wall-tight')
        fire('peer-wide' if i % 2 == 0 else 'peer-tight')
        win.wait(lambda: len(frames('peer')) > sample, 'visible peer stopped drawing under cover')
        all_mapped()
        time.sleep(.075)
    win.wait(lambda: (p := peer_pixel()) not in (pixel, 0xffffffff), 'peer GDI client pixels did not change')
    assert len(frames('wall')) == before, ('full opaque cover did not suppress actual drawView', frames('wall')[before:])
    assert rpc('runs.status')['state'] == 'ready'

    # No action and no scene animation after moving the cover: the pending
    # repaint must come from the coverage recheck, not a new scene update.
    win.check(set_pos(cover, None, 1, 0, *size, 0x14))
    all_mapped()
    win.wait(lambda: len(frames('wall')) > before, 'reveal did not repaint pending wallpaper')
    time.sleep(.24)
    assert frames('wall')[before:] == [tight], ('reveal did not draw exactly the current state', frames('wall')[before:])

    # Test shared scene ticking separately from the idle timer reveal above.
    # Endpose moves wholly to the right; inspect actual render alpha counts.
    win.check(set_pos(cover, None, 0, 0, *size, 0x14))
    time.sleep(.25)
    animated_wall, animated_peer = len(frames('wall')), len(frames('peer'))
    fire('animate')
    win.wait(lambda: len(frames('peer')) - animated_peer >= 3, 'shared animation did not tick')
    win.wait(lambda: (f := frames('peer')[animated_peer:]) and f[-1][0] > 0 and f[-1][1] == 0,
             'visible peer never showed the moving scene entirely on the right')
    time.sleep(.75)
    all_mapped()
    animated_peer_draws = len(frames('peer')) - animated_peer
    assert len(frames('wall')) == animated_wall, 'shared animation still drew fully covered wallpaper'
    win.check(set_pos(cover, None, 1, 0, *size, 0x14))
    win.wait(lambda: len(frames('wall')) > animated_wall, 'animation end pose did not repaint on reveal')
    revealed_draws = frames('wall')[animated_wall:]
    assert len(revealed_draws) == 1 and revealed_draws[0][0] > 0 and revealed_draws[0][1] == 0, revealed_draws
    rpc('runs.stop')
    win.wait(lambda: not any(is_window(hwnd) for hwnd in (wall, cover, peer)), 'Run stop left windows')
    return {'wallDrawsBeforeFullCover': before, 'wallDrawsFullyCovered': 0, 'occludedDirtyRequests': 6,
            'visiblePeerDrawsWhileCovered': animated_peer - peer_before, 'peerPresentedPixelsChanged': True,
            'wallDrawsOnIdleReveal': 1, 'wallLatestPixels': tight[0], 'wallAnimationDrawsWhileCovered': 0,
            'peerAnimationDrawsWhileCovered': animated_peer_draws, 'wallAnimationEndPoseOnReveal': True,
            'syntheticWallpaperParent': True}


def verify(binary, folder):
    name = 'DomiroOcclusionSmoke-' + uuid.uuid4().hex
    original = win.open_input_desktop(0, False, 0x0100)
    win.check(original)
    desktop = win.create_desktop(name, None, None, 0, 0x01ff, None)
    processes = []
    old_log = os.environ.get('DOMIRO_OCCLUSION_SMOKE_LOG')
    trace = folder / 'draws.log'
    try:
        win.check(desktop)
        win.check(win.switch_desktop(desktop))
        def launch(*args):
            startup = win.Startup(cb=c.sizeof(win.Startup), desktop='WinSta0\\' + name)
            info = win.ProcessInfo()
            cmd = c.create_unicode_buffer(win.subprocess.list2cmdline([str(arg) for arg in args]))
            win.check(win.create_process(None, cmd, None, None, False, 0, None, None, c.byref(startup), c.byref(info)))
            win.close_handle(info.thread)
            processes.append(info.process)
            return info
        parent_file, result = folder / 'parent.txt', folder / 'result.json'
        script = Path(__file__).resolve()
        launch(sys.executable, script, '--parent', parent_file)
        parent = win.wait(lambda: parent_file.exists() and parent_file.read_text(), 'private wallpaper parent did not start')
        manifest = fixture(folder)
        run = str(uuid.uuid4())
        pipe = rf'\\.\pipe\domiro-{run}'
        os.environ['DOMIRO_OCCLUSION_SMOKE_LOG'] = str(trace)
        app = launch(binary, '--manifest', manifest, '--run', run, '--endpoint', pipe)
        driver = launch(sys.executable, script, '--driver', run, pipe, app.pid, parent, trace, result)
        assert win.wait_process(driver.process, 45000) == 0, 'native driver hung'
        assert result.exists(), 'native driver did not produce a result'
        report = json.loads(result.read_text())
        assert 'error' not in report, report['error']
        assert win.wait_process(app.process, 8000) == 0, 'Run did not stop'
        code = w.DWORD()
        win.check(win.exit_code(app.process, c.byref(code)))
        assert code.value == 0, code.value
        print(json.dumps(report))
    finally:
        win.switch_desktop(original)
        for handle in reversed(processes):
            if win.wait_process(handle, 0) != 0:
                win.terminate(handle, 1)
                win.wait_process(handle, 3000)
            win.close_handle(handle)
        if desktop:
            win.close_desktop(desktop)
        win.close_desktop(original)
        if old_log is None:
            os.environ.pop('DOMIRO_OCCLUSION_SMOKE_LOG', None)
        else:
            os.environ['DOMIRO_OCCLUSION_SMOKE_LOG'] = old_log


if __name__ == '__main__':
    if sys.argv[1:2] == ['--parent']:
        backdrop(Path(sys.argv[2]))
    elif sys.argv[1:2] == ['--driver']:
        import traceback
        try:
            outcome = drive(sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5]), Path(sys.argv[6]))
        except Exception:
            outcome = {'error': traceback.format_exc()}
        Path(sys.argv[7]).write_text(json.dumps(outcome))
    elif len(sys.argv) == 2:
        with tempfile.TemporaryDirectory(prefix='domiro-win-occlusion-smoke-') as temp:
            verify(Path(sys.argv[1]).resolve(strict=True), Path(temp))
    else:
        raise SystemExit(__doc__)
