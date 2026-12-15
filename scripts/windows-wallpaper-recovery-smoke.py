# SPDX-License-Identifier: MIT
"""Run with the instrumented MSVC player built by windows-occlusion-smoke.py.

Tests only on a private desktop, using independent synthetic native parents.
It posts WM_CLOSE only to verified fixture HWNDs, never Explorer, and sends no input.
"""
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import uuid

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('occlusion', Path(__file__).with_name('windows-occlusion-smoke.py'))
occ = importlib.util.module_from_spec(spec)
spec.loader.exec_module(occ)
win, c, w = occ.win, occ.c, occ.w
wait_pipe = win.bind(win.k, 'WaitNamedPipeW', w.BOOL, w.LPCWSTR, w.DWORD)
post_message = win.bind(win.u, 'PostMessageW', w.BOOL, w.HWND, w.UINT, w.WPARAM, w.LPARAM)


def drive(run, pipe, player_pid, parent, trace, replace_request, next_parent_file):
    occ.dpi(-4)

    def rpc(method, params=None, startup=False):
        def connect():
            if not wait_pipe(pipe, 75):
                code = c.get_last_error()
                if code in (2, 121, 231):  # Not listening yet, timed out, or busy.
                    return None
                raise c.WinError(code)
            try:
                return open(pipe, 'r+b', buffering=0)
            except OSError as error:
                if error.errno in (2, 22):  # CRT can map a raced busy pipe to EINVAL.
                    return None
                raise

        connection = connect() if startup else win.wait(connect, f'pipe unavailable: {method}')
        if connection is None:
            return None
        with connection:
            connection.write(json.dumps({'id': 1, 'method': method, 'runId': run,
                                         'params': params or {}}).encode() + b'\n')
            reply = json.loads(connection.readline())
            assert 'result' in reply, reply
            return reply['result']

    def action(name):
        reply = rpc('actions.call', {'name': name, 'arguments': {}})
        return {'executionId': reply['executionId']}

    def action_status(execution, state):
        snapshot = rpc('actions.status', execution)
        return snapshot if snapshot['state'] == state else None

    def frames(surface):
        return [tuple(map(int, line.split()[1:])) for line in trace.read_text().splitlines()
                if line.startswith(surface + ' ') and len(line.split()) == 3]

    def pid(hwnd):
        owner = w.DWORD()
        win.check(win.window_thread(hwnd, c.byref(owner)))
        return owner.value

    def close_fixture(hwnd):
        name = c.create_unicode_buffer(128)
        win.check(win.get_class(hwnd, name, len(name)))
        assert name.value == 'Domiro.OcclusionSmoke.Parent' and pid(hwnd) != player_pid
        win.check(post_message(hwnd, 0x0010, 0, 0))  # WM_CLOSE only to the private fixture class

    def wallpaper(owner):
        hwnd = occ.find_child(owner, None, 'Domiro.Player.Scene', 'Domiro')
        return hwnd if hwnd and pid(hwnd) == player_pid else None

    def screen_sample(x, y):
        dc = win.get_dc(None)
        win.check(dc)
        try:
            return win.get_pixel(dc, x, y)
        finally:
            win.release_dc(None, dc)

    initial = win.wait(lambda: rpc('runs.status', startup=True), 'initial Run never reached readiness')
    assert initial['runId'] == run and initial['state'] == 'ready' and 'detachedSurfaces' not in initial
    wall, peer_descriptor = initial['surfaces']
    assert wall['id'] == 'wall' and peer_descriptor['id'] == 'peer'
    old_wall = win.wait(lambda: wallpaper(parent), 'initial wallpaper child missing')
    assert not occ.get_window(old_wall, 3), 'initial wallpaper mounted below another child'
    windows = {}

    @win.ENUM
    def visit(hwnd, _):
        title = c.create_unicode_buffer(128)
        if pid(hwnd) == player_pid and occ.get_title(hwnd, title, len(title)):
            windows[title.value] = hwnd
        return True

    desktop = win.open_input_desktop(0, False, 1)
    win.check(desktop)
    try:
        win.check(win.enum_windows(desktop, visit, 0))
    finally:
        win.close_desktop(desktop)
    peer = windows['Domiro - peer']
    win.check(occ.set_pos(peer, -1, 12, 12, 0, 0, 0x11))
    left_x = wall['width'] // 2 - wall['height'] // 10
    right_x = wall['width'] // 2 + wall['height'] // 3
    sample_y = wall['height'] // 2
    neutral = win.wait(lambda: (pixel := screen_sample(right_x, sample_y)) != 0xffffffff and (pixel,),
                       'initial fixture client could not be sampled')[0]
    assert screen_sample(left_x, sample_y) != 0xffffffff

    pending = action('long-wait')
    assert action_status(pending, 'running')
    old_count = len(frames('wall'))
    close_fixture(parent)
    win.wait(lambda: not occ.is_window(parent), 'fixture parent did not close')

    def lost():
        status = rpc('runs.status')
        assert status['runId'] == run and status['state'] == 'ready', status
        return status if status.get('detachedSurfaces') == ['wall'] else None

    absent = win.wait(lost, 'detached wallpaper still reported live')
    assert absent['surfaces'] == [peer_descriptor] and win.is_visible(peer)
    assert not occ.is_window(old_wall)
    assert action_status(pending, 'running')
    wall_camera = action('wall-tight')
    peer_count = len(frames('peer'))
    result = action('animate')
    win.wait(lambda: action_status(result, 'succeeded'), 'existing Host did not accept the action during loss')
    win.wait(lambda: (data := frames('peer')[peer_count:]) and len(data) > 2 and data[-1][0] > 0 and data[-1][1] == 0,
             'shared scene stopped advancing on visible peer while wallpaper detached')
    time.sleep(.70)  # Ensure the .65 s clip ended without a replacement plane to repaint it.
    assert len(frames('wall')) == old_count, 'detached wallpaper did draw work'
    assert action_status(wall_camera, 'succeeded')
    assert lost() and win.is_visible(peer)

    replace_request.touch()
    next_parent = win.wait(lambda: next_parent_file.exists() and next_parent_file.read_text(), 'replacement fixture not created')
    next_parent = int(next_parent)
    assert next_parent != parent
    new_wall = win.wait(lambda: (hwnd := wallpaper(next_parent)) and win.is_visible(hwnd) and hwnd,
                        'recovery did not show a native child')
    assert new_wall != old_wall and occ.get_ancestor(new_wall, 2) == next_parent, (new_wall, old_wall, next_parent)
    assert not occ.get_window(new_wall, 3), 'recovered wallpaper mounted below another child'

    def restored():
        status = rpc('runs.status')
        assert status['runId'] == run and status['state'] == 'ready'
        return status if 'detachedSurfaces' not in status else None

    assert win.wait(restored, 'replacement not reported as present')['surfaces'] == initial['surfaces']
    assert action_status(pending, 'running') and action_status(result, 'succeeded')
    assert win.is_visible(peer) and windows['Domiro - peer'] == peer
    wall_frames = frames('wall')[old_count:]
    assert len(wall_frames) == 1 and wall_frames[0][0] > 0 and wall_frames[0][1] == 0, wall_frames
    # The current tight camera and final right-side pose must be visible in
    # DWM's presented desktop, not merely reported as a completed frame.
    win.wait(lambda: screen_sample(right_x, sample_y) not in (neutral, 0xffffffff), 'replacement did not present current native pixels')

    # No second replacement: ensure bounded fail-closed shutdown, without
    # injecting stop or presenting the wallpaper as a regular/topmost window.
    before_timeout = time.monotonic()
    close_fixture(next_parent)
    assert win.wait(lost, 'second loss was not reported')['surfaces'] == [peer_descriptor]
    win.wait(lambda: not occ.is_window(peer) and not occ.is_window(new_wall), 'unrecoverable loss did not stop the Run')
    elapsed = time.monotonic() - before_timeout
    assert 4.5 <= elapsed <= 7.0, elapsed
    return {'sameRun': run, 'retainedActionExecution': pending['executionId'], 'nativeChildReplaced': True,
            'peerKeptWorking': True, 'nativeRecoveredPosePixels': True, 'wallDrawsWhileDetached': 0,
            'timeoutSeconds': round(elapsed, 2), 'syntheticParentsOnly': True}


