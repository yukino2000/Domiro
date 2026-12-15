#!/usr/bin/env python3
"""Headless T09 acceptance. Pass the absolute compiled Domiro path in a disposable Linux account."""
import json
import os
from pathlib import Path
import select
import shutil
import subprocess
import sys
import tempfile
import time


def wait_for(probe, description):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        result = probe()
        if result:
            return result
        time.sleep(0.05)
    raise AssertionError(f'timed out: {description}')


def socket_count(run_id):
    leaf = '/' + run_id + '.sock'
    return sum(line.endswith(leaf) for line in Path('/proc/net/unix').read_text().splitlines())


def host_processes(run_id, host):
    found = []
    for proc in Path('/proc').iterdir():
        if not proc.name.isdecimal():
            continue
        try:
            args = (proc / 'cmdline').read_bytes().split(b'\0')
            if run_id.encode() in args and (proc / 'exe').resolve(strict=True) == host:
                found.append(proc.name)
        except OSError:
            pass  # Another process can disappear between listing and reading /proc.
    return found


def build_fixture(call, source, app):
    call('init', source)
    marker = source / 'domiro.project.json'
    project = json.loads(marker.read_text())
    schema = {'type': 'object', 'additionalProperties': False}
    specifications = {
        'hold_left': ('left', {'op': 'wait', 'durationMs': 60_000}),
        'hold_right': ('right', {'op': 'wait', 'durationMs': 60_000}),
        'publish_fact': (None, {'op': 'emit', 'marker': 'done'}),
    }
    sources, tools = [], []
    for name, (channel, root) in specifications.items():
        filename = name + '.action.json'
        channels = [{'target': 'desk-01', 'name': channel}] if channel else []
        (source / filename).write_text(json.dumps({'format': 'domiro.action/1', 'id': name,
            'plan': {'lane': 'foreground', 'channels': channels, 'root': root}}))
        sources.append(filename)
        tools.append({'name': name, 'description': name, 'action': name, 'inputSchema': schema})
    project.update(actions={'sources': sources}, mcp={'tools': tools}, events={'public': [{
        'type': 'fixture.done.v1', 'description': 'An action completed', 'visibility': 'public',
        'scope': 'current-user', 'publisher': {'action': 'publish_fact', 'marker': 'done'},
        'payloadSchema': {**schema, 'properties': {'done': {'type': 'boolean'}}, 'required': ['done']},
        'payload': {'done': True},
    }]})
    marker.write_text(json.dumps(project))
    call('build', '--project', source, '--output', app)
    shutil.rmtree(source)


