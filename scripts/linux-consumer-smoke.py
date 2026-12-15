"""Run inside the clean, offline consumer image; use only the release's launcher."""
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import time

from panel_latency import Screen

app = Path(sys.argv[1]).resolve()
assert os.getuid() != 0
for tool in ('cc', 'c++', 'cmake', 'cargo', 'rustc', 'zig', 'bun', 'node', 'npm', 'domiro'):
    assert shutil.which(tool) is None, tool
for name in ('domiro', 'behavior.source.json', 'libdomiro-behavior-runtime.so', 'domiro.project.json'):
    assert not (app / name).exists(), name
registry = Path('/tmp') / f'domiro-run-{os.getuid()}'
assert not list(registry.glob('*.json')), 'requires a fresh consumer account'
assert os.environ.get('DISPLAY') and os.environ.get('XAUTHORITY') and not os.environ.get('WAYLAND_DISPLAY')
p = subprocess.Popen([str(app / 'launch.sh')], cwd='/tmp', env=dict(os.environ,GDK_BACKEND='x11',GDK_SCALE='1'))
screen = None


def until(probe):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        if p.poll() is not None:
            raise RuntimeError(f'launcher exited early: {p.returncode}')
        value = probe()
        if value:
            return value
        time.sleep(.025)
    raise TimeoutError('packaged Run did not reach expected state')


try:
    record = until(lambda: next(registry.glob('*.json'), None))
    rid = json.loads(record.read_bytes())['runId']
    endpoint = registry / (rid + '.sock')

    def rpc(method, **params):
        with socket.socket(socket.AF_UNIX) as s:
            s.settimeout(3)
            s.connect(str(endpoint))
            s.sendall((json.dumps({'runId': rid, 'id': 1, 'method': method, 'params': params}) + '\n').encode())
            with s.makefile() as response:
                return json.loads(response.readline())['result']

    assert rpc('runs.status')['kind'] == 'desktop'
    screen = Screen()
    window = until(lambda: screen.window('Domiro'))
    x,y,width,height = screen.bounds(window)
    assert width >= 434 and height >= 236
    # Small strip at the left edge of the authored final label. The posed
    # scene and the initial +110 DIP card placement do not touch it.
    roi = (x + 34, y + 42, 14, 52)
    hidden = screen.pixels(roi)
    request = rpc('actions.call', name='deliver_result', arguments={})
    def terminal():
        status = rpc('actions.status', executionId=request['executionId'])
        return status if status['state'] not in ('running', 'queued') else None
    result = until(terminal)
    assert result['state'] == 'succeeded', result
    until(lambda: screen.pixels(roi) != hidden)
    assert screen.window('Domiro') == window and screen.bounds(window) == (x,y,width,height)
    rpc('actions.call', name='hide_card', arguments={})
    until(lambda: screen.pixels(roi) == hidden)
    rpc('runs.stop')
    assert p.wait(timeout=6) == 0 and not record.exists() and not endpoint.exists()
    print('source-free release: no author tools; standalone registered, marker-gated child painted at authored rest, hid, stopped and unregistered')
finally:
    if screen:screen.close(screen.display)
    if p.poll() is None:
        p.kill()
        p.wait()
