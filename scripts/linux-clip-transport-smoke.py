#!/usr/bin/env python3
"""Verify clip transport through marker actions and real GTK pixels on private Xvfb.

Requires Openbox, xcompmgr, x11-utils, xdotool, and a current Linux domiro-player.
The parent always starts its own Xvfb; no workstation input or grants are used.
"""
import argparse
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import re
from runpy import run_path
import subprocess as sp
import sys
import tempfile
import time


qa = run_path(str(Path(__file__).with_name('linux-wallpaper-occlusion-smoke.py')))
command, until, X11 = (qa[key] for key in ('command', 'until', 'X11'))
WIDTH, HEIGHT = 440, 240


def fixture(folder):
    pack = qa['fixture'](folder)
    data = json.loads(pack.read_text())
    occ = data['deformation'][0]
    asset = json.loads((folder / occ['resource']).read_text())
    asset['clips'] = {'travel': {'format': 'domiro.clip/1', 'rig': 'rig', 'duration': 4,
        'markers': [{'time': .9, 'name': 'early'}, {'time': 2.65, 'name': 'future'}],
        'tracks': [{'joint': 'root', 'translation': [
            {'time': 0, 'value': [0, 0, 0]}, {'time': 4, 'value': [4, 0, 0]}]}]}}
    payload = json.dumps(asset).encode()
    resource = f'pose-{hashlib.sha256(payload).hexdigest()}.json'
    (folder / occ['resource']).unlink()
    (folder / resource).write_bytes(payload)
    occ.update(resource=resource, clips=['travel'])
    occ['transform'][3] = -2
    scene = folder / 'scene.tri'
    scene.write_text(scene.read_text() + '-.55 .96 0 .55 .96 0 .55 2.04 0\n-.55 .96 0 .55 2.04 0 -.55 2.04 0\n')
    data['projectId'] = 'linux-clip-transport'
    data['display']['surfaces'] = [
        {'id': name, 'viewport': name, 'layer': 'regular', 'borderless': True, 'resizable': False,
         'extent': {'mode': 'fixed', 'unit': 'dip', 'width': WIDTH, 'height': HEIGHT}} for name in ('main', 'peer')]
    data['cameras'] = [{'id': name, 'projection': 'orthographic', 'orthoHeight': 6,
                        'eye': [x, y, 8], 'target': [x, y, 0], 'up': [0, 1, 0]}
                       for name, x, y in [('main', 0, 0), ('peer', 0, 1.5), ('peer-shift', -1, 1.5)]]
    data['viewports'] = [{'id': name, 'camera': name} for name in ('main', 'peer')]
    directives = {'play': ('animation.play', {}), 'pause': ('animation.pause', {}),
                  'resume': ('animation.resume', {}), 'seek': ('animation.seek', {'seconds': 1.4}),
                  'speed': ('animation.rate', {'rate': 2})}
    schema = {'type': 'object', 'properties': {}, 'additionalProperties': False}

    def emit(marker):
        return {'op': 'emit', 'marker': marker}

    def tool(name, node, lane='foreground'):
        return {'name': name, 'description': name, 'inputSchema': schema,
                'plan': {'lane': lane, 'channels': [], 'root': node}}

    data['tools'] = [tool(name, emit(name)) for name in [*directives, 'peer-shift']]
    data['presentation'] = {'bindings': [
        dict(action=name, marker=name, op=op, instance='box', clip='travel', **props)
        for name, (op, props) in directives.items()] + [
        {'action': 'peer-shift', 'marker': 'peer-shift', 'op': 'camera.activate', 'viewport': 'peer', 'camera': 'peer-shift'}]}
    data['events'] = []
    for marker in ('early', 'future'):
        name = f'wait-{marker}'
        data['tools'].append(tool(name, {'op': 'sequence', 'children': [
            {'op': 'playUntilMarker', 'instance': 'box', 'clip': 'travel', 'marker': marker, 'timeoutMs': 7000},
            emit('done')]}, 'background'))
        data['events'].append({'type': f'clip.{marker}', 'description': '', 'visibility': 'public', 'scope': 'current-user',
                               'publisher': {'action': name, 'marker': 'done'}, 'payloadSchema': schema, 'payload': {}})
    pack.write_text(json.dumps(data))
    return pack


