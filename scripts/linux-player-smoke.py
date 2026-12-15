#!/usr/bin/env python3
"""Exercise a real domiro-player inside disposable Xvfb/Openbox or headless Sway.

Run in a private virtual display only. X11: xdotool and x11-utils (xwininfo,
xprop, xev), libX11, libXext, libXcomposite and a compositing manager.
Sway: swaymsg, grim and libwayland-client with Sway's virtual pointer protocol.
Example: python3 scripts/linux-player-smoke.py x11 /path/to/domiro-player --isolated
"""
import argparse
import ctypes as c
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


def command(*args):
    return sp.check_output(args, timeout=8)


def until(get, reason):
    expiry = time.monotonic() + 10
    while time.monotonic() < expiry:
        value = get()
        if value:
            return value
        time.sleep(.08)
    raise AssertionError(reason)


def package(folder, layer, monitor, grips, occlusion=False, blank=False):
    folder.mkdir()
    square = '-1 -1 0 1 -1 0 1 1 0\n-1 -1 0 1 1 0 -1 1 0\n'
    (folder / 'scene.tri').write_text('DOMIRO_TRIANGLES 1\n' + ('' if blank else square))
    shape = {'mode': 'monitor'} if monitor else {'mode': 'fixed', 'unit': 'dip', 'width': 320, 'height': 200}
    manifest = {
        'format': 'domiro.app/1', 'scene': 'scene.tri', 'projectId': 'linux-player-smoke',
        'display': {'surfaces': [{'id': 'main', 'viewport': 'desktop', 'layer': layer, 'extent': shape}]},
        'tools': [{'name': name, 'description': '', 'inputSchema': {'type': 'object'},
                   'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': name}}}
                  for name in ('hide', 'show')],
        'presentation': {'bindings': [{'action': name, 'marker': name, 'op': 'surface.' + name, 'surface': 'main'}
                                     for name in ('hide', 'show')]},
    }
    if grips:
        grant = {'offset': 0, 'count': 2}
        manifest['interaction'] = {'grabs': [{'instance': 'square', 'mesh': 'square', 'face': 'front',
                                               'mode': 'static', 'ranges': [grant], 'moveRanges': [grant]}], 'rigs': []}
    if occlusion:
        assert grips and layer == 'overlay' and monitor

        def quad(left, right, z):
            return (f'{left} -1.4 {z} {right} -1.4 {z} {right} 1.4 {z}\n'
                    f'{left} -1.4 {z} {right} 1.4 {z} {left} 1.4 {z}\n')

        # Rear granted quad; nearer ungranted quad masks part of it. Draw the
        # rear quad last to ensure that grant raster order cannot decide input.
        (folder / 'scene.tri').write_text('DOMIRO_TRIANGLES 1\n' +
            quad(-1, 0, 1) + quad(2, 3, 0) + quad(-3, 1, 0))
        grant['offset'] = 4
        manifest['cameras'] = [{
            'id': 'front', 'projection': 'orthographic', 'orthoHeight': 8,
            'eye': [0, 0, 8], 'target': [0, 0, 0],
        }]
        manifest['viewports'] = [{'id': 'desktop', 'camera': 'front'}]
    path = folder / 'app.manifest.json'
    path.write_text(json.dumps(manifest))
    return path


@contextmanager
def player(binary, folder, layer, monitor=False, grips=False, trace=False, occlusion=False, blank=False):
    manifest = package(folder, layer, monitor, grips, occlusion, blank)
    endpoint = folder.parent / (folder.name + '.sock')
    ident = str(uuid.uuid4())
    log_path = folder / 'player.log'
    env = dict(os.environ, NO_AT_BRIDGE='1')
    if trace:
        env['WAYLAND_DEBUG'] = 'client'
    with log_path.open('wb') as log:
        process = sp.Popen([binary, '--manifest', manifest, '--run', ident, '--endpoint', endpoint],
                           stdout=log, stderr=log, env=env)
        try:
            def rpc(method, params=None):
                with socket.socket(socket.AF_UNIX) as conn:
                    conn.settimeout(5)
                    conn.connect(str(endpoint))
                    with conn.makefile('rwb') as stream:
                        stream.write((json.dumps({'id': 1, 'runId': ident, 'method': method, 'params': params or {}}) + '\n').encode())
                        stream.flush()
                        reply = json.loads(stream.readline())
                        assert 'result' in reply, reply
                        return reply['result']

            def ready():
                assert process.poll() is None, log_path.read_text()
                if endpoint.exists():
                    try:
                        return rpc('runs.status')
                    except ConnectionRefusedError:
                        return None
                return None

            status = until(ready, 'player did not publish live status')
            assert status['state'] == 'ready', status
            yield rpc, status['surfaces'][0], log_path
            assert rpc('runs.stop')['state'] == 'stopping'
            assert process.wait(timeout=6) == 0, log_path.read_text()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=6)


