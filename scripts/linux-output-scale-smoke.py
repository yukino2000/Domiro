#!/usr/bin/env python3
"""Move one actual GTK Run across two integer-scale Sway outputs in a private session.

The fixture measures real viewport-local GTK child position as well as scene
and input scaling. It uses relative DIP property motion, not a bone origin.
"""
import argparse
from contextlib import contextmanager
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import re
from runpy import run_path
import subprocess as sp
import tempfile
import time


qa = run_path(str(Path(__file__).with_name('linux-wallpaper-occlusion-smoke.py')))
smoke = qa['smoke']
command, until, sway = (smoke[key] for key in ('command', 'until', 'sway'))
WIDTH, HEIGHT = 320, 200
PEER = (180, 128)
TRAVEL = 36


@contextmanager
def compositor(root):
    runtime = root / 'xdg'
    runtime.mkdir(mode=0o700)
    config = root / 'sway.conf'
    config.write_text('''output HEADLESS-1 pos 0 0 scale 1
output HEADLESS-2 pos 1280 0 scale 2
for_window [title="^Domiro - (main|peer)$"] floating enable, border none
''')
    env = {k: v for k, v in os.environ.items() if k not in
           ('DISPLAY', 'XAUTHORITY', 'SWAYSOCK', 'WAYLAND_DISPLAY', 'WAYLAND_SOCKET',
            'GDK_SCALE', 'GDK_DPI_SCALE', 'WLR_NO_HARDWARE_CURSORS')}
    env.update(XDG_RUNTIME_DIR=str(runtime), XDG_SESSION_TYPE='wayland', GDK_BACKEND='wayland',
               WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='2', WLR_RENDERER='pixman',
               WLR_LIBINPUT_NO_DEVICES='1', NO_AT_BRIDGE='1', GTK_THEME='Adwaita')
    original = os.environ.copy()
    log_path = root / 'sway.log'
    with log_path.open('wb') as log, sp.Popen(['sway', '-c', config], env=env, stdout=log, stderr=log) as proc:
        try:
            def ready():
                assert proc.poll() is None, log_path.read_text()
                sockets = list(runtime.glob('sway-ipc.*.sock'))
                displays = [p for p in runtime.glob('wayland-*') if p.is_socket()]
                return (sockets[0], displays[0].name) if sockets and displays else None

            sock, display = until(ready, 'private Sway did not create its sockets')
            os.environ.clear()
            os.environ.update(env, SWAYSOCK=str(sock), WAYLAND_DISPLAY=display)
            yield
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
            os.environ.clear()
            os.environ.update(original)


