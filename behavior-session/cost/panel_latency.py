#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Measure typed Run IPC -> changed panel pixels on a fresh private Xvfb server.

Run as a non-root Linux user with Python 3.8+, xvfb-run, xauth and libX11:
    python3 behavior-session/cost/panel_latency.py /path/to/packed-result-card
The script starts its own X server; the input is the packed result variant of
scripts/card-project.ts. The only stdout record is the full JSON observation.
"""
import argparse
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import platform
import select
import socket
import subprocess as sp
import sys
import tempfile
from time import get_clock_info, monotonic_ns, sleep
import uuid
from contextlib import contextmanager

MARKER = 'DOMIRO_PANEL_COST_XVFB_PID'
NS = 1_000_000_000


def need(ok, why):
    if not ok:
        raise RuntimeError(why)


def until(callback, reason):
    end = monotonic_ns() + 8 * NS
    while monotonic_ns() < end:
        result = callback()
        if result is not None:
            return result
        sleep(.008)
    raise RuntimeError(reason)


class Image(c.Structure):
    _fields_ = [('width', c.c_int), ('height', c.c_int), ('offset', c.c_int),
                ('format', c.c_int), ('data', c.c_void_p), ('byte_order', c.c_int),
                ('bitmap_unit', c.c_int), ('bitmap_order', c.c_int), ('bitmap_pad', c.c_int),
                ('depth', c.c_int), ('bytes_per_line', c.c_int), ('bits_per_pixel', c.c_int)]


class Screen:
    def __init__(self):
        lib = c.CDLL('libX11.so.6')
        ptr, win, integer, unsigned = c.c_void_p, c.c_ulong, c.c_int, c.c_uint
        pi, pu, pw = c.POINTER(integer), c.POINTER(unsigned), c.POINTER(win)

        def bind(name, result, *args):
            f = getattr(lib, name)
            f.restype, f.argtypes = result, args
            return f

        self.display = bind('XOpenDisplay', ptr, c.c_char_p)(None)
        need(self.display, 'cannot connect to private Xvfb')
        self.root = bind('XDefaultRootWindow', win, ptr)(self.display)
        self.close = bind('XCloseDisplay', integer, ptr)
        self.free = bind('XFree', integer, ptr)
        self.tree = bind('XQueryTree', integer, ptr, win, pw, pw, c.POINTER(pw), pu)
        self.fetch = bind('XFetchName', integer, ptr, win, c.POINTER(ptr))
        self.net_name = bind('XInternAtom', win, ptr, c.c_char_p, integer)(self.display, b'_NET_WM_NAME', 0)
        self.property = bind('XGetWindowProperty', integer, ptr, win, win, c.c_long, c.c_long,
                             integer, win, pw, pi, pw, pw, c.POINTER(ptr))
        self.geo = bind('XGetGeometry', integer, ptr, win, pw, pi, pi, pu, pu, pu, pu)
        self.translate = bind('XTranslateCoordinates', integer, ptr, win, win, integer, integer, pi, pi, pw)
        self.image = bind('XGetImage', c.POINTER(Image), ptr, win, integer, integer, unsigned, unsigned, win, integer)
        self.destroy = bind('XDestroyImage', integer, c.POINTER(Image))

    def windows(self):
        def children_of(window):
            root, parent, children, n = c.c_ulong(), c.c_ulong(), c.POINTER(c.c_ulong)(), c.c_uint()
            if not self.tree(self.display, window, c.byref(root), c.byref(parent), c.byref(children), c.byref(n)):
                return []
            try:
                return children[:n.value]
            finally:
                if children:
                    self.free(children)

        result = {}
        pending = children_of(self.root)
        while pending:
            child = pending.pop()
            name = c.c_void_p()
            atom, size, more, bits = c.c_ulong(), c.c_ulong(), c.c_ulong(), c.c_int()
            status = self.property(self.display, child, self.net_name, 0, 256, 0, 0,
                                   c.byref(atom), c.byref(bits), c.byref(size), c.byref(more), c.byref(name))
            if status == 0 and name and bits.value == 8 and size.value and not more.value:
                try:
                    result[child] = c.string_at(name, size.value).decode('utf-8', errors='replace')
                finally:
                    self.free(name)
            else:
                if name:
                    self.free(name)
                name = c.c_void_p()
                if self.fetch(self.display, child, c.byref(name)) and name:
                    try:
                        result[child] = c.string_at(name).decode('utf-8', errors='replace')
                    finally:
                        self.free(name)
            pending.extend(children_of(child))
        return result

    def window(self, title):
        result = [window for window, name in self.windows().items() if title == name]
        need(len(result) <= 1, 'ambiguous panel on private display')
        return result[0] if result else None

    def bounds(self, window):
        x, y = c.c_int(), c.c_int()
        w, h, border, depth = c.c_uint(), c.c_uint(), c.c_uint(), c.c_uint()
        root, child = c.c_ulong(), c.c_ulong()
        need(self.geo(self.display, window, c.byref(root), c.byref(x), c.byref(y), c.byref(w), c.byref(h),
                      c.byref(border), c.byref(depth)), 'cannot get panel geometry')
        need(self.translate(self.display, window, self.root, 0, 0, c.byref(x), c.byref(y), c.byref(child)),
             'cannot translate panel coordinates')
        need(0 <= x.value < x.value + w.value <= 1280 and 0 <= y.value < y.value + h.value <= 800,
             'panel is not inside private framebuffer')
        return x.value, y.value, w.value, h.value

    def pixels(self, box):
        x, y, w, h = box
        # Root drawable captures composited-on-screen bytes on this plain Xvfb (no compositor).
        p = self.image(self.display, self.root, x, y, w, h, c.c_ulong(-1).value, 2)
        need(p, 'XGetImage failed')
        try:
            img = p.contents
            need(img.depth == 24 and img.bits_per_pixel == 32 and img.bytes_per_line == 4 * w,
                 'unexpected private Xvfb image format')
            return c.string_at(img.data, img.bytes_per_line * h)
        finally:
            self.destroy(p)


class Run:
    def __init__(self, app, directory, env):
        self.ident = str(uuid.uuid4())
        self.endpoint = directory / 'control.sock'
        self.log = directory / 'player.log'
        with self.log.open('wb') as log:
            self.proc = sp.Popen([app / 'domiro-player', '--manifest', app / 'app.manifest.json',
                                 '--run', self.ident, '--endpoint', self.endpoint], env=env, stdout=log, stderr=log)

    def request(self, method, params=None):
        return (json.dumps({'id': 1, 'runId': self.ident, 'method': method, 'params': params or {}},
                           separators=(',', ':')) + '\n').encode('utf-8')

    @staticmethod
    def result(data):
        message = json.loads(data)
        need(message.get('id') == 1 and 'error' not in message, f'Run request failed: {message}')
        return message['result']

    def connect(self):
        s = socket.socket(socket.AF_UNIX)
        s.settimeout(3)
        try:
            s.connect(str(self.endpoint))
            return s
        except BaseException:
            s.close()
            raise

    def rpc(self, method, params=None):
        with self.connect() as s:
            s.sendall(self.request(method, params))
            with s.makefile('rb') as stream:
                return self.result(stream.readline(128 * 1024))

    def call(self, action, args=None):
        return self.rpc('actions.call', {'name': action, 'arguments': args or {}})['executionId']

    def open_card(self):
        def ready():
            need(self.proc.poll() is None, self.log.read_text(errors='replace'))
            return True if self.endpoint.exists() else None
        until(ready, 'player did not bind endpoint')
        execution = self.call('deliver_result')

        def revealed():
            state = self.rpc('actions.status', {'executionId': execution})['state']
            need(state not in ('failed', 'cancelled'), f'marker-gated reveal {state}')
            return True if state == 'succeeded' else None
        until(revealed, 'packed card did not emit its reveal markers')


@contextmanager
def player(app, directory, env):
    directory.mkdir(mode=0o700)
    run = Run(app, directory, env)
    try:
        run.open_card()
        yield run
    finally:
        if run.proc.poll() is None:
            try:
                run.rpc('runs.stop')
                need(run.proc.wait(timeout=5) == 0, 'player stop failed')
            finally:
                if run.proc.poll() is None:
                    run.proc.kill()
                    run.proc.wait(timeout=3)


TEXT = ('MMMMMMMMMMMMMMMM', 'iiiiiiiiiiiiiiii')


def args_for(index):
    return {'key': 'latency', 'text': TEXT[index]}


def calibrate(screen, run, box):
    image = screen.pixels(box)
    templates = []
    for index in (0, 1):
        run.call('put_record', args_for(index))
        old = image

        def changed():
            next_image = screen.pixels(box)
            return next_image if next_image != old else None
        image = until(changed, 'fixture did not paint a changed row')
        stable_since = monotonic_ns()

        def stable():
            nonlocal image, stable_since
            next_image = screen.pixels(box)
            now = monotonic_ns()
            if next_image != image:
                image, stable_since = next_image, now
            return image if image != old and now - stable_since >= 40_000_000 else None
        image = until(stable, 'list region did not settle after row update')
        templates.append(image)

    x, y, w, h = box
    diff = [i for i in range(w * h) if templates[0][i*4:i*4+4] != templates[1][i*4:i*4+4]]
    need(len(diff) >= 32, 'insufficient distinct row pixels')
    xs, ys = [i % w for i in diff], [i // w for i in diff]
    left, top, right, bottom = min(xs), min(ys), max(xs)+1, max(ys)+1
    need(bottom - top <= 40 and right-left < w, 'calibration changed outside a single list row')
    roi = x+left, y+top, right-left, bottom-top
    crops = [b''.join(image[4*(i*w+left):4*(i*w+right)] for i in range(top, bottom)) for image in templates]
    need(screen.pixels(roi) == crops[1], 'calibrated row does not match visible root pixels')
    return roi, crops, len(diff)


def observe(screen, run, roi, current, target, index, interval):
    need(screen.pixels(roi) == current, 'unexpected starting row pixels')
    packet = run.request('actions.call', {'name': 'put_record', 'arguments': args_for(index)})
    connect_before = monotonic_ns()
    with run.connect() as conn:
        start = monotonic_ns()
        conn.sendall(packet)
        raw = b''
        reply = pixel_at = None
        next_capture, prior_sample, captures = start, start, 0
        until_ns = start + 3 * NS
        while reply is None or pixel_at is None:
            now = monotonic_ns()
            need(now < until_ns, 'action reply or matching row pixels timed out')
            if pixel_at is None and now >= next_capture:
                capture_start = monotonic_ns()
                observed = screen.pixels(roi)
                observed_at = monotonic_ns()
                captures += 1
                if observed == target:
                    pixel_at = observed_at
                    capture_cost = observed_at - capture_start
                else:
                    prior_sample = capture_start
                    next_capture = capture_start + interval
            if reply is not None and pixel_at is not None:
                break
            wait_ns = (next_capture if pixel_at is None else until_ns) - monotonic_ns()
            ready, _, _ = select.select([conn] if reply is None else [], [], [], max(0, wait_ns / NS))
            if ready:
                chunk = conn.recv(128 * 1024)
                received = monotonic_ns()
                need(chunk, 'EOF before complete action acceptance')
                raw += chunk
                need(len(raw) <= 128 * 1024, 'oversized action response')
                if b'\n' in raw:
                    need(run.result(raw.split(b'\n', 1)[0]).get('executionId'), 'action reply not an acceptance')
                    reply = received
        return {'connectNs': start - connect_before, 'acceptNs': reply - start, 'firstMatchingPixelsNs': pixel_at - start,
                'pixelObservationBracketNs': pixel_at - prior_sample, 'finalCaptureNs': capture_cost, 'captures': captures}


def distribution(numbers):
    ordered = sorted(numbers)
    return {'count': len(ordered), 'p50': ordered[(50*len(ordered)+99)//100-1],
            'p99': ordered[(99*len(ordered)+99)//100-1]}


def process_counters(pid):
    proc = Path('/proc') / str(pid)
    # comm may contain spaces and parentheses; the last ')' ends the name.
    stat = (proc / 'stat').read_text().rsplit(')', 1)[1].split()
    rss = {parts[0][:-1]: int(parts[1]) * 1024 for line in (proc / 'smaps_rollup').read_text().splitlines()
           if (parts := line.split()) and parts[0] in ('Private_Clean:', 'Private_Dirty:', 'Private_Hugetlb:')}
    need({'Private_Clean', 'Private_Dirty'} <= rss.keys(), 'private mapping counters unavailable')
    return int(stat[11]) + int(stat[12]), sum(rss.values())


def idle(runs, seconds):
    hz = os.sysconf('SC_CLK_TCK')
    pids = [r.proc.pid for r in runs]
    start = [process_counters(pid) for pid in pids]
    begin = monotonic_ns()
    sleep(seconds)  # no X11 capture, RPC traffic or synthetic input during measurement
    stop = [process_counters(pid) for pid in pids]
    wall = monotonic_ns() - begin
    per_process = [{'pid': pid, 'cpuTicks': b[0] - a[0], 'privateBytesStart': a[1], 'privateBytesEnd': b[1]}
                   for pid, a, b in zip(pids, start, stop)]
    return {'runs': len(runs), 'wallNs': wall, 'cpuTicksPerSecond': hz, 'processes': per_process,
            'totalPrivateBytesEnd': sum(p['privateBytesEnd'] for p in per_process),
            'cpuPercentOfOneCore': 100 * sum(p['cpuTicks'] for p in per_process) * NS / (hz * wall)}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('app', type=Path, help='packed source-free result variant from scripts/card-project.ts')
    p.add_argument('--samples', type=int, default=120)
    p.add_argument('--warmup', type=int, default=20)
    p.add_argument('--poll-us', type=int, default=500)
    p.add_argument('--idle-seconds', type=float, default=2.)
    a = p.parse_args()
    need(sys.platform.startswith('linux') and os.geteuid() != 0, 'Linux non-root user required')
    need(100 <= a.samples <= 3000 and 5 <= a.warmup <= 100 and 100 <= a.poll_us <= 5000 and
         1 <= a.idle_seconds <= 10, 'invalid benchmark bounds')
    if os.environ.get(MARKER) != str(os.getpid()):
        env = {k: v for k, v in os.environ.items() if k not in ('DISPLAY', 'XAUTHORITY', 'WAYLAND_DISPLAY', MARKER)}
        env.update(GDK_BACKEND='x11', GDK_SCALE='1', GDK_DPI_SCALE='1', NO_AT_BRIDGE='1')
        sp.run(['xvfb-run', '-a', '-s', '-screen 0 1280x800x24 -nolisten tcp', 'sh', '-c',
                f'export {MARKER}=$$; exec "$@"', 'sh', sys.executable, *sys.argv], env=env, check=True, timeout=90)
        return
    need(os.environ.get('DISPLAY') and os.environ.get('XAUTHORITY') and not os.environ.get('WAYLAND_DISPLAY'),
         'private Xvfb child environment missing')
    app = a.app.resolve(strict=True)
    manifest = (app / 'app.manifest.json').read_bytes()
    doc = json.loads(manifest)
    need('behavior' in doc and 'nativeFrame' not in doc, 'expected the script-only card release')
    rows = {x.get('mutation') for x in doc['presentation']['bindings'] if x['action'] == 'put_record'}
    need({'putChild','setText'} <= rows, 'expected real keyed ordinary-tree updates')
    sp.run([app/'domiro-player','--check-manifest',app/'app.manifest.json'],check=True,capture_output=True,timeout=6)
    reveals = [x for x in doc['presentation']['bindings'] if x['action'] == 'deliver_result' and x['op'] == 'panel.show']
    need(len(reveals) == 1 and any(p.get('inSurface', {}).get('rect') == [24,32,410,204] for p in doc['panels']),
         'expected the authored viewport-local result card')
    with tempfile.TemporaryDirectory(prefix='domiro-panel-cost-') as tmp:
        root = Path(tmp)
        home, runtime = root / 'home', root / 'runtime'
        home.mkdir(mode=0o700)
        runtime.mkdir(mode=0o700)
        env = dict(os.environ, HOME=str(home), XDG_RUNTIME_DIR=str(runtime), XDG_CONFIG_HOME=str(home / 'config'),
                   XDG_CACHE_HOME=str(home / 'cache'), XDG_DATA_HOME=str(home / 'data'))
        screen = Screen()
        try:
            with player(app, root/'one', env) as first:
                try:
                    window = until(lambda: screen.window('Domiro'), 'packed GTK scene missing')
                except RuntimeError as exc:
                    raise RuntimeError(f'{exc}; X11 titles: {screen.windows()}; log: {first.log.read_text()}') from exc
                bounds = screen.bounds(window)
                # The grow-list allocation in the viewport-local card. Wait
                # for the actual left side of the edit to paint, not an ACK.
                x, y, width, height = bounds
                need(width >= 434 and height >= 236, 'scene too small for packed card')
                def editor_at_rest():
                    pixels = screen.pixels((x + 38, y + 210, 8, 14))
                    return True if sum(min(pixels[i:i+3]) >= 180 for i in range(0,len(pixels),4)) > 70 else None
                until(editor_at_rest, 'editor did not reach its authored viewport-local position')
                margin_box = (x + 32, y + 69, 378, 107)
                roi, templates, changed = calibrate(screen, first, margin_box)
                samples = []
                for i in range(a.warmup + a.samples):
                    sample = observe(screen, first, roi, templates[1-i%2], templates[i%2], i%2, a.poll_us*1000)
                    if i >= a.warmup:
                        samples.append(sample)
                need(screen.window('Domiro') == window and screen.bounds(window) == bounds,
                     'measured scene XID or bounds changed')
                one = idle([first], a.idle_seconds)
                with player(app, root/'two', env) as second:
                    two = idle([first, second], a.idle_seconds)
        finally:
            screen.close(screen.display)
    data = {'format': 'domiro.behavior.panel-latency/1', 'appManifestSha256': hashlib.sha256(manifest).hexdigest(),
            'platform': platform.platform(), 'display': 'private Xvfb 1280x800x24 (GTK X11)',
            'latencyBoundary': 'local Unix actions.call send start to first exact matching root-framebuffer ROI sample',
            'clock': {'implementation': get_clock_info('monotonic').implementation,
                      'resolutionNs': get_clock_info('monotonic').resolution * NS},
            'roi': {'rootRect': roi, 'changedPixels': changed, 'templateSha256': [hashlib.sha256(x).hexdigest() for x in templates]},
            'warmup': a.warmup, 'capturePollTargetUs': a.poll_us, 'samples': samples,
            'distributionNs': {key: distribution([s[key] for s in samples]) for key in samples[0] if key != 'captures'},
            'idle': {'scope': 'one/two already-open packaged desktop Runs; per-player CPU, excludes observer and Xvfb',
                     'privateDefinition': 'resident Private_Clean + Private_Dirty + Private_Hugetlb in /proc/<pid>/smaps_rollup',
                     'one': one, 'two': two, 'privateBytesEndDelta': two['totalPrivateBytesEnd']-one['totalPrivateBytesEnd']},
            'scriptFormToAction': 'not measured',
            'limits': ['not keyboard-to-photon or network', 'acceptance is not paint',
                       'capture cadence/readback and scheduling are included in paint observation; do not subtract marginal percentiles',
                       'separate short idle windows are observations, not system-wide or stable performance claims']}
    print(json.dumps(data, separators=(',', ':')))


if __name__ == '__main__':
    main()
