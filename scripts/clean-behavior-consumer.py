"""Exercise only the exact exported apps baked into the clean consumer image."""
from collections import Counter
from contextlib import contextmanager
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import pwd
import shutil
import socket
import subprocess as sp
import tempfile
import time

FIXTURES = Path('/opt/fixtures')
RUNTIME = 'libdomiro-behavior-runtime.so'


def run(command, **kwargs):
    return sp.run(command, capture_output=True, text=True, timeout=12, **kwargs)


def document(path):
    return json.loads(path.read_bytes())


def packed(root, kind):
    app = root / kind
    manifest = document(app / 'app.manifest.json')
    assert manifest['projectId'] == f'clean.behavior.{kind}'
    common = {'app.manifest.json', 'scene.tri', 'launch.sh', 'LICENSE', 'nlohmann-json.LICENSE',
              'domiro-player', 'domiro-host'}
    optional = {'domiro-render',  # Older frozen tarballs copied the authoring renderer.
                'ui-layout-THIRD_PARTY_NOTICES', 'ui-panel-THIRD_PARTY_NOTICES'}
    actual = {item.name for item in app.iterdir()}
    extras = set()
    if kind in ('script', 'mixed'):
        descriptor = manifest['behavior']
        assert descriptor['source'] == 'behavior.source.json'
        assert hashlib.sha256((app / descriptor['source']).read_bytes()).hexdigest() == descriptor['sha256']
        extras |= {RUNTIME, 'behavior.source.json', 'QuickJS-ng.LICENSE', 'QuickJS-ng.ORIGIN'}
        assert hashlib.sha256((app / RUNTIME).read_bytes()).hexdigest() == descriptor['componentSha256']
        expected = {'move.js', 'observe.js'} if kind == 'mixed' else {'move.js', 'move.ts'}
        assert {row['label'] for row in document(app / descriptor['source'])['behaviors']} == expected
    if kind in ('native', 'mixed'):
        module, = manifest['nativeFrame']['modules']
        assert module['library'] == 'native-frame-0.so'
        assert hashlib.sha256((app / module['library']).read_bytes()).hexdigest() == module['sha256']
        extras.add(module['library'])
    assert ('behavior' in manifest) == (kind in ('script', 'mixed'))
    assert ('nativeFrame' in manifest) == (kind in ('native', 'mixed'))
    assert common | extras <= actual <= common | extras | optional, (kind, actual)
    assert all(path.is_file() and not path.is_symlink() and not os.access(path, os.W_OK) for path in app.iterdir())
    return app


class Display:
    """Read pixels of the real mapped Xvfb window, without screenshots or a WM."""
    def __init__(self):
        lib = c.CDLL('libX11.so.6')
        p, w, i, u = c.c_void_p, c.c_ulong, c.c_int, c.c_uint

        def bind(name, result, *args):
            fn = getattr(lib, name)
            fn.restype, fn.argtypes = result, args
            return fn

        self.dpy = bind('XOpenDisplay', p, c.c_char_p)(None)
        assert self.dpy
        self.root = bind('XDefaultRootWindow', w, p)(self.dpy)
        self.close = bind('XCloseDisplay', i, p)
        self.free = bind('XFree', i, p)
        self.tree = bind('XQueryTree', i, p, w, c.POINTER(w), c.POINTER(w), c.POINTER(c.POINTER(w)), c.POINTER(u))
        self.name = bind('XFetchName', i, p, w, c.POINTER(c.c_char_p))
        self.image = bind('XGetImage', p, p, w, i, i, u, u, w, i)
        self.pixel = bind('XGetPixel', w, p, i, i)
        self.destroy = bind('XDestroyImage', i, p)

    def window(self):
        root, parent, children, count = c.c_ulong(), c.c_ulong(), c.POINTER(c.c_ulong)(), c.c_uint()
        assert self.tree(self.dpy, self.root, c.byref(root), c.byref(parent), c.byref(children), c.byref(count))
        try:
            for i in range(count.value):
                name = c.c_char_p()
                if self.name(self.dpy, children[i], c.byref(name)) and name:
                    try:
                        if name.value == b'Domiro':
                            return children[i]
                    finally:
                        self.free(name)
        finally:
            if children:
                self.free(children)
        return None

    def center(self, window, row):
        # Window is 320px and draws a single solid mesh on each sampled row.
        image = self.image(self.dpy, window, 0, row, 320, 1, c.c_ulong(-1).value, 2)
        assert image, 'cannot read mapped Domiro window'
        try:
            values = [self.pixel(image, x, 0) for x in range(320)]
        finally:
            self.destroy(image)
        background = Counter(values).most_common(1)[0][0]
        xs = [x for x, value in enumerate(values) if value != background]
        return (xs[0] + xs[-1]) / 2 if 12 <= len(xs) <= 45 else None