def fixture(folder):
    pack = qa['fixture'](folder)
    data = json.loads(pack.read_text())
    data['display']['surfaces'] = [
        {'id': name, 'viewport': view, 'layer': 'regular', 'borderless': True, 'resizable': False,
         'extent': {'mode': 'fixed', 'unit': 'dip', 'width': w, 'height': h}}
        for name, view, (w, h) in [('main', 'desktop', (WIDTH, HEIGHT)), ('peer', 'blank', PEER)]]
    data['viewports'] = data['viewports'][:2]
    data['deformation'][0]['transform'][3] = -1.5
    data['deformation'][0]['transform'][7] = 1.5
    # The static drag target occupies the lower row, away from the posed square.
    with (folder / 'scene.tri').open('a') as scene:
        scene.write('-.7 -1.4 0 .7 -1.4 0 .7 -.1 0\n-.7 -1.4 0 .7 -.1 0 -.7 -.1 0\n')
    grant = {'offset': 2, 'count': 2}
    data['interaction'] = {'grabs': [{'instance': 'square', 'mesh': 'square', 'face': 'front',
                                      'mode': 'static', 'ranges': [grant], 'moveRanges': [grant]}], 'rigs': []}
    panel = {'id': 'probe', 'title': 'Mixed-scale child', 'root': {'id': 'root', 'type': 'column', 'children': [
        {'id': 'label', 'type': 'text', 'label': 'Scale probe', 'style': {'height': 24}},
        {'id': 'button', 'type': 'button', 'label': 'Test', 'style': {'height': 32}}]}}
    payload = json.dumps(panel).encode()
    resource = f'panel-{hashlib.sha256(payload).hexdigest()}.json'
    (folder / resource).write_bytes(payload)
    data['panels'] = [{'id': 'probe', 'resource': resource, 'inSurface': {'surface': 'main', 'rect': [110,50,100,66]}}]
    data['propertyClips'] = [{'id': 'offset', 'duration': .45, 'tracks': [
        {'target': {'kind': 'panel.position', 'id': 'probe'}, 'keys': [
            {'time': 0, 'value': [0,0]}, {'time': .45, 'value': [36,12]}]}]}]
    data['tools'] = [dict(data['tools'][0], name=name, plan={'lane': 'foreground', 'channels': [],
                     'root': {'op': 'emit', 'marker': name}}) for name in ('pin', 'nudge', 'unpin')]
    data['presentation'] = {'bindings': [
        {'action': 'pin', 'marker': 'pin', 'op': 'panel.show', 'panel': 'probe'},
        {'action': 'nudge', 'marker': 'nudge', 'op': 'property.play', 'clip': 'offset'},
        {'action': 'unpin', 'marker': 'unpin', 'op': 'panel.hide', 'panel': 'probe'}]}
    pack.write_text(json.dumps(data))
    return pack


def window(name):
    def tree(node):
        if node.get('name') == f'Domiro - {name}':
            return node
        for child in node.get('nodes', []) + node.get('floating_nodes', []):
            result = tree(child)
            if result:
                return result
    return tree(sway('-t', 'get_tree'))


def capture(x, y, w, h, scale):
    raw = command('grim', '-s', str(scale), '-t', 'ppm', '-g', f'{x},{y} {w}x{h}', '-')
    header, size, depth, pixels = raw.split(b'\n', 3)
    assert header == b'P6' and size == f'{w*scale} {h*scale}'.encode() and depth == b'255'
    return pixels


def trace_frame(log, title):
    text = log.read_text(errors='replace')
    top = re.search(r'xdg_toplevel@(\d+)\.set_title\("' + re.escape(title) + r'"\)', text)[1]
    xdg = re.search(r'xdg_surface@(\d+)\.get_toplevel\(new id xdg_toplevel@' + top + r'\)', text)[1]
    surface = re.search(r'get_xdg_surface\(new id xdg_surface@' + xdg + r', wl_surface@(\d+)\)', text)[1]
    # Wayland object IDs may be recycled. Resolve the buffer creation in
    # protocol order, at each attach, rather than from the last matching ID.
    pools = {}
    attached = current = None
    frames = []
    for line in text.splitlines():
        if match := re.search(r'\.create_buffer\(new id wl_buffer@(\d+), \d+, (\d+), (\d+),', line):
            pools[match[1]] = (int(match[2]), int(match[3]))
        if f'wl_surface@{surface}.' not in line:
            continue
        if match := re.search(r'\.attach\(wl_buffer@(\d+)', line):
            attached = pools.get(match[1])
        if match := re.search(r'\.set_buffer_scale\((\d+)\)', line):
            current = int(match[1])
        if '.commit()' in line and attached is not None:
            frames.append((attached, current))
            attached = None
    return surface, frames