def exercise(binary, folder):
    with qa['run_fixture'](binary, fixture(folder / 'app'), False) as (rpc, _, log):
        status = rpc('runs.status')
        assert [(s['id'], s['width'], s['height']) for s in status['surfaces']] == [
            ('main', WIDTH, HEIGHT), ('peer', WIDTH, HEIGHT)], status
        def clock(instance='box'):
            return rpc('runs.status', {'playback': {'instance': instance, 'clip': 'travel'}})['playback']

        def locate(name, left, top):
            info = command('xwininfo', '-name', f'Domiro - {name}').decode()
            xid = re.search(r'Window id: (0x[\da-f]+)', info)[1]
            command('xdotool', 'windowmove', xid, str(left), str(top))
            until(lambda: (rect := command('xwininfo', '-id', xid).decode()) and
                  [int(re.search(r'Absolute upper-left ' + axis + r':\s*(-?\d+)', rect)[1]) for axis in ('X', 'Y')]
                  == [left, top], f'{name} did not reach its unobstructed position')
            return left, top + HEIGHT // 2

        a, b = locate('main', 20, 90), locate('peer', 560, 90)
        x = X11()
        root = int(re.search(r'Window id: (0x[\da-f]+)', command('xwininfo', '-root').decode())[1], 16)
        atom = x.x.XInternAtom
        atom.argtypes, atom.restype = (c.c_void_p, c.c_char_p, c.c_int), c.c_ulong
        selection_owner = x.x.XGetSelectionOwner
        selection_owner.argtypes, selection_owner.restype = (c.c_void_p, c.c_ulong), c.c_ulong
        compositor = atom(x.dpy, b'_NET_WM_CM_S0', 0)

        def row(place):
            image = x.image(x.dpy, root, *place, WIDTH, 1, c.c_ulong(-1).value, 2)
            assert image
            try:
                return tuple(x.pixel(image, i, 0) & 0xffffff for i in range(WIDTH))
            finally:
                x.destroy_image(image)

        def center(pixels):
            xs = [i for i, p in enumerate(pixels) if (p & 255) > (p >> 16) + 40]
            return (xs[0] + xs[-1] + 1) / 2 if xs else 0

        def call(name):
            return rpc('actions.call', {'name': name, 'arguments': {}})['executionId']

        def state(ident):
            return rpc('actions.status', {'executionId': ident})['state']

        def events():
            return [e['type'] for e in rpc('runs.connect', {'after': 0})['events']]

        announce = lambda: log.read_text().splitlines().count('domiro-scene-draw main')
        try:
            until(lambda: selection_owner(x.dpy, compositor), 'no native X11 compositing manager')
            initial = until(lambda: center(row(a)), 'no initial A pixels')
            assert abs(initial-140) <= 1, initial
            peer_initial = until(lambda: center(row(b)), 'no initial peer pixels')

            future = call('wait-future')
            until(lambda: center(row(a)) >= initial+7, 'A clip did not animate')
            call('pause')
            time.sleep(.16)
            frozen = row(a)
            paused = clock()
            assert paused['paused'] and not paused['loop'] and paused['rate'] == 1 and paused['seconds'] > 0
            assert clock('peer') is None
            frozen_count = announce()
            assert initial < center(frozen) < initial+32
            # Long enough to cross the unpaused future marker's real-time deadline.
            end = time.monotonic() + 2.75
            call('peer-shift')
            until(lambda: abs(center(row(b))-(peer_initial+40)) <= 1, 'peer action did not repaint')
            while time.monotonic() < end:
                assert row(a) == frozen and state(future) == 'running' and not events()
                time.sleep(.08)
            assert announce() == frozen_count, 'unchanged paused scene rerendered'
            assert clock() == paused
            call('seek')
            until(lambda: abs(center(row(a))-(initial+56)) <= 1, 'paused seek did not repaint expected pose')
            sought = row(a)
            call('speed')
            time.sleep(.30)
            assert row(a) == sought and state(future) == 'running' and not events()
            assert clock()['seconds'] == 1.4 and clock()['rate'] == 2 and clock()['paused']
            start = time.monotonic()
            call('resume')
            until(lambda: state(future) == 'succeeded', 'future marker did not complete at resumed clip time')
            elapsed = time.monotonic() - start
            assert .48 <= elapsed < 1.07 and events() == ['clip.future'], (elapsed, events())

            early = call('wait-early')
            until(lambda: initial+4 <= center(row(a)) <= initial+19, 'early wait did not start a fresh clip')
            call('pause')
            call('seek')
            until(lambda: abs(center(row(a))-(initial+56)) <= 1, 'early-marker seek did not repaint')
            call('speed')
            start = time.monotonic()
            call('resume')
            until(lambda: state(early) != 'running', 'skipped marker wait did not settle at clip end')
            assert 1.1 <= time.monotonic() - start < 2.0, 'early wait did not fail at the natural clip endpoint'
            assert state(early) == 'failed' and events() == ['clip.future'], (state(early), events())
            assert clock() is None

            call('play')
            until(lambda: initial+4 <= center(row(a)) <= initial+14, 'normal play did not restart')
            call('pause')
            call('seek')
            until(lambda: abs(center(row(a))-(initial+56)) <= 1, 'normal clip did not accept paused seek')
            call('speed')
            start = time.monotonic()
            call('play')  # must clear paused, seek position, and 2× rate together
            until(lambda: initial <= center(row(a)) <= initial+12, 'normal play did not clear seek position')
            time.sleep(max(0, start+.50-time.monotonic()))
            reset_shift = center(row(a))-initial
            assert 14 <= reset_shift <= 27, reset_shift  # default 1× -> about 20 device pixels
            playing = clock()
            assert not playing['paused'] and playing['rate'] == 1 and abs(playing['seconds']*40-reset_shift) < 5
            assert events() == ['clip.future'] and rpc('runs.status')['runId'] == status['runId']
            print(f'GTK X11 composited clips: A x={initial:g}, frozen={center(frozen):g}, seek={center(sought):g}; '
                  f'peer x={peer_initial:g}→{center(row(b)):g} while A frozen; '
                  f'future once at 2× in {elapsed:.2f}s; skipped marker absent; normal play +{reset_shift:g}px at 0.50s', flush=True)
        finally:
            x.close(x.dpy)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('player', type=Path)
    args = parser.parse_args()
    if os.environ.get('DOMIRO_CLIP_XVFB') != str(os.getpid()):
        env = {k: v for k, v in os.environ.items() if k not in ('DISPLAY', 'XAUTHORITY', 'WAYLAND_DISPLAY')}
        env.update(XDG_SESSION_TYPE='x11', GDK_BACKEND='x11', NO_AT_BRIDGE='1', PYTHONDONTWRITEBYTECODE='1')
        sp.run(['xvfb-run', '-a', '-s', '-screen 0 1024x768x24', 'sh', '-c',
                'export DOMIRO_CLIP_XVFB=$$; exec "$@"', 'sh', sys.executable, *sys.argv], env=env, check=True)
    else:
        with tempfile.TemporaryDirectory(prefix='domiro-clip-') as path:
            folder = Path(path)
            with (folder / 'display.log').open('wb') as log, \
                    sp.Popen(['openbox'], stdout=log, stderr=log) as wm, \
                    sp.Popen(['xcompmgr'], stdout=log, stderr=log) as cm:
                try:
                    until(lambda: b'window id #' in command('xprop', '-root', '_NET_SUPPORTING_WM_CHECK'), 'Openbox not ready')
                    exercise(args.player.resolve(), folder)
                finally:
                    for child in (cm, wm):
                        if child.poll() is None:
                            child.terminate()