def wait_for(probe, process, label):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        assert process.poll() is None, (label, process.returncode)
        result = probe()
        if result is not None:
            return result
        time.sleep(.03)
    raise AssertionError(f'timed out: {label}')


def call(endpoint, run_id, method, params=None):
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(3)
        client.connect(str(endpoint))
        request = {'id': 1, 'runId': run_id, 'method': method, 'params': {} if params is None else params}
        client.sendall((json.dumps(request) + '\n').encode())
        with client.makefile() as stream:
            reply = json.loads(stream.readline())
        assert 'result' in reply, reply
        return reply['result']


@contextmanager
def launched(app, registry):
    assert not list(registry.glob('*.json'))
    with tempfile.TemporaryFile() as log:
        process = sp.Popen([app / 'launch.sh'], cwd='/tmp', stdout=log, stderr=log, stdin=sp.DEVNULL)
        try:
            record = wait_for(lambda: next(registry.glob('*.json'), None), process, 'standalone registration')
            rid = document(record)['runId']
            endpoint = registry / f'{rid}.sock'
            assert call(endpoint, rid, 'runs.status')['kind'] == 'desktop'
            yield process
            assert call(endpoint, rid, 'runs.stop')['state'] == 'stopping'
            assert process.wait(timeout=6) == 0
            assert not record.exists() and not endpoint.exists(), (record, endpoint)
        except BaseException:
            log.seek(0)
            print(log.read().decode(errors='replace'))
            raise
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)


def observe(app, registry, display, kind):
    rows = (75, 165) if kind in ('script', 'mixed') else (120,)
    # Sampling may start a few ticks after the first paint. Check absolute regions.
    initial = ((85, 130), (190, 235)) if len(rows) == 2 else ((85, 130),)
    final = ((198, 236), (84, 122)) if kind == 'script' else ((198, 236),)
    if kind == 'mixed':
        # 30px per world unit. J ends at +2; N recorded pre-step J at -1/16.
        final = ((218, 221), (157, 159))
    with launched(app, registry) as process:
        window = wait_for(display.window, process, 'real GTK window')

        def centers_in(bounds):
            values = [display.center(window, row) for row in rows]
            return values if all(x is not None and low <= x <= high for x, (low, high) in zip(values, bounds)) else None

        before = wait_for(lambda: centers_in(initial), process, 'initial fixture pixels')
        if kind == 'static':
            time.sleep(.3)
            assert centers_in(initial) == before
            report = f'static: no VM, rendered stable center {before}'
        else:
            after = wait_for(lambda: centers_in(final), process, f'{kind} behavior moved fixture pixels')
            if kind == 'mixed':
                record = document(next(registry.glob('*.json')))
                rid = record['runId']
                def witness():
                    batch = call(registry / f'{rid}.sock', rid, 'runs.connect', {'after': 0})
                    events = [(e['type'], e['payload']) for e in batch['events']]
                    if not events:
                        return None
                    assert events == [('mixed.matched', {})], batch
                    return events

                wait_for(witness, process, 'previous-step numeric witness')
                print('mixed: previous-step numeric witness emitted mixed.matched once', flush=True)
            report = f'{kind}: real rendered centers {before} -> {after}'
    print(f'{report}, stopped and unregistered')


def exercise(app, registry, display, kind):
    manifest = app / 'app.manifest.json'
    player = app / 'domiro-player'
    checked = run([player, '--check-manifest', manifest], check=True)
    assert json.loads(checked.stdout)['format'] == 'domiro.player-check/1'
    observe(app, registry, display, kind)


def main():
    assert os.getuid() == 2101 and pwd.getpwuid(os.getuid()).pw_name == 'domirodelivered'
    assert Path.home() == Path('/home/domirodelivered')
    assert os.environ.get('DISPLAY') and not os.environ.get('WAYLAND_DISPLAY')
    assert {item.name for item in Path('/sys/class/net').iterdir()} == {'lo'}, 'network must be disconnected'
    for tool in ('cc', 'c++', 'gcc', 'clang', 'ld', 'cmake', 'cargo', 'rustc', 'zig', 'bun', 'node', 'npm', 'domiro'):
        assert shutil.which(tool) is None, tool
    assert not any(Path(path).exists() for path in ('/work', '/opt/toolchain-archives', '/home/domiro'))
    registry = Path('/tmp') / f'domiro-run-{os.getuid()}'
    assert not registry.exists()
    display = Display()
    try:
        roots = [FIXTURES / manager for manager in ('npm', 'bun')]
        for root in roots:
            print(f'clean consumer: {root.name}', flush=True)
            for kind in ('static', 'script', 'native', 'mixed'):
                exercise(packed(root, kind), registry, display, kind)
    finally:
        display.close(display.dpy)


if __name__ == '__main__':
    main()
