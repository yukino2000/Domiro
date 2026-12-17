# SPDX-License-Identifier: MIT
"""python scripts/windows-local-tint-smoke.py <domiro.exe>

Use a CLI with matching native siblings. Build in a temp directory, delete
sources, and sample only test-owned HWND pixels on a private Win32 desktop.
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
spec = importlib.util.spec_from_file_location('transport', Path(__file__).with_name('windows-clip-transport-smoke.py'))
transport = importlib.util.module_from_spec(spec)
spec.loader.exec_module(transport)
win, life, c, w = transport.win, transport.life, transport.c, transport.w


def build(cli, folder):
    source, output = folder / 'authored', folder / 'app'
    source.mkdir()

    import runpy
    write_asset = runpy.run_path(str(Path(__file__).with_name('fixture_mesh.py')))['write_asset']
    def write(leaf, value):
        write_asset(source / leaf, value)

    for name, rgba, mode in [('shared', [.8, .8, .8, .5], 'blend'),
                             ('fixed', [.05, .24, .8, 1], 'opaque'),
                             ('dark', [.06, .06, .06, 1], 'opaque'),
                             ('light', [.57, .57, .57, 1], 'opaque')]:
        write(name + '.mat.json', {'format': 'domiro.material/1', 'baseColorFactor': rgba, 'alphaMode': mode})
    vertices, faces = [], []

    def quad(name, x0, x1, y0, y1, z):
        corners = []
        for index, (x, y) in enumerate(((x0, y0), (x1, y0), (x1, y1), (x0, y1))):
            vertex = f'{name}-{index}'
            vertices.append({'id': vertex, 'position': [x, y, z]})
            corners.append({'vertex': vertex, 'uv': [0, 0]})
        faces.append({'id': name, 'material': f'{name}.mat.json', 'corners': corners})

    # The upper strips show each backing without the blend face; the two
    # lower probes on the same blend face measure backing light transmitted.
    quad('dark', -.84, 0, .1, 1.25, -.15)
    quad('light', 0, .84, .1, 1.25, -.15)
    quad('shared', -.84, .84, .1, .85, 0)
    quad('fixed', -.84, .84, -.85, -.1, 0)
    write('quad.mesh', {'format': 'domiro.mesh/1', 'vertices': vertices, 'faces': faces})
    write('pair.model.json', {'format': 'domiro.model/1', 'meshes': ['quad.mesh']})
    write('stage.scene.json', {'format': 'domiro.scene/1', 'instances': [
        {'id': instance, 'model': 'pair.model.json', 'transform': {'translation': [x, 0, 0]}}
        for instance, x in [('a', -1.45), ('b', 1.45)]]})
    bindings = []
    for action, fields in [('tint', {'rgb': [1, 0, 0]}), ('clear', {'clear': True})]:
        write(f'{action}.action.json', {'format': 'domiro.action/1', 'id': action,
                                       'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': action}}})
        bindings.append({'action': action, 'marker': action, 'op': 'material.tint', 'instance': 'a',
                         'material': 'shared.mat.json', **fields})
    write('domiro.project.json', {'format': 'domiro.project/1',
          'application': {'id': 'local-tint-smoke', 'entryScene': 'stage.scene.json'},
          'display': {'surfaces': [{'id': 'screen', 'viewport': 'stage', 'layer': 'regular',
                                    'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 480, 'height': 300}}]},
          'cameras': [{'id': 'view', 'projection': 'orthographic', 'eye': [0, 0, 8],
                       'target': [0, 0, 0], 'up': [0, 1, 0], 'orthoHeight': 4}],
          'viewports': [{'id': 'stage', 'camera': 'view'}], 'presentation': {'bindings': bindings},
          'actions': {'sources': [f'{item["action"]}.action.json' for item in bindings]},
          'mcp': {'tools': [{'name': name, 'action': name, 'description': name,
                            'inputSchema': {'type': 'object', 'additionalProperties': False}} for name in ('tint', 'clear')]}})
    built = subprocess.run([cli, 'build', '--project', source, '--output', output], cwd=folder,
                           capture_output=True, encoding='utf-8', timeout=40)
    assert built.returncode == 0, (built.stdout, built.stderr)
    shutil.rmtree(source)
    assert not source.exists()
    return output / 'app.manifest.json'


def srgb_to_linear(byte):
    value = byte / 255
    return value / 12.92 if value <= .04045 else ((value + .055) / 1.055) ** 2.4


def transmission(occurrence):
    dark, light, _, bare_dark, bare_light = occurrence
    # Contrast cancels the blend face's own color. This observes blending
    # through native RGB rather than pretending GDI reads an alpha channel.
    def delta(a, b):
        return srgb_to_linear(b[1]) - srgb_to_linear(a[1])
    backing = delta(bare_dark, bare_light)
    assert backing > .1, occurrence
    return delta(dark, light) / backing


class TintScene(transport.Scene):
    def pixels(self):
        width, height = self.size
        dc = win.get_dc(self.hwnd)
        win.check(dc)
        try:
            def rgb(x, y):
                pixel = win.get_pixel(dc, round(width / 2 + x * height / 4), round(height / 2 - y * height / 4))
                assert pixel != 0xffffffff, 'cannot sample test-owned HWND'
                return tuple((pixel >> shift) & 255 for shift in (0, 8, 16))

            probes = ((-.4, .5), (.4, .5), (0, -.45), (-.4, 1.08), (.4, 1.08))
            return tuple(tuple(rgb(center + x, y) for x, y in probes) for center in (-1.45, 1.45))
        finally:
            win.release_dc(self.hwnd, dc)

    def rest_pose(self):
        a, b = self.pixels()
        return (a, b) if a == b and a[2][2] > a[2][1] + 40 and a[1][1] > a[0][1] else None


def exercise(manifest, folder):
    run = str(uuid.uuid4())
    pipe = rf'\\.\pipe\domiro-{run}'
    with (folder / 'player.log').open('wb') as log:
        app = subprocess.Popen([manifest.parent / 'domiro-player.exe', '--manifest', manifest, '--run', run,
                                '--endpoint', pipe], cwd=manifest.parent, stdout=log, stderr=log)
        try:
            scene = TintScene(app, folder, run)
            baseline = win.wait(scene.rest_pose, 'shared occurrences did not render the same authored baseline')
            reference = transmission(baseline[0])
            assert abs(reference - .5) < .04, (reference, baseline)

            def read_target():
                a, b = scene.pixels()
                assert b == baseline[1], 'tint changed peer sharing the same mesh and material'
                assert a[2:] == baseline[0][2:], 'tint changed the second material or backing faces'
                return a

            def invoke(name):
                execution = scene.action(name)
                final = win.wait(lambda: (s := scene.status(execution))['state'] != 'running' and s,
                                 f'{name} action did not settle')
                assert final['state'] == 'succeeded' and scene.marks(execution) == [name], final

            tinted = None
            for step in range(2):
                invoke('tint')
                changed = win.wait(lambda: (a := read_target())[0] != baseline[0][0] and a,
                                   'tint action did not reach native pixels')
                assert all(r > g + 25 and abs(g - b) <= 1 for r, g, b in changed[:2]), changed
                assert abs(transmission(changed) - reference) < .025, (reference, changed)
                if step == 0:
                    tinted = changed
                else:
                    assert tinted == changed, 'tint/clear cycles did not reproduce identical RGB'
                invoke('tint')
                time.sleep(.2)
                assert read_target() == tinted, 'repeated tint compounded or reset color'
                invoke('clear')
                win.wait(lambda: read_target() == baseline[0], 'clear did not restore native baseline')
                invoke('clear')
                time.sleep(.2)
                assert read_target() == baseline[0], 'repeated clear changed authored baseline'

            assert scene.find_hwnd() == scene.hwnd
            assert scene.rpc('runs.stop')['state'] == 'stopping' and app.wait(timeout=8) == 0
            assert not life.is_window(scene.hwnd)
            return {'sourceDeleted': True, 'nativeProbeRGB': {'baseline': baseline[0][:3], 'tinted': tinted[:3]},
                    'estimatedBlendTransmission': [round(reference, 3), round(transmission(tinted), 3)],
                    'sharedPeerAndSecondMaterialUnchanged': True, 'twoTintClearCyclesRestoredBaseline': True}
        finally:
            if app.poll() is None:
                app.kill()
                app.wait(timeout=8)


def isolated(manifest, folder):
    name = 'DomiroLocalTint-' + uuid.uuid4().hex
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
        assert win.wait_process(process.process, 45000) == 0, 'private tint smoke timed out'
        result = w.DWORD()
        win.check(win.exit_code(process.process, c.byref(result)))
        return result.value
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
    if sys.platform == 'win32' and len(sys.argv) == 4 and sys.argv[1] == '--private-driver':
        life.dpi(-4)
        print(json.dumps(exercise(*map(Path, sys.argv[2:]))), flush=True)
    elif sys.platform == 'win32' and len(sys.argv) == 2:
        with tempfile.TemporaryDirectory(prefix='domiro-local-tint-') as temp:
            folder = Path(temp)
            raise SystemExit(isolated(build(Path(sys.argv[1]).resolve(strict=True), folder), folder))
    else:
        raise SystemExit(__doc__)