def exercise(binary, folder):
    outputs = {o['name']: o for o in sway('-t', 'get_outputs') if o['active']}
    assert set(outputs) == {'HEADLESS-1', 'HEADLESS-2'}, outputs
    for index in (1, 2):
        assert outputs[f'HEADLESS-{index}']['scale'] == index, outputs
    sway('focus', 'output', 'HEADLESS-1')
    pack = fixture(folder / 'app')
    with qa['run_fixture'](binary, pack, True) as (rpc, _, log):
        main = until(lambda: window('main'), 'missing regular toplevel')
        peer = until(lambda: window('peer'), 'missing peer toplevel')
        # Place the peer apart on the first output; do not modify output scales
        # or surface dimensions after either toplevel has been created.
        sway(f'[con_id={peer["id"]}]', 'move', 'position', '30', '40')
        sway(f'[con_id={main["id"]}]', 'focus')
        pointer = smoke['WaylandPointer']()
        desktop_width = max(o['rect']['x'] + o['rect']['width'] for o in outputs.values())
        desktop_height = max(o['rect']['y'] + o['rect']['height'] for o in outputs.values())
        run_id = rpc('runs.status')['runId']

        def status():
            live = rpc('runs.status')
            assert live['state'] == 'ready' and live['runId'] == run_id
            by_name = {s['id']: (s['width'], s['height']) for s in live['surfaces']}
            assert by_name['peer'] == PEER, by_name
            return by_name['main']

        def placement(scale):
            w = window('main')
            assert w and w['id'] == main['id'], w
            rect = w['rect']
            expect = outputs[f'HEADLESS-{scale}']['rect']
            left, top = rect['x'] + w['window_rect']['x'], rect['y'] + w['window_rect']['y']
            assert (w['window_rect']['width'], w['window_rect']['height']) == (WIDTH, HEIGHT), w
            if (expect['x'] <= left <= expect['x'] + expect['width'] - WIDTH and
                    expect['y'] <= top <= expect['y'] + expect['height'] - HEIGHT):
                return left, top

        def size_is(scale):
            native_id, frames = trace_frame(log, 'Domiro - main')
            want = WIDTH*scale, HEIGHT*scale
            return native_id if status() == want and frames and frames[-1] == (want, scale) else None

        def move(x, y):
            u = c.c_uint
            # Absolute layout coordinates and actual layout extents. The
            # Wayland virtual device exists only on this test's private seat.
            pointer.marshal(pointer.pointer, 1, None, 1, 0, u(int(time.monotonic()*1000)),
                            u(x), u(y), u(desktop_width), u(desktop_height))
            pointer.marshal(pointer.pointer, 4, None, 1, 0)
            assert pointer.roundtrip(pointer.display) >= 0
            time.sleep(.10)

        def drag(left, top, scale):
            def footprint():
                pixels = capture(left, top+125, WIDTH, 1, scale)
                return tuple(i for i in range(WIDTH*scale) if pixels[i*3+2] > pixels[i*3]+40)

            before = until(footprint, 'pickable square not visible')
            midpoint = round((before[0]+before[-1])/(2*scale))
            move(left+midpoint, top+125)
            pointer.event('press')
            time.sleep(.10)
            try:
                move(left+midpoint+TRAVEL, top+125)
                after = until(lambda: row if (row := footprint()) and row[0] > before[0]+8*scale else None,
                              'native press did not move the authored center')
            finally:
                pointer.event('release')
            shift = (after[0]-before[0])/scale
            assert abs(shift-TRAVEL) <= 2, (scale, shift, midpoint)
            time.sleep(.13)
            assert footprint() == after
            return shift, midpoint

        def native_toplevels():
            def walk(node):
                if node.get('shell'):
                    yield node['id']
                for child in node.get('nodes', []) + node.get('floating_nodes', []):
                    yield from walk(child)
            return frozenset(walk(sway('-t', 'get_tree')))

        def parent_local_pixels(left, top, scale):
            profile = lambda: capture(left, top, WIDTH, HEIGHT, scale)
            before = profile()
            windows = native_toplevels()
            def action(name):
                result = rpc('actions.call', {'name': name, 'arguments': {}})
                until(lambda: rpc('actions.status', {'executionId': result['executionId']})['state'] == 'succeeded',
                      f'{name} did not emit its marker')
            def painted_at(x0, y0):
                painted = profile()
                changed = [i // 3 for i in range(0, len(painted), 3) if painted[i:i+3] != before[i:i+3]]
                if len(changed) > 100 * scale * scale:
                    points = [(i % (WIDTH * scale), i // (WIDTH * scale)) for i in changed]
                    bounds = tuple(v / scale for v in (min(x for x, _ in points), min(y for _, y in points),
                                                       max(x for x, _ in points), max(y for _, y in points)))
                    # Painted GTK chrome need not fill its whole 100x66 DIP allocation.
                    if (abs(bounds[0]-x0) <= 3 and y0 <= bounds[1] <= y0+8 and
                            abs(bounds[2]-(x0+99)) <= 4 and y0+52 <= bounds[3] <= y0+68):
                        assert native_toplevels() == windows, 'independent popup is not a native scene child'
                        return bounds
            action('pin')
            if scale == 1:
                at_rest = until(lambda: painted_at(110,50), 'child is not at authored parent-local rest DIP')
                action('nudge')
                at_end = until(lambda: painted_at(146,62), 'relative DIP track did not move the native child')
                assert all(abs((b-a) - delta) <= 2 for a,b,delta in zip(at_rest,at_end,(36,12,36,12)))
            else:
                # Nonloop clips hold their last sample across output migrations.
                at_end = until(lambda: painted_at(146,62), 'held child offset lost on output migration')
            action('unpin')
            until(lambda: profile() == before, 'hidden native child left pixels')
            return at_end

        try:
            first = until(lambda: placement(1), 'main not on the scale-1 output')
            native = until(lambda: size_is(1), 'scale 1 frame did not match RPC or real buffer')
            motion1, center1 = drag(*first, 1)
            pin1 = parent_local_pixels(*first, 1)
            time.sleep(.35)
            before = log.read_text().splitlines().count('domiro-scene-draw peer')
            assert before > 0
            peer_surface, peer_frames = trace_frame(log, 'Domiro - peer')
            sway(f'[con_id={main["id"]}]', 'move', 'container', 'to', 'output', 'HEADLESS-2')
            second = until(lambda: placement(2), 'main not on the scale-2 output')
            assert until(lambda: size_is(2), 'scale 2 frame did not match RPC or real buffer') == native
            time.sleep(.35)
            assert log.read_text().splitlines().count('domiro-scene-draw peer') == before, 'peer rerendered on unrelated output migration'
            assert trace_frame(log, 'Domiro - peer')[0] == peer_surface and peer_frames[-1] == (PEER, 1)
            assert window('peer')['id'] == peer['id']
            motion2, center2 = drag(*second, 2)
            assert abs(motion1-motion2) <= 1 and abs(center2-center1-motion1) <= 2
            pin2 = parent_local_pixels(*second, 2)
            assert all(abs(a-b) <= 2 for a, b in zip(pin1, pin2)), (pin1, pin2)
            print(f'GTK parent-local changed pixels after relative DIP track: {pin1}/{pin2} DIP', flush=True)
            print(f'Sway mixed outputs: same Run {run_id}, same wl_surface@{native}; '
                  f'{WIDTH}x{HEIGHT} DIP, native buffers {WIDTH}x{HEIGHT}→{2*WIDTH}x{2*HEIGHT}, '
                  f'center DIP {center1}→{center2}, native drag {motion1:g}/{motion2:g} DIP; '
                  f'peer {peer_frames[-1][0]} no scene redraw on move', flush=True)
        finally:
            pointer.disconnect(pointer.display)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('player', type=Path)
    args = parser.parse_args()
    if os.getuid() == 0:
        raise SystemExit('run as a non-root account inside a disposable Linux environment')
    with tempfile.TemporaryDirectory(prefix='domiro-scale-') as path:
        root = Path(path)
        with compositor(root):
            exercise(args.player.resolve(), root)
