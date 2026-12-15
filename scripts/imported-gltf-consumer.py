"""Probe the exact exported T08 bundle, with no author CLI in the image."""
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import pwd
import shutil
import socket
import struct
import subprocess as sp
import tempfile
import time

from runpy import run_path

# Reuse the existing clean-consumer X11 capture helper; no behavior fixture is run.
Display = run_path(str(Path(__file__).with_name('clean-behavior-consumer.py')))['Display']

APP = Path('/opt/imported')
WIDTH, HEIGHT = 320, 240
REGISTRY = Path(f'/tmp/domiro-run-{os.getuid()}')


def colors(width, pixels):
    groups = ([], [])
    for x, pixel in enumerate(pixels):
        r, g, b = (pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255
        if r > 90 and g < 35 and b < 35:
            groups[0].append(x % width)
        if g > 90 and r < 35 and b < 35:
            groups[1].append(x % width)
    if all(len(group) > 300 for group in groups):
        return [round(sum(group) / len(group), 2) for group in groups]
    return None


def rpc(endpoint, run_id, method, params=None):
    with socket.socket(socket.AF_UNIX) as sock:
        sock.settimeout(3)
        sock.connect(str(endpoint))
        sock.sendall((json.dumps({'id': 1, 'runId': run_id, 'method': method, 'params': params or {}}) + '\n').encode())
        with sock.makefile() as stream:
            reply = json.loads(stream.readline())
    assert 'result' in reply, reply
    return reply['result']


def wait(probe, process, label):
    end = time.monotonic() + 8
    while time.monotonic() < end:
        if process.poll() is not None:
            raise RuntimeError(f'player exited ({process.returncode}) before {label}')
        value = probe()
        if value is not None:
            return value
        time.sleep(.03)
    raise AssertionError(f'timed out: {label}')


def check_registry_clean():
    assert not list(REGISTRY.glob('*.json')) and not list(REGISTRY.glob('*.sock')), 'leftover registry or Run socket'


def default_denial(manifest):
    refused = sp.run([APP / 'domiro-player', '--standalone', manifest], capture_output=True, text=True, timeout=8)
    assert refused.returncode == 1, refused
    assert 'OpenGL driver is software' in refused.stderr and '--allow-software-gl' in refused.stderr, refused.stderr
    check_registry_clean()
    return refused.stderr.strip()


def live(manifest, report):
    display = None
    with tempfile.TemporaryFile() as log:
        process = sp.Popen([APP / 'domiro-player', '--standalone', manifest, '--gpu-backend', 'opengl',
                            '--allow-software-gl'], stdout=log, stderr=log)
        try:
            def registration():
                for record in REGISTRY.glob('*.json'):
                    run_id = json.loads(record.read_bytes())['runId']
                    endpoint = REGISTRY / f'{run_id}.sock'
                    if endpoint.exists():
                        return run_id, endpoint
            run_id, endpoint = wait(registration, process, 'standalone registration')
            state = rpc(endpoint, run_id, 'runs.status')
            assert state['kind'] == 'desktop' and state['surfaces'][0]['width'] == WIDTH, state
            display = Display()
            window = wait(display.window, process, 'mapped Domiro GTK window')

            def capture():
                image = display.image(display.dpy, window, 0, 0, WIDTH, HEIGHT, c.c_ulong(-1).value, 2)
                assert image
                try:
                    return colors(WIDTH, (display.pixel(image, x, y) for y in range(HEIGHT) for x in range(WIDTH)))
                finally:
                    display.destroy(image)

            before = wait(capture, process, 'both rest texture colors')
            assert max(before) < WIDTH / 2, before
            assert not rpc(endpoint, run_id, 'runs.connect', {'after': 0})['events']
            started = time.monotonic()
            invocation = rpc(endpoint, run_id, 'actions.call', {'name': 'move', 'arguments': {}})
            execution = invocation['executionId']

            def midpoint():
                centers = capture()
                if centers and all(38 <= to - start <= 81 for start, to in zip(before, centers)):
                    return centers

            mid = wait(midpoint, process, 'both textures in an intermediate pose')
            mid_ms = round((time.monotonic() - started) * 1000)

            def success():
                result = rpc(endpoint, run_id, 'actions.status', {'executionId': execution})
                assert result['state'] not in ('failed', 'cancelled'), result
                return result if result['state'] == 'succeeded' else None

            wait(success, process, 'clip-marker gated action')
            done_ms = round((time.monotonic() - started) * 1000)
            assert done_ms >= 1700, 'action finished before the authored terminal marker'
            diagnostics = rpc(endpoint, run_id, 'runs.watch', {'after': 0})['events']
            marks = [e['marker'] for e in diagnostics if e['type'] == 'execution.marker' and e['executionId'] == execution]
            assert marks == ['settled'], marks
            published = rpc(endpoint, run_id, 'runs.connect', {'after': 0})['events']
            assert [[event['type'], event['payload']] for event in published] == [
                ['t08.settled.v1', {'result': 'arrived'}]], published
            # Scheduler completion is not presentation. Wait for the *specific*
            # final image: +1 world unit spans 120 px under this orthographic camera.
            def terminal_frame():
                centers = capture()
                if centers and all(abs(end - start - 120) < .05 for start, end in zip(before, centers)):
                    return centers
            after = wait(terminal_frame, process, 'both texture centroids at the authored endpoint')
            time.sleep(.25)
            assert capture() == after, 'terminal pose moved after marker'
            again = rpc(endpoint, run_id, 'runs.connect', {'after': 0})['events']
            assert again == published, 'marker published more than once'
            assert rpc(endpoint, run_id, 'runs.stop')['state'] == 'stopping'
            assert process.wait(timeout=8) == 0
            report.update(standalone='passed with explicit software opt-in', centroids=[before, mid, after],
                          midpointMs=mid_ms, completionMs=done_ms, marker=marks, publicEvent=published[0]['type'], exit=0)
        except Exception:
            log.seek(0)
            print(log.read().decode(errors='replace'), flush=True)
            raise
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
            if display:
                display.close(display.dpy)
    check_registry_clean()
    report['registryAndEndpointClean'] = True


def main():
    assert os.getuid() != 0 and pwd.getpwuid(os.getuid()).pw_name == 'consumer'
    assert {item.name for item in Path('/sys/class/net').iterdir()} == {'lo'}
    assert os.environ.get('DISPLAY') and not os.environ.get('WAYLAND_DISPLAY')
    for tool in ('cc', 'c++', 'gcc', 'clang', 'cmake', 'cargo', 'rustc', 'zig', 'bun', 'node', 'npm', 'domiro'):
        assert not shutil.which(tool), tool
    assert not any(Path(path).exists() for path in ('/work', '/tmp/imported-gltf', '/home/domiro', '/opt/toolchain-archives'))
    assert not REGISTRY.exists() and not (Path.home() / '.domiro').exists()
    manifest = APP / 'app.manifest.json'
    info = json.loads(manifest.read_bytes())
    assert info['renderScene'] == 'scene.render' and not info.get('behavior') and not info.get('nativeFrame')
    assert all(path.is_file() and not path.is_symlink() and not os.access(path, os.W_OK) for path in APP.iterdir())
    assert not {'domiro', 'domiro-pose', 'domiro.project.json'}.intersection(path.name for path in APP.iterdir())
    with tempfile.TemporaryDirectory() as work:
        frame = Path(work) / 'packed.tga'
        rendered = sp.run([APP / 'domiro-player', '--render-manifest', manifest, '--backend', 'gpu',
                           '--gpu-backend', 'opengl', '--output', frame, '--allow-software-gl'],
                          check=True, timeout=12, text=True, stderr=sp.PIPE)
        device = rendered.stderr.strip()
        assert 'backend=opengl\ninterface=EGL/' in device and 'known_software=yes' in device, device
        tga = frame.read_bytes()
        assert struct.unpack_from('<HH', tga, 12) == (WIDTH, HEIGHT) and tga[16] == 32
        rgb = (b | g << 8 | r << 16 for b, g, r, _ in struct.iter_unpack('BBBB', tga[18:]))
        centers = colors(WIDTH, rgb)
        assert centers is not None and max(centers) < WIDTH / 2, centers
    report = dict(revision=info['revision'], frameSha=hashlib.sha256(tga).hexdigest(),
                  offlineTextureCentroids=centers, gl=device, uid=os.getuid())
    report['defaultDenial'] = default_denial(manifest)
    live(manifest, report)
    print(json.dumps(report), flush=True)


if __name__ == '__main__':
    main()
