"""Exercise stock CLI, MCP, Host and a real Player on an inactive private desktop."""
import ctypes as c
from ctypes import wintypes as w
import json
import msvcrt
import os
from pathlib import Path
import runpy
import shutil
import subprocess as sp
import sys
import tempfile
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
EMPTY = {'type': 'object', 'properties': {}, 'additionalProperties': False}


def write(path, value):
    path.write_text(json.dumps(value), encoding='utf-8')


def author(cli, source, app, key):
    sp.run(['bun', str(ROOT / 'scripts/visual-project.ts'), str(source)], check=True)
    path = source / 'domiro.project.json'
    manifest = json.loads(path.read_text(encoding='utf-8'))
    manifest['application']['id'] = key
    panel = manifest['ui']['panels'][0]['id']
    manifest['propertyClips'] = [
        {'id': clip, 'duration': duration, 'tracks': [{'target': {'panel': panel, 'property': 'transform.position'},
          'keys': [{'time': 0, 'value': [0, 0]}, {'time': .12, 'value': [distance, 0]}]}]}
        for clip, duration, distance in [('long', 1.4, 60), ('short', .62, 20)]]
    tools = manifest['mcp']['tools']
    bindings = manifest['presentation']['bindings']
    definitions = [('long', 'start', None), ('short', 'start', None), ('parallel', None, 'other'),
                   ('owner', None, 'reused'), ('replace', None, 'reused'), ('loop', 'start', None)]
    for action, marker, channel in definitions:
        file = f'{action}.action.json'
        write(source / file, {'format': 'domiro.action/1', 'id': action, 'plan': {
            'lane': 'foreground', 'channels': [{'target': 'fixture', 'name': channel}] if channel else [],
            'root': {'op': 'emit', 'marker': marker} if marker else
                    {'op': 'wait', 'durationMs': 5000 if action != 'replace' else 300}}})
        manifest['actions']['sources'].append(file)
        tools.append({'name': action, 'action': action, 'description': action, 'inputSchema': EMPTY})
        if marker:
            bindings.append({'action': action, 'marker': marker, 'op': 'property.play',
                             'clip': 'long' if action == 'loop' else action, 'loop': action == 'loop'})
    write(path, manifest)
    sp.run([str(cli), 'build', '--project', str(source), '--output', str(app)], check=True,
           stdout=sp.DEVNULL, timeout=15)
    shutil.rmtree(source)


