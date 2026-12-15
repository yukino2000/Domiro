"""Compare pure and mixed observations of a real drag on a never-switched desktop.

python -B scripts/windows-grab-observer.py CLI PLAYER ZIG
The staged CLI must have a JS engine catalogue in its bin directory and Bun
must be on PATH. The data-only package provides a real grab. Add isolated,
digest-pinned test bindings directly so no author grants are needed.
"""
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import time

here = Path(__file__).resolve().parent
private = runpy.run_path(str(here/'windows-card-smoke.py'))
win = runpy.run_path(str(here/'windows-overlay-routing-smoke.py'))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def js_component(cli):
    return Path(subprocess.check_output([
        'bun', '--no-env-file', '-e', '''
        import { join } from 'node:path';
        import { selectEngine } from './cli/engine-store.ts';
        import { behaviorComponentFile } from './cli/release-behavior.ts';
        console.log(join(selectEngine(process.argv[1], 'js'), behaviorComponentFile));
        ''', str(cli.parent)
    ], cwd=here.parent, encoding='utf-8', timeout=330).strip())


def put(path, data):
    path.write_text(json.dumps(data), encoding='utf8')


def exercise(app, readers):
    kind = 'native' if 'native' in readers else 'script'
    with private['private_run'](app, kind=kind) as (rpc, owned, status):
        hwnd = private['wait'](lambda: owned().get('Domiro.Player.Scene'))
        rect = w.RECT()
        assert c.windll.user32.GetClientRect(w.HWND(hwnd), c.byref(rect))
        x, y, shift = rect.right//2, rect.bottom//2, rect.right//8

        def observations(n):
            events = rpc('runs.connect', {'after': 0})['events']
            rows = {k: [e['payload']['x'] for e in events if e['type'] == 'position.'+k] for k in readers}
            return rows if all(len(v) >= n for v in rows.values()) else None

        def pointer(msg, px, pressed):
            result = c.c_size_t()
            assert win['send_message_timeout'](hwnd, msg, pressed, px | (y << 16), 2, 2000, c.byref(result))

        try:
            initial = private['wait'](lambda: observations(1))
        except AssertionError as err:
            log = app.parent/(app.name+'.player.log')
            raise AssertionError((readers, log.read_text(errors='replace'), rpc('runs.connect', {'after': 0}))) from err
        assert all(v == [0] for v in initial.values()), initial
        # Click the rendered object, not the application window's drag region.
        time.sleep(.2)
        for i, (start, end) in enumerate(((x, x+shift), (x+shift, x)), 2):
            pointer(0x201, start, 1)
            pointer(0x200, end, 1)
            samples = private['wait'](lambda: observations(i))
            pointer(0x202, end, 0)
        assert all(len(v) == 3 and v[1] > 0 and abs(v[2]) < 1e-6 for v in samples.values()), samples
        assert len({tuple(v) for v in samples.values()}) == 1, samples
        print(status['kind'], samples)
        return next(iter(samples.values()))


def scenario(root, cli, player, zig):
    component = js_component(cli)
    project, base = root/'src', root/'base'
    subprocess.run([cli, 'init', project], check=True, stdout=subprocess.DEVNULL)
    marker = project/'domiro.project.json'
    data = json.loads(marker.read_bytes())
    model = 'desk-01'
    data['interaction'] = {'grabs': [{'instance': model, 'mesh': 'meshes/desk.mesh.json', 'face': 'front', 'mode': 'static'}]}
    put(marker, data)
    subprocess.run([cli, 'build', '--project', project, '--output', base], check=True, stdout=subprocess.DEVNULL)
    shutil.rmtree(project)
    dll = root/'native-frame-0.dll'
    subprocess.run([zig, 'cc', '-target', 'x86_64-windows-gnu', '-shared', '-O2', '-std=c11',
                    '-DDOMIRO_FRAME_BUILD_MODULE', '-I', here.parent/'native-behavior/include',
                    here/'windows-grab-observer.c', '-o', dll], check=True,
                   env=dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(root/'cache'), ZIG_LOCAL_CACHE_DIR=str(root/'local')))
    shape = {'type': 'object', 'properties': {'x': {'type': 'number'}}, 'required': ['x'], 'additionalProperties': False}
    traces = []
    for readers in [('native',), ('js',), ('native', 'js')]:
        app = shutil.copytree(base, root/'-'.join(readers))
        shutil.copyfile(player, app/'domiro-player.exe')
        manifest = app/'app.manifest.json'
        doc = json.loads(manifest.read_bytes())
        doc['behaviorModels'] = [{'id': model, 'translation': [0, 0, 0], 'triangleOffset': 0, 'triangleCount': 12}]
        doc['events'] = [{'type': 'position.'+k, 'scope': 'current-user', 'visibility': 'public', 'description': k,
                          'publisher': {'program': model, **({'runtime': k} if k == 'native' else {})},
                          'payloadSchema': shape} for k in readers]
        if 'native' in readers:
            shutil.copyfile(dll, app/dll.name)
            doc['nativeFrame'] = {'format': 'domiro.app.native-frame/1', 'modules': [
                {'model': model, 'refs': [], 'library': dll.name, 'sha256': digest(dll), 'capabilities': {'positions': 'read'}}]}
        if 'js' in readers:
            shutil.copyfile(component, app/'domiro-behavior-runtime.dll')
            source = app/'behavior.source.json'
            put(source, {'format': 'domiro.behavior.input/1', 'releaseId': 'a'*64,
                         'scene': {'models': [{'id': model, 'position': [0, 0, 0]}]},
                         'fixedStep': {'dt': 1/60, 'steps': 1}, 'behaviors': [
                             {'model': model, 'label': 'read.js', 'refs': [],
                              'capabilities': {'positions': 'read', 'events': [], 'actions': []},
                              'source': '''self => { let last; return scene => {
                                  const [[x]] = scene.readPositions([self]);
                                  if (x !== last && scene.event.publish('position.js', {x})) last = x;
                              }; }'''}]})
            doc['behavior'] = {'format': 'domiro.app.behavior/1', 'source': source.name,
                               'sha256': digest(source), 'componentSha256': digest(component)}
        if 'native' in readers:
            module = doc['nativeFrame']['modules'][0]
            caps = module.pop('capabilities')
            put(manifest, doc)
            denied = subprocess.run([app/'domiro-player.exe', '--check-manifest', manifest], capture_output=True)
            assert denied.returncode and b'grab' in denied.stderr, denied.stderr
            module['capabilities'] = caps
        put(manifest, doc)
        checked = json.loads(subprocess.check_output([app/'domiro-player.exe', '--check-manifest', manifest]))
        assert checked['nativeFrameBindings'] == 1
        traces.append(exercise(app, readers))
    assert traces[0] == traces[1] == traces[2], traces


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit('usage: windows-grab-observer.py CLI PLAYER ZIG')
    with tempfile.TemporaryDirectory(prefix='domiro-grab-observer-') as temp:
        scenario(Path(temp), *(Path(x).resolve(strict=True) for x in sys.argv[1:]))
