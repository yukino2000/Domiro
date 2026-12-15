# SPDX-License-Identifier: MIT
"""Launch exported projects only; read sparse game history from painted Wayland pixels."""
from contextlib import contextmanager, ExitStack
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess as sp
import tempfile
import time

COMMON = runpy.run_path('/opt/acceptance/clean-behavior-consumer.py')
run, document, call, wait_for = (COMMON[k] for k in ('run', 'document', 'call', 'wait_for'))
FIXTURES = Path('/opt/fixtures')
REGISTRY = Path('/tmp') / f'domiro-run-{os.getuid()}'
WINDOW = (560, 440)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


@contextmanager
def validated_package(name):
    app = FIXTURES / name
    manifest = app / 'app.manifest.json'
    spec = document(manifest)
    assert all(p.is_file() and not p.is_symlink() and not os.access(p, os.W_OK) for p in app.iterdir())
    kind, seed = name.rsplit('-', 1)
    assert spec['projectId'] == f'detached.match.{kind}.{seed}'
    if name.startswith('static'):
        assert 'behavior' not in spec and 'nativeFrame' not in spec
        assert not (app / COMMON['RUNTIME']).exists() and not list(app.glob('native-frame-*'))
        yield app
        return
    native = name.startswith('native')
    if native:
        assert 'behavior' not in spec and not (app / COMMON['RUNTIME']).exists()
        assert [m['model'] for m in spec['nativeFrame']['modules']] == ['red', 'blue', 'ball', 'recorder']
        for module in spec['nativeFrame']['modules']:
            assert sha(app / module['library']) == module['sha256']
    else:
        assert 'nativeFrame' not in spec
        assert sha(app / COMMON['RUNTIME']) == spec['behavior']['componentSha256']
        assert [m['model'] for m in document(app / spec['behavior']['source'])['behaviors']] == ['red', 'blue', 'ball', 'recorder']
    run([app / 'domiro-player', '--check-manifest', manifest], check=True)
    yield app


@contextmanager
def compositor(rate):
    with tempfile.TemporaryDirectory(prefix='match-wayland-') as scratch, tempfile.TemporaryFile() as log:
        root = Path(scratch)
        config = root / 'sway.conf'
        config.write_text('xwayland disable\nfocus_follows_mouse no\n'
                          'for_window [title="^Domiro$"] floating enable, border none\n'
                          'output HEADLESS-1 bg #111111 solid_color\n', encoding='utf-8')
        env = dict(os.environ, XDG_RUNTIME_DIR=str(root), WLR_BACKENDS='headless',
                   WLR_RENDERER='pixman', WLR_LIBINPUT_NO_DEVICES='1', WLR_HEADLESS_OUTPUTS='1')
        for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'SWAYSOCK', 'DBUS_SESSION_BUS_ADDRESS'):
            env.pop(key, None)
        process = sp.Popen(['sway', '-c', config], env=env, stdin=sp.DEVNULL, stdout=log, stderr=log)
        try:
            env['SWAYSOCK'] = str(wait_for(lambda: next(root.glob('sway-ipc.*.sock'), None), process, 'private Sway socket'))
            env['WAYLAND_DISPLAY'] = wait_for(lambda: next((p.name for p in root.glob('wayland-*') if p.is_socket()), None),
                                              process, 'private Wayland display')

            def message(*args):
                command = list(args) if args[0] == '-t' else [' '.join(args)]
                reply = run(['swaymsg', '-r', *command], env=env)
                assert reply.returncode == 0, (args, reply.stdout, reply.stderr)
                return json.loads(reply.stdout)

            modes = message('output', 'HEADLESS-1', 'mode', '--custom', f'1800x540@{rate}Hz')
            assert modes == [{'success': True}], modes
            output, = [row for row in message('-t', 'get_outputs') if row['active']]
            mode = output['current_mode']
            assert output['name'] == 'HEADLESS-1' and output['scale'] == 1 and mode == {
                'width': 1800, 'height': 540, 'refresh': rate * 1000}, output
            yield env, message, mode
        except BaseException:
            log.seek(0)
            print(log.read().decode(errors='replace'))
            raise
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except sp.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)


