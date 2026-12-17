# SPDX-License-Identifier: MIT
"""python scripts/windows-model-lifetime-smoke.py <domiro-player.exe> [bun]

Compiles data with the source AppPack compiler, deletes authoring files, and
runs the caller's private native build. No grants or shared dist writes.
Only the process-owned HWND is moved/sampled; no keyboard or pointer input.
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
spec = importlib.util.spec_from_file_location('win_smoke', Path(__file__).with_name('windows-overlay-routing-smoke.py'))
win = importlib.util.module_from_spec(spec)
spec.loader.exec_module(win)
c, w = win.c, win.w
get_client = win.bind(win.u, 'GetClientRect', w.BOOL, w.HWND, c.POINTER(w.RECT))
set_pos = win.bind(win.u, 'SetWindowPos', w.BOOL, w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT)
enum_windows = win.bind(win.u, 'EnumWindows', w.BOOL, win.ENUM, w.LPARAM)
wait_pipe = win.bind(win.k, 'WaitNamedPipeW', w.BOOL, w.LPCWSTR, w.DWORD)
dpi = win.bind(win.u, 'SetProcessDpiAwarenessContext', w.BOOL, w.HANDLE)
is_window = win.bind(win.u, 'IsWindow', w.BOOL, w.HWND)


def package(folder, bun):
    source, pkg = folder / 'authored', folder / 'release'
    source.mkdir()
    pkg.mkdir()

    import runpy
    write_asset = runpy.run_path(str(Path(__file__).with_name('fixture_mesh.py')))['write_asset']
    def write(leaf, value):
        write_asset(source / leaf, value)

    identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    write('square.mesh', {'format': 'domiro.mesh/1', 'vertices': [
        {'id': f'v{i}', 'position': [x, y, 0], 'weights': {'root': 1}}
        for i, (x, y) in enumerate([(-.48, -.48), (.48, -.48), (.48, .48), (-.48, .48)])],
        'faces': [{'id': 'face', 'corners': [{'vertex': f'v{i}', 'uv': [int(i in (1, 2)), int(i in (2, 3))]}
                                             for i in range(4)]}]})
    write('square.model.json', {'format': 'domiro.model/1', 'meshes': ['square.mesh']})
    write('stage.scene.json', {'format': 'domiro.scene/1', 'instances': [
        {'id': key, 'model': 'square.model.json', 'transform': {'translation': [x, 0, 0]}}
        for key, x in [('a', -2), ('b', 2)]]})
    write('square.rig.json', {'format': 'domiro.rig/1', 'id': 'square', 'joints': [{'id': 'root', 'parent': None}]})
    write('square.skin.json', {'format': 'domiro.skin/1', 'rig': 'square', 'mesh': 'square.mesh',
                              'modelFromRig': identity, 'inverseBind': {'root': identity}})
    write('rise.clip.json', {'format': 'domiro.clip/1', 'rig': 'square', 'duration': 2.75,
                            'markers': [{'time': 2.25, 'name': 'arrived'}], 'tracks': [{'joint': 'root', 'translation': [
                                {'time': 0, 'value': [0, 0, 0]}, {'time': .30, 'value': [0, 1.5, 0]},
                                {'time': 2.75, 'value': [0, 1.5, 0]}]}]})
    def emit(marker):
        return {'op': 'emit', 'marker': marker}

    bindings = [{'action': 'await-rise', 'marker': 'stale', 'op': 'surface.hide', 'surface': 'screen'},
                {'action': 'hide', 'marker': 'hide', 'op': 'surface.hide', 'surface': 'screen'},
                {'action': 'show', 'marker': 'show', 'op': 'surface.show', 'surface': 'screen'}]
    roots = {'await-rise': {'op': 'sequence', 'children': [
        {'op': 'playUntilMarker', 'instance': 'a', 'clip': 'rise', 'marker': 'arrived', 'timeoutMs': 4500}, emit('stale')]},
             'hide': emit('hide'), 'show': emit('show')}
    for key in ('a', 'b'):
        for state in ('mount', 'unmount'):
            action = f'{state}-{key}'
            roots[action] = emit(action)
            bindings.append({'action': action, 'marker': action, 'op': f'model.{state}', 'instance': key})
    for key, root in roots.items():
        write(f'{key}.action.json', {'format': 'domiro.action/1', 'id': key,
                                     'plan': {'lane': 'background' if key == 'await-rise' else 'foreground',
                                              'root': root, 'channels': []}})
    write('domiro.project.json', {'format': 'domiro.project/1', 'application': {'id': 'lifetime-smoke', 'entryScene': 'stage.scene.json'},
          'deformation': [{'instance': 'a', 'rig': 'square.rig.json', 'skins': [
              {'mesh': 'square.mesh', 'skin': 'square.skin.json'}], 'clips': {'rise': 'rise.clip.json'}}],
          'display': {'surfaces': [{'id': 'screen', 'viewport': 'stage', 'layer': 'regular',
                                    'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 440, 'height': 240}}]},
          'cameras': [{'id': 'wide', 'projection': 'orthographic', 'eye': [0, 0, 8], 'target': [0, 0, 0],
                       'up': [0, 1, 0], 'orthoHeight': 6}],
          'viewports': [{'id': 'stage', 'camera': 'wide'}], 'presentation': {'bindings': bindings},
          'actions': {'sources': [f'{key}.action.json' for key in roots]},
          'mcp': {'tools': [{'name': key, 'action': key, 'description': key,
                            'inputSchema': {'type': 'object', 'additionalProperties': False}} for key in roots]}})
    subprocess.run([bun, '-e', '''
      import {compileScenePackage} from './cli/app-pack.ts';
      import {writeFileSync} from 'node:fs';
      import {join} from 'node:path';
      const [root,out] = process.argv.slice(-2);
      const {files,manifest} = compileScenePackage(root);
      if (manifest.lifecycleModels?.length !== 2) throw Error('missing declared lifetime slots');
      for (const [name, data] of files) writeFileSync(join(out,name), data);
    ''', str(source), str(pkg)], cwd=Path(__file__).resolve().parent.parent, check=True, timeout=30)
    shutil.rmtree(source)
    assert not source.exists()
    return pkg / 'app.manifest.json'


def smoke(binary, folder, bun):
    manifest = package(folder, bun)
    run = str(uuid.uuid4())
    pipe = rf'\\.\pipe\domiro-{run}'
    log_file = folder / 'player.log'
    with log_file.open('wb') as log:
        app = subprocess.Popen([binary, '--manifest', manifest, '--run', run, '--endpoint', pipe], cwd=manifest.parent,
                               stdout=log, stderr=log)
        try:
            def connect():
                assert app.poll() is None, log_file.read_text(errors='replace')
                if not wait_pipe(pipe, 40):
                    code = c.get_last_error()
                    if code in (2, 121, 231):
                        return None
                    raise c.WinError(code)
                try:
                    return open(pipe, 'r+b', buffering=0)
                except OSError as err:
                    if err.errno in (2, 22):
                        return None
                    raise

            def rpc(method, args=None):
                with win.wait(connect, f'Run pipe unavailable: {method}') as stream:
                    stream.write(json.dumps({'id': 1, 'runId': run, 'method': method, 'params': args or {}}).encode() + b'\n')
                    reply = json.loads(stream.readline())
                    assert 'result' in reply, reply
                    return reply['result']

            def action(name):
                return {'executionId': rpc('actions.call', {'name': name, 'arguments': {}})['executionId']}

            def status(execution):
                return rpc('actions.status', execution)

            def scene():
                found = []
                @win.ENUM
                def visit(hwnd, _):
                    owner = w.DWORD()
                    win.window_thread(hwnd, c.byref(owner))
                    if owner.value == app.pid:
                        cls = c.create_unicode_buffer(128)
                        win.get_class(hwnd, cls, len(cls))
                        if cls.value == 'Domiro.Player.Scene':
                            found.append(hwnd)
                    return True
                win.check(enum_windows(visit, 0))
                return found[0] if len(found) == 1 else None

            live = rpc('runs.status')
            assert live['state'] == 'ready' and live['runId'] == run
            hwnd = win.wait(scene, 'native scene HWND missing')
            win.check(set_pos(hwnd, -1, 50, 70, 0, 0, 0x0011))  # no activate/resize
            size = w.RECT()
            win.check(get_client(hwnd, c.byref(size)))
            points = [(-2, 0), (-2, 1.5), (2, 0), (2, 1.5), (0, 1.5)]
            def samples():
                dc = win.get_dc(hwnd)
                win.check(dc)
                try:
                    return tuple(win.get_pixel(dc, round(size.right / 2 + x * size.bottom / 6),
                                                  round(size.bottom / 2 - y * size.bottom / 6)) for x, y in points)
                finally:
                    win.release_dc(hwnd, dc)
            def starting_image():
                a, high_a, b, high_b, bg = colors = samples()
                return colors if 0xffffffff not in colors and a != bg and b != bg and high_a == high_b == bg else None

            original = win.wait(starting_image, 'both shared model occurrences were not present')
            a, _, b, _, bg = original
            action('unmount-b')
            win.wait(lambda: samples() == (a, bg, bg, bg, bg), 'static B did not retire independently')
            action('mount-b')
            win.wait(lambda: samples() == original, 'static B did not remount at its authored pose')
            clip = action('await-rise')
            start = time.monotonic()
            def raised():
                x, h, y, j, base = samples()
                return x == bg and h not in (0xffffffff, bg) and (y, j, base) == (b, bg, bg)
            win.wait(raised, 'camera did not show animated A rising with static B unchanged')
            assert status(clip)['state'] == 'running'
            action('unmount-a')
            win.wait(lambda: samples() == (bg, bg, b, bg, bg), 'retired A remained in the native view or modified B')
            action('mount-a')
            win.wait(lambda: samples() == original, 'remounted A reused old pose or modified B')
            terminal = win.wait(lambda: (s := status(clip))['state'] != 'running' and s, 'retired clip never settled')
            assert terminal['state'] == 'cancelled', terminal
            # Past the old authored marker and clip end, no stale follow-on
            # surface.hide may execute against the live scene.
            time.sleep(max(0, 3.05 - (time.monotonic() - start)))
            assert win.is_visible(hwnd) and scene() == hwnd and samples() == original
            assert status(clip) == terminal and rpc('runs.status')['runId'] == run
            action('hide')
            win.wait(lambda: not win.is_visible(hwnd), 'normal surface marker was lost in lifecycle mode')
            action('show')
            win.wait(lambda: win.is_visible(hwnd) and samples() == original, 'FIFO show changed retained scene or did not dispatch')
            assert rpc('runs.stop')['state'] == 'stopping'
            assert app.wait(timeout=8) == 0, log_file.read_text(errors='replace')
            assert not is_window(hwnd)
            print(json.dumps({'authoredSourceDeleted': True, 'actualHwnd': True, 'staticLifetime': True,
                              'retiredWhileAwaitingClip': terminal['state'], 'remountFreshPose': True,
                              'sharedAssetPeerStable': True, 'surfaceMarkersInLifecycleMode': True}))
        finally:
            if app.poll() is None:
                app.kill()
                app.wait(timeout=8)


if __name__ == '__main__':
    if sys.platform != 'win32' or not 2 <= len(sys.argv) <= 3:
        raise SystemExit(__doc__)
    dpi(-4)
    with tempfile.TemporaryDirectory(prefix='domiro-win-lifetime-') as temp:
        smoke(Path(sys.argv[1]).resolve(strict=True), Path(temp), sys.argv[2] if len(sys.argv) == 3 else 'bun')