def exercise(cli, folder):
    def run(*args, input=None):
        return sp.run([str(cli), *map(str, args)], input=input, capture_output=True, encoding='utf-8', timeout=12)

    def once(*args):
        result = run(*args)
        assert result.returncode == 0, result.stderr
        return json.loads(result.stdout)

    def invoke(run_id, name):
        child = sp.Popen([str(cli), 'actions', 'call', name, '--run', run_id, '--wait'],
                         stdout=sp.PIPE, stderr=sp.PIPE, text=True, encoding='utf-8')
        clients.append(child)
        first = child.stdout.readline()
        assert first, child.stderr.read()
        record = json.loads(first)
        assert record['state'] == 'started' and record['runId'] == run_id and record['name'] == name, record
        return child, record

    def finish(observed, expected, reason=None):
        child, first = observed
        out, err = child.communicate(timeout=8)
        records = [first] + [json.loads(line) for line in out.splitlines()]
        final = records[-1]
        assert final['state'] == expected and child.returncode == (0 if expected == 'completed' else 1), (records, err)
        assert all(r['state'] == 'ongoing' for r in records[1:-1]), records
        assert len({(r['runId'], r['executionId'], r['name']) for r in records}) == 1, records
        assert (not err if expected == 'completed' else expected in err), err
        if reason:
            assert final['cancellation'] == reason, final
        return records

    def status(run_id, observed):
        return once('actions', 'status', '--run', run_id, '--execution', observed[1]['executionId'])

    hello = {'jsonrpc': '2.0', 'id': 1, 'method': 'initialize', 'params': {
        'protocolVersion': '2025-11-25', 'capabilities': {}, 'clientInfo': {'name': 'fixture', 'version': '1'}}}
    notification = {'jsonrpc': '2.0', 'method': 'notifications/initialized'}
    requests = [hello, notification,
                {'jsonrpc': '2.0', 'id': 2, 'method': 'tools/call', 'params': {
                    'name': 'short', '_meta': {'progressToken': 'fixture'}}},
                {'jsonrpc': '2.0', 'id': 3, 'method': 'ping'}]
    clients = []
    win = runpy.run_path(str(ROOT / 'scripts/windows-overlay-routing-smoke.py'))
    key = 'domiro.action-lifecycle-' + uuid.uuid4().hex[:12]
    app = folder / 'app'
    author(cli, folder / 'source', app, key)
    headless = once('run', app)['runId']
    try:
        rejected = run('actions', 'call', 'short', '--run', headless)
        assert rejected.returncode and not rejected.stdout and 'desktop player' in rejected.stderr, rejected
        held = invoke(headless, 'owner')
        latest = invoke(headless, 'replace')
        finish(held, 'interrupted', 'interrupted')
        finish(latest, 'completed')
        assert once('runs', 'status', '--run', headless)['kind'] == 'headless'
    finally:
        once('runs', 'stop', '--run', headless)
    desk_name = 'DomiroAction-' + uuid.uuid4().hex
    desktop = win['create_desktop'](desk_name, None, None, 0, 0x01ff, None)
    win['check'](desktop)
    proc = win['ProcessInfo']()
    log = folder / 'private-player.log'
    try:
        exe = cli.with_name('domiro-player.exe')
        cmd = c.create_unicode_buffer(sp.list2cmdline([str(exe), '--standalone', str(app / 'app.manifest.json')]))
        with open(os.devnull, 'rb') as stdin, log.open('wb') as output:
            fds = [msvcrt.get_osfhandle(f.fileno()) for f in (stdin, output)]
            startup = win['Startup'](cb=c.sizeof(win['Startup']), desktop='WinSta0\\' + desk_name, flags=0x100,
                                     stdin=fds[0], stdout=fds[1], stderr=fds[1])
            for fd in fds: os.set_handle_inheritable(fd, True)
            try:
                win['check'](win['create_process'](str(exe), cmd, None, None, True, 0, None, str(app),
                                                  c.byref(startup), c.byref(proc)))
            finally:
                for fd in fds: os.set_handle_inheritable(fd, False)
        win['close_handle'](proc.thread)
        registry = Path.home() / '.domiro-runs'
        deadline = time.monotonic() + 10
        run_id = None
        while time.monotonic() < deadline and not run_id:
            assert win['wait_process'](proc.process, 0) == 0x102, log.read_text(errors='replace')
            for candidate in registry.glob('*.json'):
                try: record = json.loads(candidate.read_text(encoding='utf-8'))
                except (OSError, ValueError): continue
                if record.get('projectId') == key: run_id = record['runId']; break
            if not run_id: time.sleep(.03)
        assert run_id, log.read_text(errors='replace')
        assert once('runs', 'status', '--run', run_id)['kind'] == 'desktop'
        assert win['owned_windows'](desktop, proc.pid).get('Domiro.Player.Scene')
        finish(invoke(run_id, 'open'), 'completed')
        cutoff = time.monotonic() + 3
        panel = None
        while not panel and time.monotonic() < cutoff:
            panel = win['owned_windows'](desktop, proc.pid).get('Domiro.NativePanel')
            if not panel: time.sleep(.01)
        assert panel, 'the authored transform needs a real panel'
        before, after = w.RECT(), w.RECT()
        dpi = win['bind'](win['u'], 'GetDpiForWindow', w.UINT, w.HWND)(panel)
        win['check'](win['window_rect'](panel, c.byref(before)))
        normal = finish(invoke(run_id, 'short'), 'completed')
        win['check'](win['window_rect'](panel, c.byref(after)))
        assert abs(after.left - before.left - round(20 * dpi / 96)) <= 1
        beats = [row['elapsedMs'] for row in normal if row['state'] == 'ongoing']
        assert normal[-1]['elapsedMs'] >= 620 and len(beats) >= 4 and beats[0] < 240, normal
        assert all(60 <= b-a <= 150 for a,b in zip(beats, beats[1:])), beats
        skeletal = finish(invoke(run_id, 'present'), 'completed')
        assert skeletal[-1]['elapsedMs'] >= 2000, skeletal
        old = invoke(run_id, 'long')
        parallel = invoke(run_id, 'parallel')
        new = invoke(run_id, 'short')
        assert old[1]['executionId'] != new[1]['executionId']
        finish(old, 'interrupted', 'interrupted')
        replay = invoke(run_id, 'short')
        assert replay[1]['executionId'] != new[1]['executionId']
        finish(new, 'interrupted', 'interrupted')
        finish(replay, 'completed')
        assert status(run_id, parallel)['state'] == 'running'
        owner = invoke(run_id, 'owner')
        later = invoke(run_id, 'replace')
        finish(owner, 'interrupted', 'interrupted')
        finish(later, 'completed')
        assert status(run_id, parallel)['state'] == 'running'
        loop = invoke(run_id, 'loop')
        once('actions', 'cancel', '--run', run_id, '--execution', loop[1]['executionId'])
        finish(loop, 'cancelled', 'requested')
        mcp = run('mcp', '--run', run_id, input=''.join(json.dumps(row) + '\n' for row in requests))
        assert mcp.returncode == 0 and not mcp.stderr, mcp.stderr
        frames = [json.loads(line) for line in mcp.stdout.splitlines()]
        assert all(f['jsonrpc'] == '2.0' for f in frames), frames
        assert next(f for f in frames if f.get('id') == 2)['result']['structuredContent']['state'] == 'completed', frames
        assert sum(f.get('method') == 'notifications/progress' for f in frames) >= 5, frames
        assert next(i for i,f in enumerate(frames) if f.get('id') == 3) < next(i for i,f in enumerate(frames) if f.get('id') == 2)
        assert once('runs', 'stop', '--run', run_id)['state'] == 'stopping'
        stopped = finish(parallel, 'cancelled', 'shutdown')
        assert win['wait_process'](proc.process, 8000) == 0, log.read_text(errors='replace')
        code = w.DWORD()
        win['check'](win['exit_code'](proc.process, c.byref(code)))
        assert code.value == 0, log.read_text(errors='replace')
        print(json.dumps({'desktop': 'private; not switched', 'ongoingMs': beats,
                          'propertyEndpointMs': normal[-1]['elapsedMs'], 'lastKeyMs': 120,
                          'panelMovementPx': after.left - before.left,
                          'skeletalEndpointMs': skeletal[-1]['elapsedMs'], 'shutdown': stopped[-1],
                          'actualOverlap': ['property destination', 'foreground declared channel'],
                          'parallelIsolation': True, 'mcpFrames': len(frames)}))
    finally:
        for child in clients:
            if child.poll() is None: child.kill()
            child.wait(timeout=4)
        if proc.process:
            if win['wait_process'](proc.process, 0) == 0x102:
                win['terminate'](proc.process, 1)
                win['wait_process'](proc.process, 4000)
            win['close_handle'](proc.process)
        win['close_desktop'](desktop)


if __name__ == '__main__':
    assert sys.platform == 'win32' and len(sys.argv) == 2, 'usage: windows-action-lifecycle-smoke.py <staged domiro.exe>'
    with tempfile.TemporaryDirectory(prefix='domiro-action-lifecycle-') as folder:
        exercise(Path(sys.argv[1]).resolve(strict=True), Path(folder))