def by_pid(tree, pid):
    if tree.get('pid') == pid and tree.get('name') == 'Domiro':
        return tree
    for node in tree['nodes'] + tree['floating_nodes']:
        match = by_pid(node, pid)
        if match:
            return match
    return None


@contextmanager
def running(app, env):
    with tempfile.TemporaryFile() as log:
        known = set(REGISTRY.glob('*.json'))
        process = sp.Popen([app / 'launch.sh'], cwd='/tmp', env=env, stdout=log, stderr=log, stdin=sp.DEVNULL)
        try:
            record = wait_for(lambda: next(iter(set(REGISTRY.glob('*.json')) - known), None), process, str(app))
            rid = document(record)['runId']
            yield process, rid
            endpoint = REGISTRY / f'{rid}.sock'
            assert call(endpoint, rid, 'runs.stop')['state'] == 'stopping'
            assert process.wait(timeout=6) == 0 and not record.exists() and not endpoint.exists()
        except BaseException:
            log.seek(0)
            print(log.read().decode(errors='replace'))
            raise
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=5)


def place(message, process, index):
    probe = lambda: by_pid(message('-t', 'get_tree'), process.pid)
    node = wait_for(probe, process, 'real desktop window')
    left, top = 20 + 590 * index, 50
    replies = message(f'[con_id={node["id"]}] move position {left} {top}')
    assert all(reply['success'] for reply in replies), replies
    node = wait_for(lambda: (n if (n := probe()) and n['rect']['x'] == left and n['rect']['y'] == top else None),
                    process, 'isolated window placement')
    rect = node['rect']
    assert (rect['width'], rect['height']) == WINDOW, rect
    return left, top


def capture(env, left, top):
    width, height = WINDOW
    result = sp.run(['grim', '-t', 'ppm', '-g', f'{left},{top} {width}x{height}', '-'],
                    env=env, check=True, capture_output=True, timeout=5)
    header, size, maxval, data = result.stdout.split(b'\n', 3)
    assert header == b'P6' and size == f'{width} {height}'.encode() and maxval == b'255' and len(data) == width * height * 3
    return data