def exercise(binary, scratch):
    host = binary.with_name('domiro-host').resolve(strict=True)
    registry = Path(f'/tmp/domiro-run-{os.getuid()}')
    runs, clients = set(), []

    def raw(*args, input=None):
        return subprocess.run([binary, *map(str, args)], cwd=scratch, input=input,
                              capture_output=True, text=True, timeout=15)

    def call(*args):
        result = raw(*args)
        assert result.returncode == 0, (args, result.stderr)
        return json.loads(result.stdout)

    def denied(*args):
        result = raw(*args)
        assert result.returncode != 0 and not result.stdout, (args, result.stdout, result.stderr)
        return result.stderr

    def start():
        status = call('run', app)
        run_id = status['runId']
        runs.add(run_id)
        assert status['kind'] == 'headless' and status['state'] == 'ready'
        assert len(host_processes(run_id, host)) == 1
        return run_id

    def stop(run_id):
        assert call('runs', 'stop', '--run', run_id)['state'] == 'stopping'
        wait_for(lambda: not host_processes(run_id, host) and not socket_count(run_id) and
                 not (registry / (run_id + '.sock')).exists() and not (registry / (run_id + '.json')).exists(),
                 'stopped host, socket and registration disappear')
        runs.remove(run_id)

    def spawn(*args):
        process = subprocess.Popen([binary, *map(str, args)], cwd=scratch, stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        clients.append(process)
        return process

    def frame(process):
        assert select.select([process.stdout], [], [], 8)[0], 'watch reply did not arrive'
        line = process.stdout.readline()
        assert line, 'watch ended before its first frame'
        return json.loads(line)

    def disconnect(process, *, graceful=False):
        assert process.poll() is None, 'client exited before disconnect'
        process.terminate()
        status = process.wait(timeout=8)
        if graceful:
            assert status == 0, process.stderr.read().decode()
        process.stdout.close()
        process.stderr.close()
        clients.remove(process)

    def watch(run_id, after=None):
        args = ['runs', 'connect', '--run', run_id]
        if after is not None:
            args += ['--after', after]
        client = spawn(*args)
        connected = frame(client)
        assert connected['event'] == 'connected'
        snapshot = connected['data']
        disconnect(client, graceful=True)
        assert snapshot['runId'] == run_id
        wait_for(lambda: socket_count(run_id) == 1, 'only the native listening socket remains')
        return snapshot

    def action(run_id, name, wait=False):
        if not wait:
            return call('actions', 'call', '--run', run_id, name)
        reply = raw('actions', 'call', '--run', run_id, name, '--wait')
        assert reply.returncode == 0, reply.stderr
        return [json.loads(line) for line in reply.stdout.splitlines()][-1]

    def status(run_id, execution_id):
        return call('actions', 'status', '--run', run_id, '--execution', execution_id)

    app = scratch / 'built app'
    build_fixture(call, scratch / 'author source', app)
    try:
        a, b = start(), start()
        assert a != b and {a, b} <= {r['runId'] for r in call('runs', 'list')['runs']}
        requests = [
            {'id': 1, 'method': 'initialize', 'params': {'protocolVersion': '2025-11-25',
                'capabilities': {}, 'clientInfo': {'name': 'restart-smoke', 'version': '1'}}},
            {'method': 'notifications/initialized'}, {'id': 2, 'method': 'tools/list'},
            {'id': 3, 'method': 'tools/call', 'params': {'name': 'publish_fact', 'arguments': {}}},
        ]
        reply = raw('mcp', '--run', a, input=''.join(json.dumps(dict(row, jsonrpc='2.0')) + '\n' for row in requests))
        assert reply.returncode == 0, reply.stderr
        responses = {row['id']: row for row in map(json.loads, reply.stdout.splitlines())}
        assert set(responses) == {1, 2, 3}
        assert {tool['name'] for tool in responses[2]['result']['tools']} == {'hold_left', 'hold_right', 'publish_fact'}
        assert responses[3]['result']['structuredContent']['state'] == 'completed'
        right = action(a, 'hold_right')['executionId']
        other = action(b, 'hold_left')['executionId']
        waiter = spawn('actions', 'call', '--run', a, 'hold_left', '--wait')
        left = wait_for(lambda: next((x['executionId'] for x in call('runs', 'status', '--run', a)['activeExecutions']
                                     if x['name'] == 'hold_left'), None), 'waiter action accepted')
        disconnect(waiter)
        for run_id, execution in [(a, left), (a, right), (b, other)]:
            assert status(run_id, execution)['state'] == 'running'
        assert call('actions', 'cancel', '--run', a, '--execution', left)['state'] == 'cancelled'
        replacement = action(a, 'hold_left')
        assert replacement['state'] == 'running' and replacement['executionId'] != left
        assert status(a, right)['state'] == status(b, other)['state'] == 'running'
        wait_for(lambda: socket_count(a) == 1 and socket_count(b) == 1, 'disconnected MCP/wait clients released sockets')

        first = watch(a, 0)
        assert first['cursor'] == 1 and len(first['events']) == 1
        assert action(a, 'publish_fact', wait=True)['state'] == 'completed'
        resumed = watch(a, first['cursor'])
        assert resumed['cursor'] == 2 and 'gap' not in resumed
        assert [(e['runId'], e['seq'], e['payload']) for e in resumed['events']] == [(a, 2, {'done': True})]
        assert resumed['events'][0]['tickMs'] >= first['events'][0]['tickMs']
        old_event = resumed['events'][0]['eventId']
        assert not watch(b, 0)['events']

        stop(a)
        fresh = start()
        assert fresh not in (a, b)
        assert 'not registered' in denied('actions', 'status', '--run', a, '--execution', left)
        assert 'not retained' in denied('actions', 'status', '--run', fresh, '--execution', left)
        assert 'not retained' in denied('actions', 'cancel', '--run', fresh, '--execution', right)
        assert 'not registered' in denied('runs', 'connect', '--run', a, '--after', resumed['cursor'])
        assert 'non-negative safe integer' in denied('runs', 'connect', '--run', fresh, '--after', old_event)
        empty = watch(fresh, resumed['cursor'])
        assert empty['gap'] == {'after': 2, 'oldest': 1} and empty['cursor'] == 0 and empty['events'] == []
        assert action(fresh, 'publish_fact', wait=True)['state'] == 'completed'
        new = watch(fresh, 0)
        old_ids = {e['eventId'] for e in first['events'] + resumed['events']}
        assert len(new['events']) == 1 and new['events'][0]['eventId'] not in old_ids
        assert (new['events'][0]['runId'], new['events'][0]['seq']) == (fresh, 1)
        assert status(b, other)['state'] == 'running'
        stop(fresh)
        stop(b)
        print(json.dumps({'detachedClients': ['mcp after terminal', 'action follower SIGTERM', 'watch SIGTERM'],
                         'channelIsolation': True, 'resumeSequences': [1, 2], 'restartGap': empty['gap'],
                         'freshSequence': 1, 'stoppedHostsAndSocketsRemoved': True}))
    finally:
        for child in clients:
            if child.poll() is None:
                child.kill()
            child.communicate(timeout=5)
        for run_id in runs:
            raw('runs', 'stop', '--run', run_id)


if __name__ == '__main__':
    if sys.platform != 'linux' or os.getuid() == 0 or len(sys.argv) != 2:
        sys.exit('Usage (non-root disposable Linux account): python3 linux-run-restart-smoke.py /path/to/dist/domiro')
    binary = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix='domiro-restart-') as temp:
        exercise(binary, Path(temp))
