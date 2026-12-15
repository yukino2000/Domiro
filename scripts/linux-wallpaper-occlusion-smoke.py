#!/usr/bin/env python3
"""Count actual native player draws; run only on private Openbox+xcompmgr or headless Sway."""
import argparse
import ctypes as c
import hashlib
import json
import os
import re
import socket
import subprocess as sp
import tempfile
import time
import uuid
from contextlib import contextmanager
from pathlib import Path
from runpy import run_path


smoke = run_path(str(Path(__file__).with_name('linux-player-smoke.py')))
command, until, X11 = (smoke[key] for key in ('command', 'until', 'X11'))


@contextmanager
def run_fixture(binary, pack, wayland):
    log = pack.parent / 'player.log'
    endpoint = pack.parent.parent / 'run.sock'
    ident = str(uuid.uuid4())
    env = dict(os.environ, NO_AT_BRIDGE='1', DOMIRO_TRACE_SURFACE_DRAWS='1')
    if wayland:
        env['WAYLAND_DEBUG'] = 'client'
    with log.open('wb') as output, sp.Popen(
        [binary, '--manifest', pack, '--run', ident, '--endpoint', endpoint], env=env,
        stdout=output, stderr=output,
    ) as process:
        def rpc(method, params=None):
            with socket.socket(socket.AF_UNIX) as conn:
                conn.settimeout(5)
                conn.connect(str(endpoint))
                data = {'id': 1, 'runId': ident, 'method': method, 'params': params or {}}
                conn.sendall((json.dumps(data) + '\n').encode())
                with conn.makefile() as stream:
                    reply = json.loads(stream.readline())
                assert 'result' in reply, reply
                return reply['result']

        def ready():
            assert process.poll() is None, log.read_text()[-4000:]
            if endpoint.exists():
                try:
                    return rpc('runs.status')
                except ConnectionRefusedError:
                    return None

        try:
            status = until(ready, 'player did not publish live status')
            assert status['state'] == 'ready', status
            yield rpc, status['surfaces'][0], log
            assert rpc('runs.stop')['state'] == 'stopping'
            assert process.wait(timeout=6) == 0, log.read_text()[-4000:]
        finally:
            if process.poll() is None:
                process.kill()