def verify(binary, folder):
    original = win.open_input_desktop(0, False, 0x0100)
    win.check(original)
    name = 'DomiroOcclusionSmoke-Recovery-' + uuid.uuid4().hex
    desktop = win.create_desktop(name, None, None, 0, 0x01ff, None)
    children = []
    inherited = os.environ.get('DOMIRO_OCCLUSION_SMOKE_LOG')
    script, fixture = Path(__file__).resolve(), Path(occ.__file__).resolve()
    trace = folder / 'draws.log'
    os.environ['DOMIRO_OCCLUSION_SMOKE_LOG'] = str(trace)
    try:
        win.check(desktop)
        win.check(win.switch_desktop(desktop))

        def launch(*args):
            startup = win.Startup(cb=c.sizeof(win.Startup), desktop='WinSta0\\' + name)
            info = win.ProcessInfo()
            cmd = c.create_unicode_buffer(subprocess.list2cmdline([str(arg) for arg in args]))
            win.check(win.create_process(None, cmd, None, None, False, 0, None, None, c.byref(startup), c.byref(info)))
            win.close_handle(info.thread)
            children.append(info.process)
            return info

        manifest = occ.fixture(folder)
        data = json.loads(manifest.read_text())
        data['display']['surfaces'] = [row for row in data['display']['surfaces'] if row['id'] != 'cover']
        data['viewports'] = [row for row in data['viewports'] if row['id'] != 'cover']
        data['tools'].append({'name': 'long-wait', 'description': '', 'durationMs': 120000,
                              'inputSchema': {'type': 'object', 'additionalProperties': False}})
        manifest.write_text(json.dumps(data))

        def player(run):
            endpoint = rf'\\.\pipe\domiro-{run}'
            return launch(binary, '--manifest', manifest, '--run', run, '--endpoint', endpoint), endpoint

        startup_failure, _ = player(str(uuid.uuid4()))
        assert win.wait_process(startup_failure.process, 8000) == 0, 'startup did not fail without a recognized plane'
        code = w.DWORD()
        win.check(win.exit_code(startup_failure.process, c.byref(code)))
        assert code.value != 0, 'no-plane startup falsely succeeded'

        parent_file, replacement_file = folder / 'parent.txt', folder / 'replacement.txt'
        replace_request, result = folder / 'replace', folder / 'result.json'
        launch(sys.executable, fixture, '--parent', parent_file)
        parent = win.wait(lambda: parent_file.exists() and parent_file.read_text(), 'initial fixture parent did not start')
        run = str(uuid.uuid4())
        app, endpoint = player(run)
        driver = launch(sys.executable, script, '--driver', run, endpoint, app.pid, parent,
                        trace, replace_request, replacement_file, result)
        win.wait(lambda: replace_request.exists() or result.exists(), 'driver did not observe initial parent loss')
        if replace_request.exists():
            launch(sys.executable, fixture, '--parent', replacement_file)
        assert win.wait_process(driver.process, 20000) == 0, 'driver timed out'
        payload = json.loads(result.read_text())
        assert 'error' not in payload, payload['error']
        assert win.wait_process(app.process, 8000) == 0
        win.check(win.exit_code(app.process, c.byref(code)))
        assert code.value != 0, 'unrecoverable wallpaper loss did not fail closed'
        print(json.dumps(payload))
    finally:
        win.switch_desktop(original)
        for handle in reversed(children):
            if win.wait_process(handle, 0) != 0:
                win.terminate(handle, 1)
                win.wait_process(handle, 3000)
            win.close_handle(handle)
        if desktop:
            win.close_desktop(desktop)
        win.close_desktop(original)
        if inherited is None:
            os.environ.pop('DOMIRO_OCCLUSION_SMOKE_LOG', None)
        else:
            os.environ['DOMIRO_OCCLUSION_SMOKE_LOG'] = inherited


if __name__ == '__main__':
    if sys.argv[1:2] == ['--driver']:
        import traceback
        try:
            report = drive(sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5]),
                           *map(Path, sys.argv[6:9]))
        except Exception:
            report = {'error': traceback.format_exc()}
        Path(sys.argv[9]).write_text(json.dumps(report))
    elif len(sys.argv) == 2:
        with tempfile.TemporaryDirectory(prefix='domiro-win-wallpaper-recovery-') as temp:
            verify(Path(sys.argv[1]).resolve(strict=True), Path(temp))
    else:
        raise SystemExit(__doc__)