def board(data, active):
    # At this camera/scale one world unit occupies 20 pixels. Capture row centers only;
    # no requirement to catch a frame at an exact wall-clock instant.
    width, height = WINDOW

    def marker(y):
        row = height//2 - round(y*20)
        values = [data[i:i+3] for i in range(row*width*3, (row+1)*width*3, 3)]
        background = Counter(values).most_common(1)[0][0]
        xs = [i for i, pixel in enumerate(values) if pixel != background]
        assert 4 <= len(xs) <= 8 and xs[-1] - xs[0] + 1 == len(xs), (y, xs)
        return (xs[0]+xs[-1])/2 + .5

    def state(y, stride, minimum, maximum):
        actual = marker(y)
        if not active:
            assert abs(actual - (width/2 - 11.5*20)) <= 1.01, (y, actual)
            return None
        raw = (actual - width/2 + 200)/(stride*20)
        count = round(raw)
        assert minimum <= count <= maximum and abs(raw-count)*stride*20 <= 1.01, (y, actual, raw)
        return count

    stamps = [state(y, .2, 1, 128) for y in range(-2, -10, -1)]
    changes, idle = state(8, .3, 1, 64), state(9, .3, 1, 64)
    if not active:
        return {'inactiveRecorderMarkers': len(stamps)+2}
    return {'possessions': [[code//2, code%2 + 1] for code in stamps[:4]],
            'goals': [[code//2, code%2 + 1] for code in stamps[4:]],
            'score': [sum(code%2 == 0 for code in stamps[4:]), sum(code%2 == 1 for code in stamps[4:])],
            'committedGameplayChangeTicks': changes, 'unchangedPostMatchTicksThrough64': idle}


def expected(seed):
    teams = [1 + seed%2, 2 - seed%2] * 2
    return {'possessions': list(map(list, zip((2, 13, 24, 35), teams))),
            'goals': list(map(list, zip((9, 20, 31, 42), teams))), 'score': [2, 2],
            'committedGameplayChangeTicks': 42, 'unchangedPostMatchTicksThrough64': 22}


def cpu_ticks(process):
    fields = (Path('/proc') / str(process.pid) / 'stat').read_text().rsplit(')', 1)[1].split()
    return int(fields[11]) + int(fields[12])


def paired(env, message, apps, names):
    assert not list(REGISTRY.glob('*.json'))
    with ExitStack() as runs:
        sessions = [runs.enter_context(running(apps[name], env)) for name in names]
        assert len({rid for _, rid in sessions}) == len(names)
        places = [place(message, process, i) for i, (process, _) in enumerate(sessions)]
        # No status/step/event/control requests while matches run. Sleep instead of
        # sampling to let both runs advance autonomously; only pixels reveal results.
        time.sleep(1.65)
        before = [capture(env, *place) for place in places]
        decoded = {name: board(data, not name.startswith('static')) for name, data in zip(names, before)}
        for name in names:
            if not name.startswith('static'):
                assert decoded[name] == expected(int(name.rsplit('-', 1)[1])), (name, decoded[name])
        start = time.monotonic()
        cpu_before = [cpu_ticks(process) for process, _ in sessions]
        time.sleep(.65)
        cpu_after = [cpu_ticks(process) for process, _ in sessions]
        interval = time.monotonic() - start
        after = [capture(env, *place) for place in places]
        assert after == before, 'active terminal or independent static peer changed after settling'
        return {'states': decoded, 'stableAllWindowPixels': True, 'idleSampleSeconds': interval,
                'playerIdleCpuClockTicks': {name: b-a for name, a, b in zip(names, cpu_before, cpu_after)}}


def main():
    assert os.getuid() == 2101 and Path.home() == Path('/home/domirodelivered')
    assert not (Path.home() / '.domiro').exists() and not REGISTRY.exists()
    assert {item.name for item in Path('/sys/class/net').iterdir()} == {'lo'}
    for tool in ('cc', 'c++', 'gcc', 'clang', 'ld', 'cmake', 'cargo', 'rustc', 'zig', 'bun', 'node', 'npm', 'domiro'):
        assert shutil.which(tool) is None, tool
    assert not any(Path(path).exists() for path in ('/work', '/opt/toolchain-archives', '/home/domiro'))
    pairs = [('script-2', 'native-cpp-3', 'static-2'), ('native-c-2', 'script-3', 'static-2')]
    evidence = []
    with ExitStack() as stack:
        apps = {name: stack.enter_context(validated_package(name)) for name in dict.fromkeys(n for p in pairs for n in p)}
        for rate in (60, 144):
            with compositor(rate) as (env, message, mode):
                evidence.append({'swayCurrentMode': mode, 'pairs': [paired(env, message, apps, p) for p in pairs]})
        assert not list(REGISTRY.glob('*.json'))
    print(json.dumps({'format': 'domiro.test.detached-match/1', 'toolchain': document(FIXTURES / 'author.json'),
          'releaseManifestSha256': {name: sha(app / 'app.manifest.json') for name, app in apps.items()},
          'cpuClockTicksPerSecond': os.sysconf('SC_CLK_TCK'), 'observations': evidence,
          'consumerValidation': 'static package integrity check, direct execution',
          'scope': 'offline nonroot, virtual compositor reported modes, no physical refresh/render cadence measured; '
                   'recorded prior-committed states (not raw write calls), observer callback 65 samples committed step 64; '
                   'idle CPU is /proc user+system ticks for the individual Player only'}, sort_keys=True))


if __name__ == '__main__':
    main()