def fixture(folder):
    pack = smoke['package'](folder, 'wallpaper', True, False)
    scene = json.loads(pack.read_text())
    verts = [[-.6, -.6, 0], [.6, -.6, 0], [.6, .6, 0], [-.6, .6, 0]]
    identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0]
    pose = {'format': 'domiro.pose/1',
            'mesh': {'path': 'box', 'vertices': [
                {'sourceVertexId': f'v{i}', 'position': p, 'uv': [0, 0], 'weights': {'root': 1}}
                for i, p in enumerate(verts)], 'triangles': [
                {'faceId': 'front', 'indices': face} for face in ([0, 1, 2], [0, 2, 3])]},
            'rig': {'format': 'domiro.rig/1', 'id': 'rig', 'joints': [{'id': 'root', 'parent': None}]},
            'skin': {'format': 'domiro.skin/1', 'rig': 'rig', 'mesh': 'box',
                     'modelFromRig': identity + [0, 0, 0, 1],
                     'inverseBind': {'root': identity + [0, 0, 0, 1]}},
            'clips': {name: {'format': 'domiro.clip/1', 'rig': 'rig', 'duration': 1.1,
                             'tracks': [{'joint': 'root', 'translation': [
                                 {'time': 0, 'value': [start, 0, 0]}, {'time': 1.1, 'value': [end, 0, 0]}]}]}
                      for name, start, end in [('left', 0, -2), ('right', -2, 2)]}}
    payload = json.dumps(pose).encode()
    resource = f'pose-{hashlib.sha256(payload).hexdigest()}.json'
    (folder / resource).write_bytes(payload)
    scene['deformation'] = [{'instance': 'box', 'mesh': 'box', 'resource': resource,
                             'triangleOffset': 0, 'triangleCount': 2, 'transform': identity,
                             'clips': ['left', 'right']}]
    scene['display']['surfaces'] += [
        {'id': 'cover', 'viewport': 'blank', 'layer': 'regular', 'extent': {'mode': 'monitor'}},
        {'id': 'foreground', 'viewport': 'foreground', 'layer': 'overlay',
         'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 160, 'height': 120}}]
    scene['viewports'] = [{'id': name, 'camera': name if name == 'blank' else 'desktop'}
                          for name in ('desktop', 'blank', 'foreground')]
    scene['cameras'] = [{'id': name, 'projection': 'orthographic', 'orthoHeight': 6,
                         'eye': [x, 0, 8], 'target': [x, 0, 0]}
                        for name, x in [('desktop', 0), ('blank', 30)]]
    scene['tools'] = [dict(scene['tools'][0], name=name, plan={'lane': 'foreground', 'channels': [],
                       'root': {'op': 'emit', 'marker': name}}) for name in ('left', 'right', 'cover', 'reveal')]
    scene['presentation']['bindings'] = [
        {'action': name, 'marker': name, 'op': 'animation.play', 'instance': 'box', 'clip': name}
        for name in ('left', 'right')] + [
        {'action': name, 'marker': name, 'op': 'surface.' + op, 'surface': 'cover'}
        for name, op in [('cover', 'show'), ('reveal', 'hide')]]
    pack.write_text(json.dumps(scene))
    return pack


def run(backend, binary, folder, foreign):
    pack = fixture(folder / 'run')
    player = smoke['player']
    x11 = X11() if backend == 'x11' else None
    try:
        with run_fixture(binary, pack, not x11) as (rpc, wall, log):
            width, height = wall['width'], wall['height']
            assert width > 320 and height > 240, wall
            assert {row['id'] for row in rpc('runs.status')['surfaces']} == {'main', 'cover', 'foreground'}
            y = height // 2 + 20
            if x11:
                root = int(re.search(r'Window id: (0x[\da-f]+)', command('xwininfo', '-root').decode())[1], 16)

                def screen():
                    image = x11.image(x11.dpy, root, 0, y, width, 1, c.c_ulong(-1).value, 2)
                    assert image
                    try:
                        return [x11.pixel(image, i, 0) & 0xffffff for i in range(width)]
                    finally:
                        x11.destroy_image(image)

                def blue(p):
                    return (p & 255) > (p >> 16) + 40
            else:
                screen = lambda: smoke['sway_row'](y, width)
                blue = lambda p: p[2] > p[0] + 40

            def footprint():
                return [i for i, p in enumerate(screen()) if blue(p) and abs(i - width // 2) > 90]

            def action(name):
                rpc('actions.call', {'name': name, 'arguments': {}})

            def counts():
                text = log.read_text(errors='replace')
                count = tuple(len(re.findall(r'^domiro-scene-draw ' + name + r'$', text, re.M))
                              for name in ('main', 'foreground'))
                if x11:
                    return count + (None,)
                wl = re.findall(r'get_layer_surface\([^,]+, wl_surface@(\d+), [^,]+, 0, "domiro-wallpaper"', text)
                assert len(set(wl)) == 1, wl
                return count + (len(re.findall(r'wl_surface@' + wl[0] + r'\.attach\(wl_buffer', text)),)

            def delta(a, b):
                return tuple(None if first is None else last - first for first, last in zip(a, b))

            action('reveal')
            pre = counts()
            action('left')
            time.sleep(1.35)
            before = until(lambda: (values := footprint()) and max(values) < width // 2 and values,
                           'uncovered output lacks initial left-side wallpaper pixels')
            uncovered = delta(pre, counts())
            assert uncovered[0] > 5 and uncovered[1] > 5, uncovered

            def while_covered():
                until(lambda: not footprint(), 'native opaque window did not cover wallpaper pixels')
                time.sleep(.35)  # settle compositor frames and X11's existing 150 ms role check
                first = counts()
                action('right')
                time.sleep(.4)
                settled = counts()
                time.sleep(.95)  # animation ends while covered; no new tick is needed after reveal
                last = counts()
                assert not footprint() and rpc('runs.status')['state'] == 'ready'
                covered = delta(first, last)
                assert covered[1] > 5, covered
                if x11 and foreign:
                    assert covered[0] > 5, covered  # unknown X11 opacity fails open
                elif x11:
                    assert covered[0] == 0, covered
                else:
                    # A static Wayland surface may start without an in-flight
                    # frame callback. One submission is needed to arm it.
                    assert covered[0] <= 1 and covered[2] <= 1, covered
                    steady = delta(settled, last)
                    assert steady[0] == steady[2] == 0 and steady[1] > 5, steady
                return covered, last

            if foreign:
                with player(binary, folder / 'foreign', 'regular', monitor=True, blank=True):
                    covered, last = while_covered()
            else:
                action('cover')
                covered, last = while_covered()
                action('reveal')
            after = until(lambda: (values := footprint()) and min(values) > width // 2 and values,
                          'revealed wallpaper lacks the final right-side pose')
            revealed = delta(last, counts())
            if not (x11 and foreign):
                assert revealed[0] > 0 and (x11 or revealed[2] > 0), revealed
            print(f'{backend} {"external" if foreign else "owned"} native cover: '
                  f'(wall render, foreground render, wall buffer attaches) uncovered={uncovered}, '
                  f'covered={covered}, revealed={revealed}; pixels x={min(before)}..{max(before)} -> '
                  f'{min(after)}..{max(after)}', flush=True)
    finally:
        if x11:
            x11.close(x11.dpy)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('backend', choices=['x11', 'wayland'])
    parser.add_argument('binary', type=Path)
    parser.add_argument('--isolated', action='store_true', required=True)
    parser.add_argument('--foreign-cover', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='domiro-wallpaper-coverage-') as tmp:
        run(args.backend, args.binary.resolve(), Path(tmp), args.foreign_cover)
