# SPDX-License-Identifier: MIT
"""python scripts/windows-clip-transport-smoke.py <domiro.exe>

Use a current CLI with matching player/host/render siblings. Builds a public
package in a temporary directory and deletes its authored sources. Only the
private desktop and test-owned HWNDs are used; no keyboard or pointer input.
"""
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import uuid

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('lifetime', Path(__file__).with_name('windows-model-lifetime-smoke.py'))
life = importlib.util.module_from_spec(spec)
spec.loader.exec_module(life)
win, c, w = life.win, life.c, life.w
MARKER = 2.9
TIMEOUT = 1600
SCHEMA = {'type': 'object', 'additionalProperties': False}


def package(cli, folder):
    source, output = folder / 'authored', folder / 'app'
    source.mkdir()

    import runpy
    write_asset = runpy.run_path(str(Path(__file__).with_name('fixture_mesh.py')))['write_asset']
    def write(leaf, value):
        write_asset(source / leaf, value)

    identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    write('square.mesh', {'format': 'domiro.mesh/1', 'vertices': [
        {'id': f'v{i}', 'position': [x, y, 0], 'weights': {'root': 1}}
        for i, (x, y) in enumerate([(-.3, -.3), (.3, -.3), (.3, .3), (-.3, .3)])],
        'faces': [{'id': 'face', 'corners': [{'vertex': f'v{i}', 'uv': [int(i in (1, 2)), int(i in (2, 3))]}
                                             for i in range(4)]}]})
    write('square.model.json', {'format': 'domiro.model/1', 'meshes': ['square.mesh']})
    write('stage.scene.json', {'format': 'domiro.scene/1', 'instances': [
        {'id': name, 'model': 'square.model.json', 'transform': {'translation': [x, 0, 0]}}
        for name, x in [('a', -2), ('b', 2)]]})
    write('square.rig.json', {'format': 'domiro.rig/1', 'id': 'square', 'joints': [{'id': 'root', 'parent': None}]})
    write('square.skin.json', {'format': 'domiro.skin/1', 'rig': 'square', 'mesh': 'square.mesh',
                              'modelFromRig': identity, 'inverseBind': {'root': identity}})
    write('rise.clip.json', {'format': 'domiro.clip/1', 'rig': 'square', 'duration': 3.8,
                            'markers': [{'time': .9, 'name': 'skipped-authored'}, {'time': MARKER, 'name': 'arrival'}],
                            'tracks': [{'joint': 'root', 'translation': [{'time': t, 'value': [0, y, 0]}
                                for t, y in [(0, 0), (.24, .8), (.75, .8), (1.05, 1.65), (1.35, 1.65),
                                             (2.65, 2.5), (3.8, 2.5)]]}]})

    def emit(marker):
        return {'op': 'emit', 'marker': marker}

    ops = {'pause': ('pause', {}), 'resume': ('resume', {}), 'seek-before': ('seek', {'seconds': 1.1}),
           'seek-past': ('seek', {'seconds': 3.35}), 'faster': ('rate', {'rate': 4})}
    roots = {name: emit(name) for name in ops}
    waits = {'wait-arrival': 6500, 'wait-timeout': TIMEOUT}
    for name, ms in waits.items():
        roots[name] = {'op': 'sequence', 'children': [
            {'op': 'playUntilMarker', 'instance': 'a', 'clip': 'rise', 'marker': 'arrival', 'timeoutMs': ms},
            emit('crossed')]}
    for name, root in roots.items():
        write(f'{name}.action.json', {'format': 'domiro.action/1', 'id': name,
                                      'plan': {'lane': 'background' if name in waits else 'foreground',
                                               'root': root, 'channels': []}})
    write('domiro.project.json', {'format': 'domiro.project/1',
          'application': {'id': 'clip-transport-smoke', 'entryScene': 'stage.scene.json'},
          'deformation': [{'instance': 'a', 'rig': 'square.rig.json', 'skins': [
              {'mesh': 'square.mesh', 'skin': 'square.skin.json'}], 'clips': {'rise': 'rise.clip.json'}}],
          'display': {'surfaces': [{'id': 'screen', 'viewport': 'stage', 'layer': 'regular',
                                    'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 480, 'height': 300}}]},
          'cameras': [{'id': 'wide', 'projection': 'orthographic', 'eye': [0, 0, 8], 'target': [0, 0, 0],
                       'up': [0, 1, 0], 'orthoHeight': 7}],
          'viewports': [{'id': 'stage', 'camera': 'wide'}],
          'presentation': {'bindings': [{'action': name, 'marker': name, 'instance': 'a', 'clip': 'rise',
                                         'op': 'animation.' + operation, **values}
                                        for name, (operation, values) in ops.items()]},
          'actions': {'sources': [f'{name}.action.json' for name in roots]},
          'mcp': {'tools': [{'name': name, 'action': name, 'description': name, 'inputSchema': SCHEMA} for name in roots]},
          'events': {'public': [{'type': 'clip.crossed' if name == 'wait-arrival' else 'clip.unexpected',
                                 'description': 'Only the explicit action continuation is published',
                                 'visibility': 'public', 'scope': 'current-user', 'payloadSchema': SCHEMA,
                                 'publisher': {'action': name, 'marker': 'crossed'}, 'payload': {}} for name in waits]}})
    built = subprocess.run([cli, 'build', '--project', source, '--output', output], cwd=folder,
                           capture_output=True, text=True, encoding='utf-8', timeout=40)
    assert built.returncode == 0, (built.stdout, built.stderr)
    shutil.rmtree(source)
    assert not source.exists()
    return output / 'app.manifest.json'


class Scene:
    def __init__(self, app, folder, run):
        self.run, self.app = run, app
        self.pipe = rf'\\.\pipe\domiro-{run}'
        self.log = folder / 'player.log'
        assert self.rpc('runs.status')['state'] == 'ready'
        self.hwnd = win.wait(self.find_hwnd, 'native scene HWND missing')
        win.check(life.set_pos(self.hwnd, -1, 50, 70, 0, 0, 0x0011))  # only our HWND; do not activate
        size = w.RECT()
        win.check(life.get_client(self.hwnd, c.byref(size)))
        self.size = (size.right, size.bottom)
        start = win.wait(self.rest_pose, 'native rest pose not visible')
        self.peer = start[1]

    def connect(self):
        assert self.app.poll() is None, self.log.read_text(errors='replace')
        if not life.wait_pipe(self.pipe, 40):
            code = c.get_last_error()
            if code in (2, 121, 231):
                return None
            raise c.WinError(code)
        try:
            return open(self.pipe, 'r+b', buffering=0)
        except OSError as error:
            if error.errno in (2, 22):
                return None
            raise

    def rpc(self, method, params=None):
        with win.wait(self.connect, f'Run pipe unavailable: {method}') as stream:
            stream.write(json.dumps({'id': 1, 'runId': self.run, 'method': method, 'params': params or {}}).encode() + b'\n')
            reply = json.loads(stream.readline())
        assert 'result' in reply, reply
        return reply['result']

    def action(self, name):
        return self.rpc('actions.call', {'name': name, 'arguments': {}})['executionId']

    def status(self, execution):
        return self.rpc('actions.status', {'executionId': execution})

    def clock(self, instance='a'):
        return self.rpc('runs.status', {'playback': {'instance': instance, 'clip': 'rise'}})['playback']

    def marks(self, execution):
        return [row['marker'] for row in self.rpc('runs.watch', {'after': 0})['events']
                if row.get('executionId') == execution and row['type'] == 'execution.marker']

    def public(self):
        return self.rpc('runs.connect', {'after': 0})['events']

    def find_hwnd(self):
        found = []
        @win.ENUM
        def visit(hwnd, _):
            owner = w.DWORD()
            win.window_thread(hwnd, c.byref(owner))
            if owner.value == self.app.pid:
                cls = c.create_unicode_buffer(128)
                win.get_class(hwnd, cls, len(cls))
                if cls.value == 'Domiro.Player.Scene' and win.is_visible(hwnd):
                    found.append(hwnd)
            return True
        win.check(life.enum_windows(visit, 0))
        return found[0] if len(found) == 1 else None

    def pixels(self):
        width, height = self.size
        dc = win.get_dc(self.hwnd)
        win.check(dc)
        try:
            scale = height / 7
            bg = win.get_pixel(dc, width // 2, height // 2)
            traces = [tuple(win.get_pixel(dc, round(width / 2 + x * scale), y)
                            for y in range(3, height - 3, 2)) for x in (-2, 2)]
        finally:
            win.release_dc(self.hwnd, dc)
        assert bg != 0xffffffff and all(0xffffffff not in row for row in traces), 'cannot read native client pixels'
        return traces[0], traces[1], bg

    def at(self, pixels, world_y):
        width, height = self.size
        index = round((height / 2 - world_y * height / 7 - 3) / 2)
        return pixels[index]

    def rest_pose(self):
        a, b, bg = self.pixels()
        return (a, b) if self.at(a, 0) != bg and self.at(b, 0) != bg and self.at(a, 1.65) == bg else None

    def pose(self, height, not_height):
        a, b, bg = self.pixels()
        assert b == self.peer, 'geometry of untargeted B changed'
        return a if self.at(a, height) != bg and self.at(a, not_height) == bg else None

    def paused(self, name):
        execution = self.action(name)
        win.wait(lambda: self.pose(.8, 0), 'clip did not rise in HWND pixels')
        self.action('pause')
        return execution

    def silent(self, execution):
        assert self.status(execution)['state'] == 'running', 'wait completed without crossing its authored marker'
        assert self.marks(execution) == [] and self.public() == [], 'silent transport published a skipped marker'

    def stable_pose(self, height, not_height, duration):
        previous, since = None, 0

        def settled():
            nonlocal previous, since
            picture = self.pose(height, not_height)
            now = time.monotonic()
            if picture != previous:
                previous, since = picture, now
            return picture if picture and now - since >= .12 else None

        expected = win.wait(settled, 'missing settled native pose before freeze check')
        end = time.monotonic() + duration
        while time.monotonic() < end:
            assert self.pose(height, not_height) == expected, 'paused native pixels moved'
            time.sleep(.06)
        return expected


def scenario(scene, mode):
    start = time.monotonic()
    e = scene.paused('wait-timeout' if mode == 'timeout' else 'wait-arrival')
    if mode == 'timeout':
        scene.stable_pose(.8, 0, .25)
        scene.silent(e)
        final = win.wait(lambda: (v := scene.status(e))['state'] != 'running' and v, 'paused wait did not time out')
        wall_ms = round((time.monotonic() - start) * 1000)
        assert final['state'] == 'failed' and TIMEOUT <= wall_ms <= TIMEOUT + 700, (wall_ms, final)
        assert final['finishedAtMs'] - final['startedAtMs'] == TIMEOUT, final
        assert scene.marks(e) == [] and scene.public() == []
        return {'case': mode, 'wallMs': wall_ms, 'hostElapsedMs': TIMEOUT}

    if mode == 'crossing':
        # Wait longer than either marker's unpaused timestamp, including the awaited marker.
        frozen = scene.stable_pose(.8, 0, MARKER + .12)
        clock = scene.clock()
        assert clock['paused'] and not clock['loop'] and clock['rate'] == 1 and clock['duration'] == 3.8, clock
        assert 0 < clock['seconds'] < .9 and scene.clock('b') is None
        scene.silent(e)
        scene.action('seek-before')
        sought = scene.stable_pose(1.65, .8, .16)
        assert sought != frozen
        assert scene.clock()['seconds'] == 1.1
        scene.silent(e)
        scene.action('faster')
        win.wait(lambda: scene.clock()['rate'] == 4, 'speed not applied to paused clock')
        assert scene.clock()['seconds'] == 1.1 and scene.clock()['paused']
        resumed = time.monotonic()
        scene.action('resume')
        final = win.wait(lambda: (v := scene.status(e))['state'] != 'running' and v, 'resumed clip did not reach the marker')
        resume_ms = round((time.monotonic() - resumed) * 1000)
        assert final['state'] == 'succeeded' and 200 <= resume_ms <= 1350, (resume_ms, final)
        win.wait(lambda: scene.pose(2.5, 1.65), 'native clip did not move on resume')
        assert scene.marks(e) == ['crossed'], scene.marks(e)
        public = scene.public()
        assert len(public) == 1 and public[0]['type'] == 'clip.crossed' and public[0]['payload'] == {}, public
        return {'case': mode, 'pauseBeyondMarker': True, 'seekMovedPausedPixels': True, 'rate': 4,
                'resumeToAuthoredEmitMs': resume_ms, 'publicEvents': ['clip.crossed']}

    scene.action('seek-past')
    scene.stable_pose(2.5, .8, .20)
    scene.silent(e)
    scene.action('faster')
    scene.action('resume')
    final = win.wait(lambda: (v := scene.status(e))['state'] != 'running' and v, 'unhit clip end did not settle')
    elapsed = final['finishedAtMs'] - final['startedAtMs']
    assert final['state'] == 'failed' and elapsed < 3500, final  # 6500 ms timeout was not the cause.
    assert scene.marks(e) == [] and scene.public() == []
    assert scene.clock() is None, 'completed clip still reported as playing'
    return {'case': mode, 'seekMovedPausedPixels': True, 'unhitEndFailed': True, 'hostElapsedMs': elapsed}


def run_case(manifest, folder, mode):
    folder.mkdir()
    run = str(uuid.uuid4())
    pipe = rf'\\.\pipe\domiro-{run}'
    with (folder / 'player.log').open('wb') as log:
        app = subprocess.Popen([manifest.parent / 'domiro-player.exe', '--manifest', manifest, '--run', run,
                                '--endpoint', pipe], cwd=manifest.parent, stdout=log, stderr=log)
        try:
            scene = Scene(app, folder, run)
            outcome = scenario(scene, mode)
            assert scene.find_hwnd() == scene.hwnd and scene.pixels()[1] == scene.peer
            assert scene.rpc('runs.stop')['state'] == 'stopping'
            assert app.wait(timeout=8) == 0
            assert not life.is_window(scene.hwnd)
            return {**outcome, 'nativePeerUnchanged': True, 'sourceDeleted': True}
        finally:
            if app.poll() is None:
                app.kill()
                app.wait(timeout=8)


def isolated(manifest, folder):
    name = 'DomiroClipTransport-' + uuid.uuid4().hex
    original = win.open_input_desktop(0, False, 0x0100)
    win.check(original)
    desktop = win.create_desktop(name, None, None, 0, 0x01ff, None)
    process = win.ProcessInfo()
    try:
        win.check(desktop)
        win.check(win.switch_desktop(desktop))
        startup = win.Startup(cb=c.sizeof(win.Startup), desktop='WinSta0\\' + name)
        args = c.create_unicode_buffer(subprocess.list2cmdline([sys.executable, str(Path(__file__).resolve()),
                                                                '--private-driver', str(manifest), str(folder)]))
        win.check(win.create_process(None, args, None, None, False, 0, None, None, c.byref(startup), c.byref(process)))
        assert win.wait_process(process.process, 45000) == 0, 'private clip transport test timed out'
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
    if len(sys.argv) == 4 and sys.argv[1] == '--private-driver':
        life.dpi(-4)
        manifest, folder = map(Path, sys.argv[2:])
        for mode in ('crossing', 'unhit-end', 'timeout'):
            print(json.dumps(run_case(manifest, folder / mode, mode)), flush=True)
    elif len(sys.argv) == 2:
        with tempfile.TemporaryDirectory(prefix='domiro-clip-transport-') as temp:
            folder = Path(temp)
            raise SystemExit(isolated(package(Path(sys.argv[1]).resolve(strict=True), folder), folder))
    else:
        raise SystemExit(__doc__)