class X11:
    def __init__(self):
        self.x = c.CDLL('libX11.so.6')
        self.shape = c.CDLL('libXext.so.6')
        self.composite = c.CDLL('libXcomposite.so.1')
        p, w, i, u = c.c_void_p, c.c_ulong, c.c_int, c.c_uint
        def bind(lib, name, result, *params):
            fn = getattr(lib, name)
            fn.restype, fn.argtypes = result, params
            return fn
        self.dpy = bind(self.x, 'XOpenDisplay', p, c.c_char_p)(None)
        assert self.dpy
        self.close = bind(self.x, 'XCloseDisplay', i, p)
        self.free = bind(self.x, 'XFree', i, p)
        self.name_pixmap = bind(self.composite, 'XCompositeNameWindowPixmap', w, p, w)
        self.free_pixmap = bind(self.x, 'XFreePixmap', i, p, w)
        self.image = bind(self.x, 'XGetImage', p, p, w, i, i, u, u, w, i)
        self.pixel = bind(self.x, 'XGetPixel', w, p, i, i)
        self.destroy_image = bind(self.x, 'XDestroyImage', i, p)
        class Rect(c.Structure):
            _fields_ = [('x', c.c_short), ('y', c.c_short), ('width', c.c_ushort), ('height', c.c_ushort)]
        self.rects = bind(self.shape, 'XShapeGetRectangles', c.POINTER(Rect), p, w, i, c.POINTER(i), c.POINTER(i))

    def info(self):
        info = command('xwininfo', '-name', 'Domiro').decode()
        ident = int(re.search(r'Window id: (0x[\da-f]+)', info)[1], 16)
        dims = [int(re.search(pattern + r':\s*(-?\d+)', info)[1]) for pattern in
                ('Absolute upper-left X', 'Absolute upper-left Y', 'Width', 'Height')]
        return ident, *dims

    def region(self, ident):
        count, order = c.c_int(), c.c_int()
        rectangles = self.rects(self.dpy, ident, 2, c.byref(count), c.byref(order))  # ShapeInput
        try:
            return [(r.x, r.y, r.width, r.height) for r in rectangles[:count.value]] if count.value else []
        finally:
            if rectangles:
                self.free(rectangles)

    def row(self, ident, x, y, width):
        if 'IsViewable' not in command('xwininfo', '-id', hex(ident)).decode():
            return None
        pixmap = self.name_pixmap(self.dpy, ident)
        image = self.image(self.dpy, pixmap, x, y, width, 1, c.c_ulong(-1).value, 2)
        try:
            assert image
            return [self.pixel(image, i, 0) for i in range(width)]
        finally:
            if image:
                self.destroy_image(image)
            self.free_pixmap(self.dpy, pixmap)


def sway(*args):
    result = json.loads(command('swaymsg', '-r', *args))
    assert not isinstance(result, list) or all(row.get('success', True) for row in result), result
    return result


def sway_row(y, width):
    data = command('grim', '-t', 'ppm', '-g', f'0,{y} {width}x1', '-')
    header, dims, depth, pixels = data.split(b'\n', 3)
    assert header == b'P6' and dims == f'{width} 1'.encode() and depth == b'255', data[:40]
    return [pixels[i:i+3] for i in range(0, len(pixels), 3)]


class WaylandPointer:
    """Test-only virtual pointer on the private Sway server; GTK sees normal wl_pointer events."""
    class Interface(c.Structure):
        _fields_ = [('name', c.c_char_p), ('version', c.c_int), ('method_count', c.c_int),
                    ('methods', c.c_void_p), ('event_count', c.c_int), ('events', c.c_void_p)]

    class Message(c.Structure):
        _fields_ = [('name', c.c_char_p), ('signature', c.c_char_p), ('types', c.c_void_p)]

    def __init__(self):
        lib = c.CDLL('libwayland-client.so.0')
        p, u, s = c.c_void_p, c.c_uint, c.c_char_p
        lib.wl_display_connect.argtypes, lib.wl_display_connect.restype = [s], p
        lib.wl_display_roundtrip.argtypes, lib.wl_display_roundtrip.restype = [p], c.c_int
        lib.wl_display_disconnect.argtypes = [p]
        lib.wl_proxy_add_listener.argtypes = [p, p, p]
        self.display = lib.wl_display_connect(None)
        assert self.display
        self.roundtrip, self.disconnect = lib.wl_display_roundtrip, lib.wl_display_disconnect
        self.marshal = lib.wl_proxy_marshal_flags
        self.marshal.argtypes, self.marshal.restype = [p, u, p, u, u], p
        self.registry = self.marshal(self.display, 1, c.byref(self.Interface.in_dll(lib, 'wl_registry_interface')), 1, 0, p())
        self.manager_type = self.Interface(b'zwlr_virtual_pointer_manager_v1', 1)
        self.pointer_type = self.Interface(b'zwlr_virtual_pointer_v1', 1)
        self.manager_messages = (self.Message * 1)(
            self.Message(b'create_virtual_pointer', b'?on', None))
        self.pointer_messages = (self.Message * 5)(
            self.Message(b'motion', b'uff', None),
            self.Message(b'motion_absolute', b'uuuuu', None),
            self.Message(b'button', b'uuu', None),
            self.Message(b'axis', b'uuf', None),
            self.Message(b'frame', b'', None))
        for interface, messages in ((self.manager_type, self.manager_messages), (self.pointer_type, self.pointer_messages)):
            interface.method_count = len(messages)
            interface.methods = c.cast(messages, p)
        self.manager = None

        @c.CFUNCTYPE(None, p, p, u, s, u)
        def on_global(_, registry, ident, name, version):
            if name == self.manager_type.name:
                self.manager = self.marshal(registry, 0, c.byref(self.manager_type), 1, 0,
                                            u(ident), s(name), u(1), p())

        @c.CFUNCTYPE(None, p, p, u)
        def on_remove(*_):
            pass

        self.listener = (p * 2)(c.cast(on_global, p), c.cast(on_remove, p))
        self.callbacks = on_global, on_remove
        lib.wl_proxy_add_listener(self.registry, self.listener, None)
        assert self.roundtrip(self.display) >= 0 and self.manager, 'private Sway lacks a virtual pointer manager'
        self.pointer = self.marshal(self.manager, 0, c.byref(self.pointer_type), 1, 0, p(), p())
        assert self.roundtrip(self.display) >= 0

    def event(self, action, *coordinates):
        u = c.c_uint
        now = u(int(time.monotonic() * 1000))
        if action == 'set':
            self.marshal(self.pointer, 1, None, 1, 0, now, *(u(v) for v in (*coordinates, 1280, 720)))
        else:
            self.marshal(self.pointer, 2, None, 1, 0, now, u(272), u(action == 'press'))  # BTN_LEFT
        self.marshal(self.pointer, 4, None, 1, 0)
        assert self.roundtrip(self.display) >= 0


def cursor(pointer, action, *coordinates):
    if pointer:
        pointer.event(action, *coordinates)
    else:
        command('xdotool', {'set': 'mousemove', 'press': 'mousedown', 'release': 'mouseup'}[action],
                *map(str, coordinates or (1,)))
    time.sleep(.18)


def intersects(mask, x, y):
    return any(a <= x < a + w and b <= y < b + h for a, b, w, h in mask)


def check_pass_through(binary, tmp, pointer, x11):
    def verify(points, below_presses, above_presses=None):
        for label, x, y, reaches_below in points:
            before = below_presses()
            above = above_presses() if above_presses else 0
            cursor(pointer, 'set', x, y)
            cursor(pointer, 'press')
            cursor(pointer, 'release')
            if reaches_below:
                until(lambda: below_presses() > before, f'{label}: underlay did not receive press')
                if above_presses:
                    assert above_presses() == above, f'{label}: overlay received a press'
            elif above_presses:
                until(lambda: above_presses() > above, f'{label}: overlay did not receive press')
            assert below_presses() == before + int(reaches_below), label

    def points(width, height):
        project = lambda x: width // 2 + round(x * height / 8)
        return [('transparent', 80, height // 2, True),
                ('ungranted', project(2.5), height // 2, True),
                ('nearer occluder', project(-.5), height // 2, True),
                ('granted', project(-2), height // 2, False)]

    if pointer:
        def presses(log):
            return len(re.findall(r'wl_pointer@\d+\.button\(\d+, \d+, 272, 1\)', log.read_text()))

        with player(binary, tmp / 'underlay', 'regular', monitor=True, trace=True, blank=True) as (_, under, below):
            width, height = under['width'], under['height']
            samples = points(width, height)
            scan = lambda: sway_row(height // 2, width)
            baseline = scan()
            with player(binary, tmp / 'pass-through', 'overlay', monitor=True, grips=True,
                        trace=True, occlusion=True) as (_, _, above):
                def observed():
                    row = scan()
                    return all((row[x] != baseline[x]) == (label != 'transparent')
                               for label, x, _, _ in samples)

                until(observed, 'Wayland overlay did not visibly cover all three opaque samples')
                verify(samples, lambda: presses(below), lambda: presses(above))
    else:
        with (tmp / 'underlay.log').open('w+') as log:
            fixture = sp.Popen(['stdbuf', '-oL', 'xev', '-name', 'Underlay', '-geometry', '960x240+10+260',
                                '-event', 'button'], stdout=log, stderr=log)
            try:
                ident = command('xdotool', 'search', '--sync', '--name', '^Underlay$').strip()
                command('xdotool', 'windowmove', '--sync', ident, '10', '260')
                with player(binary, tmp / 'pass-through', 'overlay', monitor=True, grips=True,
                            occlusion=True) as (_, desc, _):
                    window, left, top, width, height = x11.info()
                    assert (left, top, width, height) == (0, 0, desc['width'], desc['height'])
                    samples = points(width, height)
                    row = x11.row(window, 0, height // 2, width)
                    shape = x11.region(window)
                    for label, x, y, reaches_below in samples:
                        assert ((row[x] >> 24) >= 128) == (label != 'transparent'), label
                        assert intersects(shape, x, y) != reaches_below, label

                    def presses():
                        log.seek(0)
                        return log.read().count('ButtonPress event')

                    verify(samples, presses)
            finally:
                fixture.terminate()
                fixture.wait(timeout=5)
    print('Overlay admission: underlay received transparent, opaque ungranted and nearer '
          'occluder presses; exposed granted geometry kept its press', flush=True)


def exercise(binary, backend, tmp, strict_outside):
    x11 = X11() if backend == 'x11' else None
    pointer = None if x11 else WaylandPointer()
    for layer, monitor in (('regular', False), ('regular', True), ('overlay', False), ('overlay', True), ('wallpaper', True)):
        with player(binary, tmp / f'{layer}-{monitor}', layer, monitor, grips=layer != 'wallpaper', trace=not x11) as (rpc, descriptor, log):
            expected_layer = 'window' if layer == 'regular' else layer
            assert descriptor['layer'] == expected_layer, descriptor
            width, height = descriptor['width'], descriptor['height']
            expected_size = ((1024, 768) if x11 else (1280, 720)) if monitor else (320, 200)
            assert (width, height) == expected_size, descriptor
            if x11:
                ident, left, top, actual_w, actual_h = x11.info()
                assert (width, height) == (actual_w, actual_h)
                props = command('xprop', '-id', hex(ident), '_NET_WM_WINDOW_TYPE', '_NET_WM_STATE').decode()
                if layer == 'wallpaper':
                    assert '_NET_WM_WINDOW_TYPE_DESKTOP' in props and not x11.region(ident), props
                if layer == 'regular':
                    assert ('_NET_WM_STATE_FULLSCREEN' in props) == monitor, props
                    assert intersects(x11.region(ident), 10, 10), 'ordinary window must accept empty-area clicks'
            elif layer != 'regular':
                role = '0, "domiro-wallpaper"' if layer == 'wallpaper' else '3, "domiro-overlay"'
                until(lambda: role in log.read_text(), f'no Wayland {layer} role')
            else:
                until(lambda: '.get_toplevel(' in log.read_text(), 'no native xdg_toplevel')
                assert ('.set_fullscreen(' in log.read_text()) == monitor

            if layer == 'overlay' and monitor and x11:
                shape = x11.region(ident)
                assert intersects(shape, width // 2, height // 2) and not intersects(shape, 10, 10), shape

            if layer == 'overlay' and not monitor:
                if x11:
                    bounds = x11.info()
                    scan = lambda: x11.row(ident, 0, height // 2, width)
                    position = (left, top)
                    mask = x11.region(ident)
                    assert intersects(mask, width // 2, height // 2) and not intersects(mask, 10, 10), mask
                else:
                    scan = lambda: sway_row(height // 2, width)
                    position = (0, 0)
                before = scan()
                start = next(i for i, pixel in enumerate(before) if pixel != before[0])
                color = before[start]

                def footprint(row):
                    return tuple(i for i, pixel in enumerate(row) if pixel == color) if row else ()
                px, py = position[0] + width // 2, position[1] + height // 2
                cursor(pointer, 'set', px, py)
                cursor(pointer, 'press')
                cursor(pointer, 'set', px + 48, py)
                until(lambda: (area := footprint(scan())) and abs(area[0] - start - 48) <= 2,
                      'drag did not acquire the authored face')
                if x11 or strict_outside:
                    cursor(pointer, 'set', px + 175, py)
                    try:
                        until(lambda: (outside := footprint(scan())) and abs(outside[0] - start - 175) <= 2,
                              'drag did not continue outside the surface')
                    except AssertionError as error:
                        protocol = [line for line in log.read_text().splitlines()
                                    if 'wl_pointer@' in line or '.attach(' in line]
                        raise AssertionError((str(error), start, footprint(scan())[:1], protocol[-15:])) from error
                    cursor(pointer, 'set', px + 48, py)
                held = until(lambda: (area if (area := footprint(scan())) and abs(area[0] - start - 48) <= 2 else None),
                             'drag did not settle at the intended position')
                shift = held[0] - start
                assert abs(shift - 48) <= 2, shift
                cursor(pointer, 'release')
                cursor(pointer, 'set', px + 88, py + 20)
                released = footprint(scan())
                # Sway's software cursor can mask interior pixels but cannot move both silhouette edges.
                assert released and (released[0], released[-1]) == (held[0], held[-1]), (
                    'pixel footprint moved after release', (held[0], held[-1]), released[:1], released[-1:])
                if x11:
                    assert x11.info() == bounds, 'drag moved the overlay window'
                    after = x11.region(ident)
                    assert intersects(after, start + 55, height // 2) and not intersects(after, start + 5, height // 2), after
                rpc('actions.call', {'name': 'hide', 'arguments': {}})
                if x11:
                    until(lambda: 'IsUnMapped' in command('xwininfo', '-id', hex(ident)).decode(), 'hide not applied')
                else:
                    until(lambda: not footprint(scan()), 'hide not applied')
                rpc('actions.call', {'name': 'show', 'arguments': {}})
                until(lambda: (shown := footprint(scan())) and (shown[0], shown[-1]) == (held[0], held[-1]),
                      'show did not restore same live pixels')
                assert rpc('runs.status')['state'] == 'ready'
                print(f'{backend} actual drag: {shift}px; stable after release; same Run hide/show', flush=True)
            print(f'{backend} {layer} {"monitor" if monitor else "fixed"} {width}x{height}: pass', flush=True)
    check_pass_through(binary, tmp, pointer, x11)
    if x11:
        x11.close(x11.dpy)
    if pointer:
        pointer.disconnect(pointer.display)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('backend', choices=('x11', 'wayland'))
    parser.add_argument('player', type=Path)
    parser.add_argument('--isolated', action='store_true', help='confirm this is a private virtual display')
    parser.add_argument('--strict-outside', action='store_true',
                        help='also require held pixel motion outside the Wayland surface')
    args = parser.parse_args()
    if not args.isolated:
        parser.error('refusing input automation outside an explicitly isolated virtual display')
    if args.backend == 'x11':
        if not os.environ.get('DISPLAY') or os.environ.get('WAYLAND_DISPLAY'):
            parser.error('set only the private Xvfb DISPLAY')
    elif not os.environ.get('WAYLAND_DISPLAY') or not os.environ.get('SWAYSOCK'):
        parser.error('set the private headless Sway WAYLAND_DISPLAY and SWAYSOCK')
    elif not any(output['name'] == 'HEADLESS-1' for output in sway('-t', 'get_outputs')):
        parser.error('Sway smoke requires HEADLESS-1')
    with tempfile.TemporaryDirectory(prefix='domiro-linux-') as path:
        exercise(args.player.resolve(), args.backend, Path(path), args.strict_outside)


if __name__ == '__main__':
    main()
