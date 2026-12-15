"""Run with <domiro-host[.exe]> [<domiro-host-embedding-smoke[.exe]>]."""

import errno
import json
import os
from pathlib import Path
from queue import Queue
import socket
import stat
import subprocess
import sys
import tempfile
from threading import Thread
import time
import uuid


HOST = Path(sys.argv[1]).resolve()
WINDOWS = os.name == 'nt'
RUN_ID = str(uuid.uuid4())
TOOL = {
    'name': 'wait', 'description': '等待', 'durationMs': 300,
    'inputSchema': {
        'type': 'object', 'required': ['values'], 'additionalProperties': False,
        'properties': {'values': {'type': 'array', 'items': {'enum': [1, 2]}, 'minItems': 2, 'maxItems': 2}},
    },
}
SLOW_TOOL = {**TOOL, 'name': 'slow', 'durationMs': 120_000}
FAST_TOOL = {**TOOL, 'name': 'fast', 'durationMs': 0}
ARGS = {'values': [1, 2]}


def connect(endpoint):
    end = time.monotonic() + 3
    while True:
        try:
            if WINDOWS:
                return open(endpoint, 'r+b', buffering=0)
            connection = socket.socket(socket.AF_UNIX)
            try:
                connection.settimeout(3)
                connection.connect(endpoint)
                return connection.makefile('rwb', buffering=0)
            finally:
                connection.close()
        except OSError:
            if time.monotonic() >= end:
                raise
            time.sleep(0.01)


def write_all(stream, data):
    view = memoryview(data)
    while view:
        count = stream.write(view)
        assert count and count > 0
        view = view[count:]


def frame(method, params=None, run_id=RUN_ID, id_=1):
    return (json.dumps({'id': id_, 'runId': run_id, 'method': method,
                        'params': params if params is not None else {}}) + '\n').encode()


def expect_error(reply, code, id_=1):
    assert reply['id'] == id_ and reply['error']['code'] == code, reply


def kernel_resources(proc):
    if not WINDOWS:
        fields = Path(f'/proc/{proc.pid}/stat').read_text().rsplit(')', 1)[1].split()
        cpu_ms = 1000 * (int(fields[11]) + int(fields[12])) // os.sysconf('SC_CLK_TCK')
        rss = int(Path(f'/proc/{proc.pid}/statm').read_text().split()[1]) * os.sysconf('SC_PAGE_SIZE')
        return cpu_ms, rss

    import ctypes as c
    from ctypes import wintypes as w

    class Counters(c.Structure):
        _fields_ = [('size', w.DWORD), ('pageFaults', w.DWORD)] + [
            (field, c.c_size_t) for field in ('peakWorkingSet', 'workingSet', 'quotaPeakPaged', 'quotaPaged',
                                              'quotaPeakNonPaged', 'quotaNonPaged', 'pagefile', 'peakPagefile')]

    process_times = c.WinDLL('kernel32', use_last_error=True).GetProcessTimes
    process_times.argtypes = [w.HANDLE] + [c.POINTER(w.FILETIME)] * 4
    process_times.restype = w.BOOL
    process_memory = c.WinDLL('psapi', use_last_error=True).GetProcessMemoryInfo
    process_memory.argtypes = [w.HANDLE, c.POINTER(Counters), w.DWORD]
    process_memory.restype = w.BOOL
    handle = int(proc._handle)
    times = [w.FILETIME() for _ in range(4)]
    assert process_times(handle, *(c.byref(t) for t in times))
    cpu_ms = sum((t.dwHighDateTime << 32) | t.dwLowDateTime for t in times[2:]) // 10000
    memory = Counters()
    memory.size = c.sizeof(memory)
    assert process_memory(handle, c.byref(memory), memory.size)
    return cpu_ms, memory.workingSet


def exercise_resources(proc, endpoint, run_id, kind):
    def raw(params):
        with connect(endpoint) as stream:
            write_all(stream, frame('runs.status', params, run_id))
            return json.loads(stream.readline())

    assert 'resources' not in raw({})['result']
    assert 'resources' not in raw({'resources': False})['result']
    for invalid in (None, 1, 'true', [], {}):
        expect_error(raw({'resources': invalid}), 'invalid_params')
    for key in ('pid', 'endpoint'):
        expect_error(raw({'resources': True, key: proc.pid}), 'invalid_params')

    previous = 0
    cpu_resolution = 2 if WINDOWS else 2 + (2000 // os.sysconf('SC_CLK_TCK'))
    for _ in range(3):
        cpu_before, rss_before = kernel_resources(proc)
        status = raw({'resources': True})['result']
        cpu_after, rss_after = kernel_resources(proc)
        assert (status['runId'], status['kind'], status['state']) == (run_id, kind, 'ready')
        counters = status['resources']
        assert set(counters) == {'scope', 'cpuTimeMs', 'residentBytes'} and counters['scope'] == 'process'
        cpu, rss = counters['cpuTimeMs'], counters['residentBytes']
        assert type(cpu) is int and cpu >= previous and cpu_before - cpu_resolution <= cpu <= cpu_after + cpu_resolution
        assert type(rss) is int and rss > 0, counters
        margin = 512 * 1024
        assert min(rss_before, rss_after) - margin <= rss <= max(rss_before, rss_after) + margin
        previous = cpu


def stop_with_pending_resource_query(proc, endpoint, run_id):
    with connect(endpoint) as stream:
        write_all(stream, frame('runs.stop', run_id=run_id) +
                  frame('runs.status', {'resources': True}, run_id, id_=2))
        assert json.loads(stream.readline())['result']['state'] == 'stopping'
        assert proc.wait(timeout=2) == 0
        try:
            following = stream.readline()
        except OSError as error:
            # The Windows CRT can report a closed named pipe as EINVAL.
            if not isinstance(error, (BrokenPipeError, ConnectionResetError)) and not (WINDOWS and error.errno == errno.EINVAL):
                raise
            following = b''
        assert not following, following


def exercise(endpoint):
    def raw(data):
        with connect(endpoint) as stream:
            write_all(stream, data)
            return json.loads(stream.readline())

    def rpc(method, params=None):
        return raw(frame(method, params))['result']

    with connect(endpoint) as stream:
        request = frame('runs.status')
        write_all(stream, request[:10])
        write_all(stream, request[10:] + frame('actions.list', id_='second'))
        status = json.loads(stream.readline())['result']
        assert status['runId'] == RUN_ID and status['projectId'] == 'smoke'
        assert status['kind'] == 'headless' and status['state'] == 'ready'
        assert 'surfaces' not in status
        assert 'behavior' not in status
        tools = json.loads(stream.readline())
        assert tools['id'] == 'second'
        assert tools['result']['tools'] == [{k: t[k] for k in ('name', 'description', 'inputSchema')}
                                             for t in (TOOL, SLOW_TOOL, FAST_TOOL)]

    expect_error(raw(frame('runs.stop', run_id=str(uuid.uuid4()))), 'wrong_run')
    expect_error(raw(b'{"a":1,"a":2}\n'), 'invalid_json', None)
    expect_error(raw(b'[' * 40 + b']' * 40 + b'\n'), 'invalid_json', None)
    expect_error(raw(b' ' * (64 * 1024 + 1) + b'\n'), 'request_too_large', None)
    for values in ([3, 2], [1], [1, 2, 1]):
        expect_error(raw(frame('actions.call', {'name': 'wait', 'arguments': {'values': values}})),
                     'invalid_arguments')
    expect_error(raw(frame('actions.call', {'name': 'wait', 'arguments': {**ARGS, 'extra': True}})),
                 'invalid_arguments')

    def start(name):
        return rpc('actions.call', {'name': name, 'arguments': ARGS})

    first = start('wait')
    second = start('slow')
    assert first['state'] == second['state'] == 'running' and first['executionId'] != second['executionId']
    first_arg = {'executionId': first['executionId']}
    second_arg = {'executionId': second['executionId']}
    cancelled = rpc('actions.cancel', second_arg)
    assert cancelled['state'] == 'cancelled' and rpc('actions.status', second_arg) == cancelled
    time.sleep(0.4)
    succeeded = rpc('actions.status', first_arg)
    assert succeeded['state'] == 'succeeded' and succeeded['elapsedMs'] == 300
    assert rpc('actions.cancel', first_arg) == succeeded

    active = [start('slow')['executionId'] for _ in range(64)]
    expect_error(raw(frame('actions.call', {'name': 'slow', 'arguments': ARGS})), 'capacity_exceeded')
    rpc('actions.cancel', {'executionId': active[0]})
    for _ in range(260):
        execution = {'executionId': start('fast')['executionId']}
        deadline = time.monotonic() + 2
        while rpc('actions.status', execution)['state'] != 'succeeded':
            assert time.monotonic() < deadline
            time.sleep(0.002)
    expect_error(raw(frame('actions.status', first_arg)), 'unknown_execution')
    assert rpc('actions.status', {'executionId': active[-1]})['state'] == 'running'
    assert rpc('runs.stop')['state'] == 'stopping'


def exercise_events(directory):
    def wait(ms):
        return {'op': 'wait', 'durationMs': ms}

    def emit(marker):
        return {'op': 'emit', 'marker': marker}

    def group(op, *children):
        return {'op': op, 'children': list(children)}

    empty_schema = {'type': 'object', 'additionalProperties': False}
    channel = {'target': 'fixture', 'name': 'body'}

    def tool(name, root, *, lane='foreground', channels=(channel,)):
        return {'name': name, 'description': '', 'inputSchema': empty_schema,
                'plan': {'root': root, 'channels': list(channels), 'lane': lane}}

    payload_schema = {'type': 'object', 'required': ['ready'], 'additionalProperties': False,
                      'properties': {'ready': {'type': 'boolean'}}}

    def public(type_, action, marker):
        return {'type': type_, 'description': 'Public fixture', 'payloadSchema': payload_schema,
                'visibility': 'public', 'scope': 'current-user',
                'publisher': {'action': action, 'marker': marker}, 'payload': {'ready': True}}

    compose = tool('compose', group('sequence', group('parallel',
        group('sequence', wait(80), emit('early')),
        group('sequence', wait(350), emit('late'))), emit('joined')))
    fast = tool('fast', emit('private'), channels=())
    slow = tool('slow', group('sequence', wait(120_000), emit('should-not-emit')))
    background = tool('background', wait(120_000), lane='background')
    burst = tool('burst', group('sequence', *[emit('record') for _ in range(255)]), channels=())
    declarations = [public('fixture.ready.v1', 'compose', 'joined'),
                    public('fixture.a.v1', 'burst', 'record'), public('fixture.b.v1', 'burst', 'record')]
    manifest_data = {'format': 'domiro.app/1', 'projectId': 'event-smoke', 'revision': 'event-smoke-rev',
                     'tools': [compose, fast, slow, background, burst], 'events': declarations}
    manifest = directory / 'events.json'

    def check_manifest(data, succeeds):
        manifest.write_text(json.dumps(data), encoding='utf-8')
        result = subprocess.run([str(HOST), '--check-manifest', str(manifest)], capture_output=True, timeout=4)
        assert (result.returncode == 0) == succeeds, result.stderr
        assert not result.stdout

    check_manifest({**manifest_data, 'events': [{**declarations[0], 'scope': 'conversation'}]}, False)
    open_payload = {**payload_schema, 'additionalProperties': True}
    check_manifest({**manifest_data, 'events': [{**declarations[0], 'payloadSchema': open_payload}]}, False)
    check_manifest({**manifest_data, 'events': [{**declarations[0], 'payload': {'ready': True, 'extra': False}}]}, False)
    check_manifest({**manifest_data, 'events': [public('unknown', 'fast', 'not-a-marker')]}, False)
    check_manifest({**manifest_data, 'tools': [{**compose, 'durationMs': 100}]}, False)
    check_manifest({**manifest_data, 'tools': [tool('too-long', group('sequence', wait(3_600_000), wait(1)))]}, False)
    check_manifest({**manifest_data, 'tools': [tool('duplicate', wait(100), channels=(channel, channel))]}, False)
    check_manifest(manifest_data, True)
    capabilities = json.loads(subprocess.check_output([str(HOST), '--capabilities'], timeout=4))
    expected = {'protocol': 'domiro.run/1', 'actionPlans': 'domiro.action/1',
                'eventStreams': 1, 'programPublisher': 1, 'nativeFrame': 1, 'scopedEvents': 1,
                'clipMarkerActions': 1, 'gripEvents': 1, 'mixedStep': 1, 'duplexConnect': 1}
    if WINDOWS:
        expected['nativeFrameActions'] = 1
    assert all(capabilities.get(key) == value for key, value in expected.items()), capabilities
    assert capabilities.get('actionPlaybackLifecycle') == 1

    def endpoint(run_id, label):
        return f'\\\\.\\pipe\\domiro-events-{run_id}' if WINDOWS else str(directory / label)

    run_a, run_b = str(uuid.uuid4()), str(uuid.uuid4())
    ep_a, ep_b = endpoint(run_a, 'a.sock'), endpoint(run_b, 'b.sock')

    def launch(run_id, path):
        return subprocess.Popen([str(HOST), '--run', run_id, '--endpoint', path,
                                 '--manifest', str(manifest)], stdout=subprocess.PIPE)

    def raw(method, params=None, run_id=run_a, path=ep_a):
        with connect(path) as stream:
            write_all(stream, frame(method, params, run_id))
            return json.loads(stream.readline())

    def rpc(method, params=None, run_id=run_a, path=ep_a):
        reply = raw(method, params, run_id, path)
        assert 'result' in reply, reply
        return reply['result']

    def call(name, run_id=run_a, path=ep_a):
        return rpc('actions.call', {'name': name, 'arguments': {}}, run_id, path)

    def args(execution):
        return {'executionId': execution['executionId']}

    def complete(execution):
        end = time.monotonic() + 3
        while True:
            status = rpc('actions.status', args(execution))
            if status['state'] != 'running':
                return status
            assert time.monotonic() < end
            time.sleep(0.005)

    with launch(run_a, ep_a) as a, launch(run_b, ep_b) as b:
        try:
            assert a.stdout.readline().strip() == b.stdout.readline().strip() == b'READY'
            initial = rpc('runs.watch')
            assert initial['runId'] == run_a and initial['cursor'] == 0 and initial['version'] == 1
            assert initial['snapshot']['capabilities'] == capabilities and not initial['events']
            assert initial['snapshot']['loadedRevision'] == 'event-smoke-rev'
            public_initial = rpc('runs.connect')
            assert (public_initial['runId'], public_initial['cursor'], public_initial['events']) == (run_a, 0, [])
            assert public_initial['mode'] == 'readWrite' and not public_initial['attached']
            assert public_initial['actionPlaybackLifecycle'] == 1
            expect_error(raw('events.watch'), 'unknown_method')
            catalog = rpc('events.list')
            assert catalog['events'] == [{key: e[key] for key in ('type', 'description', 'payloadSchema')}
                                         for e in declarations]
            expect_error(raw('runs.connect', {'type': 'execution.marker'}), 'unknown_event_type')
            expect_error(raw('runs.connect', {'scope': 'other'}), 'invalid_params')
            expect_error(raw('runs.watch', {'after': -1}), 'invalid_params')
            expect_error(raw('runs.connect', {'after': 0}, run_b, ep_a), 'wrong_run')

            other = call('slow', run_b, ep_b)
            first = call('compose')
            finish = complete(first)
            assert finish['state'] == 'succeeded' and finish['durationMs'] == finish['elapsedMs'] == 350
            assert finish['finishedAtMs'] - finish['startedAtMs'] == 350
            diagnostic = rpc('runs.watch', {'after': 0})
            assert [e['type'] for e in diagnostic['events']] == [
                'execution.accepted', 'execution.marker', 'execution.marker', 'execution.marker', 'execution.terminal']
            assert all(e['runId'] == run_a and e['executionId'] == first['executionId'] for e in diagnostic['events'])
            assert [e['marker'] for e in diagnostic['events'][1:4]] == ['early', 'late', 'joined']
            assert [e['tickMs'] - finish['startedAtMs'] for e in diagnostic['events'][1:4]] == [80, 350, 350]
            public_batch = rpc('runs.connect', {'after': 0, 'type': 'fixture.ready.v1'})
            assert public_batch['events'] == [{'runId': run_a, 'seq': 1, 'eventId': f'{run_a}:public:1',
                'type': 'fixture.ready.v1', 'tickMs': finish['finishedAtMs'], 'payload': {'ready': True}}]
            assert not rpc('runs.connect', {'after': 0}, run_b, ep_b)['events']
            expect_error(raw('actions.status', args(first), run_b, ep_b), 'unknown_execution')
            expect_error(raw('actions.status', args(other)), 'unknown_execution')

            cancelled = call('slow')
            active = rpc('runs.status')['activeExecutions']
            assert [e['executionId'] for e in active] == [cancelled['executionId']]
            final = rpc('actions.cancel', args(cancelled))
            replacement = call('slow')
            latest = call('slow')
            assert rpc('actions.status', args(replacement))['cancellation'] == 'interrupted'
            assert rpc('actions.status', args(latest))['state'] == 'running'
            rpc('actions.cancel', args(latest))
            assert final['state'] == 'cancelled' and final['cancellation'] == 'requested'
            assert rpc('actions.status', args(cancelled)) == final
            prior = rpc('runs.watch', {'after': diagnostic['cursor']})
            assert [e['type'] for e in prior['events']] == ['execution.accepted', 'execution.terminal'] * 3
            assert [e['cancellation'] for e in prior['events'] if e['type'] == 'execution.terminal'] == [
                'requested', 'interrupted', 'requested']

            low = call('background')
            assert low['lane'] == 'background'
            high = call('slow')
            assert rpc('actions.status', args(low))['cancellation'] == 'interrupted'
            preempted = rpc('runs.watch', {'after': prior['cursor']})
            assert [(e['executionId'], e['type']) for e in preempted['events']] == [
                (low['executionId'], 'execution.accepted'), (low['executionId'], 'execution.terminal'),
                (high['executionId'], 'execution.accepted')]
            rpc('actions.cancel', args(high))

            assert complete(call('fast'))['state'] == 'succeeded'
            assert rpc('runs.connect', {'after': 1})['events'] == []
            assert complete(call('burst'))['state'] == 'succeeded'
            gap = rpc('runs.watch', {'after': 0})
            assert gap['gap']['oldest'] == gap['cursor'] - 255 and gap['gap']['after'] == 0
            assert gap['snapshot']['runId'] == run_a and not gap['events']
            public_gap = rpc('runs.connect', {'after': 1})
            assert public_gap['gap'] == {'after': 1, 'oldest': public_gap['cursor'] - 255}
            assert 'snapshot' not in public_gap and not public_gap['events']
            after = public_gap['gap']['oldest'] - 1
            filtered = rpc('runs.connect', {'after': after, 'type': 'fixture.ready.v1'})
            assert filtered['cursor'] == after + 64 and not filtered['events'] and 'gap' not in filtered
            retained = rpc('runs.connect', {'after': after, 'type': 'fixture.b.v1'})
            assert retained['cursor'] == after + 64
            assert len(retained['events']) == 32 and all(e['type'] == 'fixture.b.v1' for e in retained['events'])
            ahead = rpc('runs.connect', {'after': public_gap['cursor'] + 1})
            assert ahead['gap']['after'] == public_gap['cursor'] + 1 and ahead['cursor'] == public_gap['cursor']
            assert rpc('runs.stop')['state'] == 'stopping' and a.wait(timeout=4) == 0
            assert rpc('actions.status', args(other), run_b, ep_b)['state'] == 'running'
            assert rpc('runs.stop', run_id=run_b, path=ep_b)['state'] == 'stopping' and b.wait(timeout=4) == 0
        finally:
            for proc in (a, b):
                if proc.poll() is None:
                    proc.kill()


def exercise_embedding(directory, driver):
    manifest = directory / 'embedding.json'
    manifest.write_text(json.dumps({
        'format': 'domiro.app/1', 'projectId': 'embedding', 'tools': [
            {'name': 'animate', 'description': '', 'inputSchema': {'type': 'object'},
             'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': 'pose'}}}
        ]}), encoding='utf-8')
    for mode in ('invalid', 'stale-snapshot', 'rpc', 'external-idle', 'external-peer'):
        run_id = str(uuid.uuid4())
        endpoint = f'\\\\.\\pipe\\domiro-embedding-{run_id}' if WINDOWS else str(directory / 'embed.sock')
        command = [str(driver), run_id, endpoint, str(manifest),
                   'external' if mode.startswith('external') else mode]
        if mode in ('invalid', 'stale-snapshot'):
            result = subprocess.run(command, capture_output=True, timeout=3)
            reason = b'invalid surface' if mode == 'invalid' else b'manifest changed'
            assert result.returncode == 1 and not result.stdout and reason in result.stderr
            continue

        def request(method, params=None):
            with connect(endpoint) as stream:
                write_all(stream, frame(method, params, run_id))
                return json.loads(stream.readline())['result']

        def raw_status(params):
            with connect(endpoint) as stream:
                write_all(stream, frame('runs.status', params, run_id))
                return json.loads(stream.readline())

        def playback(instance, clip):
            return raw_status({'playback': {'instance': instance, 'clip': clip}})

        with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
            try:
                assert proc.stdout.readline().strip() == b'READY'
                if mode == 'rpc':
                    status = request('runs.status')
                    assert status['kind'] == 'desktop' and status['state'] == 'ready'
                    assert status['surfaces'] == [{'id': 'main', 'layer': 'window', 'width': 640, 'height': 480}]
                    exercise_resources(proc, endpoint, run_id, 'desktop')
                    assert 'playback' not in status
                    assert playback('pet', 'wave 动画')['result']['playback'] is None
                    for invalid in (None, {}, {'instance': 'pet'}, {'instance': 'pet', 'clip': 1},
                                    {'instance': '*', 'clip': 'wave'}, {'instance': 'a' * 97, 'clip': 'wave'},
                                    {'instance': 'pet', 'clip': 'wave\0'}, {'instance': 'pet', 'clip': 'wave\u00a0'},
                                    {'instance': 'pet', 'clip': 'wave', 'other': 1}):
                        expect_error(raw_status({'playback': invalid}), 'invalid_params')
                    expect_error(raw_status({'resources': False, 'playback': {'instance': 'pet', 'clip': 'wave'}}),
                                 'invalid_params')
                    assert 'playback' not in request('runs.watch')['snapshot']
                    request('actions.list')
                    request('actions.call', {'name': 'animate', 'arguments': {}})
                    assert proc.stdout.readline().strip() == b'MARKER animate pose'
                    active = playback('pet', 'wave 动画')['result']
                    assert active['runId'] == run_id and active['surfaces'] == status['surfaces']
                    assert active['playback'] == {'instance': 'pet', 'clip': 'wave 动画',
                                                  'seconds': 0.75, 'duration': 1.5, 'rate': 0.125,
                                                  'paused': True, 'loop': True}
                    assert playback('pet', 'endpoint')['result']['playback'] == {
                        'instance': 'pet', 'clip': 'endpoint', 'seconds': 1, 'duration': 1,
                        'rate': 8, 'paused': False, 'loop': False}
                    assert playback('Pet', 'wave 动画')['result']['playback'] is None
                    assert playback('pet', 'wrong')['result']['playback'] is None
                    for invalid_counter in ('nonfinite', 'beyond', 'bad-rate', 'throw'):
                        expect_error(playback('pet', invalid_counter), 'presentation_unavailable')
                    stop_with_pending_resource_query(proc, endpoint, run_id)
                elif mode == 'external-peer':
                    with connect(endpoint) as stream:
                        write_all(stream, frame('runs.status', run_id=run_id))
                        assert json.loads(stream.readline())['result']['runId'] == run_id
                        # Leave the authorized peer connected without another frame.
                        proc.stdin.write(b'close\n')
                        proc.stdin.flush()
                        assert proc.wait(timeout=1) == 0
                else:
                    proc.stdin.write(b'close\n')
                    proc.stdin.flush()
                    assert proc.wait(timeout=1) == 0
                assert proc.stdout.read().strip() == (b'STOPPED 9' if mode == 'rpc' else b'STOPPED')
                if not WINDOWS:
                    assert not Path(endpoint).exists()
            finally:
                if proc.poll() is None:
                    proc.kill()


def exercise_program_publisher(directory, driver):
    manifest = directory / 'program.json'
    declaration = {'type': 'fixture.submitted.v1', 'description': 'Explicit program publication',
                   'visibility': 'public', 'scope': 'current-user',
                   'payloadSchema': {'type': 'object', 'required': ['message'], 'additionalProperties': False,
                                     'properties': {'message': {'type': 'string', 'enum': ['hello']}}},
                   'publisher': {'program': 'author'}}
    data = {'format': 'domiro.app/1', 'projectId': 'program-smoke', 'tools': [], 'events': [declaration]}
    for invalid in ([{**declaration, 'publisher': {'panel': 'panel', 'form': 'form', 'submit': 'submit'},
                      'fields': {'message': 'publicText'}}],
                    [{**declaration, 'publisher': {'program': ''}}],
                    [{**declaration, 'type': 'entry.submit'}],
                    [{**declaration, 'payload': {'message': 'hello'}}],
                    [declaration, declaration]):
        manifest.write_text(json.dumps({**data, 'events': invalid}), encoding='utf-8')
        assert subprocess.run([str(HOST), '--check-manifest', str(manifest)],
                              capture_output=True, timeout=3).returncode != 0
    manifest.write_text(json.dumps(data), encoding='utf-8')
    subprocess.run([str(HOST), '--check-manifest', str(manifest)], check=True, timeout=3)

    def launch(label):
        run_id = str(uuid.uuid4())
        endpoint = f'\\\\.\\pipe\\domiro-program-{run_id}' if WINDOWS else str(directory / f'{label}.sock')
        proc = subprocess.Popen([str(driver), run_id, endpoint, str(manifest), 'program'],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        return proc, run_id, endpoint

    def rpc(endpoint, run_id, method, params=None):
        with connect(endpoint) as stream:
            write_all(stream, frame(method, params, run_id))
            return json.loads(stream.readline())

    def command(proc, name):
        proc.stdin.write(name + b'\n')
        proc.stdin.flush()
        return proc.stdout.readline().strip()

    a, run_a, ep_a = launch('program-a')
    b, run_b, ep_b = launch('program-b')
    with a, b:
        try:
            assert a.stdout.readline().strip() == b.stdout.readline().strip() == b'READY'
            attempt = {'program': 'author', 'type': declaration['type'], 'payload': {'message': 'hello'}}
            expect_error(rpc(ep_a, run_a, 'events.publish', attempt), 'unknown_method')
            expect_error(rpc(ep_a, run_a, 'actions.call', {'name': 'submit', 'arguments': attempt}), 'unknown_action')
            for rejected in (b'extra', b'missing', b'invalid-schema', b'invalid-utf8', b'oversized', b'wrong-program', b'wrong-type'):
                assert command(a, rejected) == b'REJECTED', rejected
            assert rpc(ep_a, run_a, 'runs.connect', {'after': 0})['result']['events'] == []
            original = command(a, b'commit').decode()
            repeated = command(a, b'commit').decode()
            events = rpc(ep_a, run_a, 'runs.connect', {'after': 0})['result']['events']
            assert original != repeated and [event['eventId'] for event in events] == [original, repeated]
            for seq, event in enumerate(events, 1):
                assert event == {'runId': run_a, 'seq': seq, 'eventId': event['eventId'], 'type': declaration['type'],
                                 'tickMs': event['tickMs'], 'payload': {'message': 'hello'}}
            assert not rpc(ep_a, run_a, 'runs.watch', {'after': 0})['result']['events']
            assert not rpc(ep_b, run_b, 'runs.connect', {'after': 0})['result']['events']
            expect_error(rpc(ep_a, run_b, 'runs.connect', {'after': 0}), 'wrong_run')
            assert command(a, b'close') == b'STOPPED' and a.wait(timeout=2) == 0
            assert command(b, b'close') == b'STOPPED' and b.wait(timeout=2) == 0
        finally:
            for proc in (a, b):
                if proc.poll() is None:
                    proc.kill()


def exercise_duplex(directory, driver):
    ident = str(uuid.uuid4())
    endpoint = f'\\\\.\\pipe\\domiro-duplex-{ident}' if WINDOWS else str(directory / 'duplex.sock')
    manifest = directory / 'duplex.json'
    schema = {'type': 'object', 'additionalProperties': False, 'required': ['label'],
              'properties': {'label': {'type': 'string'}}}
    manifest.write_text(json.dumps({
        'format': 'domiro.app/1', 'projectId': 'duplex', 'tools': [],
        'inboundMessages': [{'type': 'receive', 'description': 'Explicit intake', 'payloadSchema': schema}],
    }), encoding='utf-8')
    def call(stream, id_, method, params=None):
        write_all(stream, frame(method, params, ident, id_))
        return json.loads(stream.readline())
    with subprocess.Popen([str(driver), ident, endpoint, str(manifest), 'duplex'],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
        try:
            assert process.stdout.readline().strip() == b'READY'
            with connect(endpoint) as first, connect(endpoint) as second, connect(endpoint) as viewer:
                assert call(first, 1, 'runs.connect', {'attach': True})['result']['attached']
                assert process.stdout.readline().strip() == b'ATTACHED 1'
                assert call(second, 1, 'runs.connect', {'attach': True})['result']['attached']
                assert process.stdout.readline().strip() == b'ATTACHED 2'
                attach = call(viewer, 1, 'runs.connect', {'readOnly': True})['result']
                assert attach['mode'] == 'readOnly' and not attach['attached']
                params = {'type': 'receive', 'payload': {'label': 'accepted by native app'}}
                expect_error(call(viewer, 2, 'messages.send', params), 'permission_denied', 2)
                expect_error(call(first, 2, 'messages.send', {**params, 'payload': {'unexpected': True}}),
                             'invalid_params', 2)
                assert call(first, 3, 'messages.send', params) == {'id': 3, 'result': {'accepted': True}}
                expect_error(call(second, 2, 'messages.send', {**params, 'payload': {'label': 'declined'}}),
                             'message_not_accepted', 2)
                assert call(viewer, 3, 'events.list')['result']['events'] == []
                second.close()
                assert process.stdout.readline().strip() == b'ATTACHED 1'
                assert call(first, 4, 'runs.status')['result']['state'] == 'ready'
            assert process.stdout.readline().strip() == b'ATTACHED 0'
            with connect(endpoint) as client:
                assert call(client, 1, 'runs.stop')['result']['state'] == 'stopping'
            assert process.stdout.readline().strip() == b'STOPPED'
            assert process.wait(timeout=4) == 0 and not process.stderr.read()
        finally:
            if process.poll() is None:
                process.kill()


def exercise_grip_publisher(directory, driver, grant=None):
    manifest = directory / 'grip.json'
    schema = {'type': 'object', 'additionalProperties': False, 'required': ['label'],
              'properties': {'label': {'type': 'string'}}}
    events = [
        {'type': f'grip.{phase}', 'visibility': 'public', 'scope': scope, 'description': '',
         'publisher': {'grab': {'instance': 'pet', 'phase': phase}}, 'payloadSchema': schema,
         'payload': {'label': label}}
        for phase, scope, label in [
            ('pressed', 'current-user', 'picked'), ('released', 'current-user', 'placed'),
            ('cancelled', {'permission': 'grip.read', 'session': 'test'}, 'interrupted')]]
    grab = {'instance': 'pet', 'mesh': 'pet.obj', 'face': 'face', 'mode': 'static',
            'ranges': [{'offset': 0, 'count': 1}], 'moveRanges': [{'offset': 0, 'count': 1}]}
    data = {'format': 'domiro.app/1', 'projectId': 'grip-smoke', 'tools': [], 'events': events,
            'interaction': {'grabs': [grab, {**grab, 'instance': 'no-route'}]}}

    def check(app, valid):
        manifest.write_text(json.dumps(app), encoding='utf-8')
        result = subprocess.run([str(HOST), '--check-manifest', str(manifest)], capture_output=True, timeout=4)
        assert (result.returncode == 0) == valid, result.stderr

    def replace_first(**kwargs):
        return {**data, 'events': [{**events[0], **kwargs}, *events[1:]]}

    check({**data, 'interaction': {}}, False)
    check({**data, 'events': [*events, {**events[0], 'type': 'duplicate', 'scope': events[2]['scope']}]}, False)
    for selector in ({'instance': '*', 'phase': 'pressed'}, {'instance': 'pet', 'phase': 'dragging'},
                     {'instance': 'another', 'phase': 'pressed'}, {'instance': 'a' * 97, 'phase': 'pressed'},
                     {'instance': 'pet', 'phase': 'pressed', 'point': [1, 2]}):
        check(replace_first(publisher={'grab': selector}), False)
    check(replace_first(publisher={**events[0]['publisher'], 'action': 'not-mixed'}), False)
    check(replace_first(payload={'label': 'picked', 'point': [1, 2]}), False)
    check(replace_first(payloadSchema={**schema, 'additionalProperties': True}), False)
    check(data, True)

    def launch(label, mode):
        run = str(uuid.uuid4())
        endpoint = f'\\\\.\\pipe\\domiro-grip-{run}' if WINDOWS else str(directory / f'{label}.sock')
        proc = subprocess.Popen([str(driver), run, endpoint, str(manifest), mode],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        output = Queue()
        def read_output():
            for line in proc.stdout:
                output.put(line.decode().strip())
        Thread(target=read_output, daemon=True).start()
        return proc, run, endpoint, output

    def line(target):
        return target[3].get(timeout=4)

    def send(target, text):
        write_all(target[0].stdin, (text + '\n').encode())
        target[0].stdin.flush()

    def publish(target, instance, phase, expected=None):
        send(target, json.dumps([instance, phase]))
        if expected:
            assert json.loads(line(target)) == {key: expected[key] for key in ('type', 'payload')}
        assert line(target) == ('COMMITTED' if expected else 'REJECTED')

    def raw(target, method, params=None, *, run=None):
        with connect(target[2]) as stream:
            write_all(stream, frame(method, params, run or target[1]))
            return json.loads(stream.readline())

    a, b, h = launch('grip-a', 'grip'), launch('grip-b', 'grip'), launch('grip-h', 'headless-grip')
    with a[0], b[0], h[0]:
        try:
            assert line(a) == line(b) == line(h) == 'READY'
            expect_error(raw(a, 'events.publish', {'instance': 'pet', 'phase': 'pressed'}), 'unknown_method')
            for selector in (('Pet', 'pressed'), ('no-route', 'pressed'), ('pet', 'dragging'), ('pet\0', 'released')):
                publish(a, *selector)
            publish(h, 'pet', 'pressed')
            assert raw(h, 'runs.connect', {'after': 0})['result']['events'] == []
            for index in (0, 2, 1):
                publish(a, 'pet', events[index]['publisher']['grab']['phase'], events[index])
            watcher = raw(a, 'runs.connect', {'after': 0})['result']
            assert watcher['cursor'] == 3 and 'gap' not in watcher
            for entry, i, seq in zip(watcher['events'], (0, 1), (1, 3), strict=True):
                assert entry == {'runId': a[1], 'seq': seq, 'eventId': f'{a[1]}:public:{seq}',
                                 'type': events[i]['type'], 'tickMs': entry['tickMs'], 'payload': events[i]['payload']}
            expect_error(raw(a, 'runs.connect', {'type': 'grip.cancelled'}), 'unknown_event_type')
            expect_error(raw(a, 'runs.connect', {'after': 0}, run=b[1]), 'wrong_run')
            expect_error(raw(a, 'runs.connect', {'after': 0, 'ticket': '0' * 64}, run=b[1]), 'permission_denied')
            assert raw(b, 'runs.connect', {'after': 0})['result']['events'] == []
            assert raw(a, 'runs.watch', {'after': 0})['result']['events'] == []
            if grant:
                token, path = grant(a[1], 'grip.read', 'test')
                scoped = raw(a, 'runs.connect', {'after': 0, 'ticket': token, 'type': 'grip.cancelled'})['result']
                assert [(e['seq'], e['payload']) for e in scoped['events']] == [(2, events[2]['payload'])]
                expect_error(raw(b, 'runs.connect', {'after': 0, 'ticket': token}), 'permission_denied')
                path.unlink()
                expect_error(raw(a, 'runs.connect', {'after': 0, 'ticket': token}), 'permission_denied')
            for run in (a, b, h):
                assert raw(run, 'runs.stop')['result']['state'] == 'stopping' and line(run) == 'STOPPED'
                publish(run, 'pet', 'pressed')
                send(run, 'done')
                assert run[0].wait(timeout=4) == 0
        finally:
            for run in (a, b, h):
                if run[0].poll() is None:
                    run[0].kill()


def exercise_presentation(directory, driver):
    manifest = directory / 'presentation.json'
    schema = {'type': 'object', 'required': ['text'], 'additionalProperties': False,
              'properties': {'text': {'type': 'string'}}}
    plan = {'lane': 'foreground', 'channels': [], 'root': {'op': 'sequence', 'children': [
        {'op': 'emit', 'marker': 'first'}, {'op': 'wait', 'durationMs': 800}, {'op': 'emit', 'marker': 'last'}]}}
    stop_plan = {**plan, 'root': {'op': 'sequence', 'children': [
        {'op': 'emit', 'marker': 'first'},
        {'op': 'playUntilMarker', 'instance': 'fixture', 'clip': 'hold', 'marker': 'never', 'timeoutMs': 3_600_000},
        {'op': 'emit', 'marker': 'last'}]}}
    public = {'type': 'fixture.ready.v1', 'description': '', 'visibility': 'public', 'scope': 'current-user',
              'payloadSchema': {'type': 'object', 'additionalProperties': False},
              'publisher': {'action': 'paint', 'marker': 'first'}, 'payload': {}}
    manifest.write_text(json.dumps({'format': 'domiro.app/1', 'projectId': 'presentation',
        'tools': [{'name': name, 'description': '', 'inputSchema': schema, 'plan': tool_plan}
                  for name, tool_plan in [('paint', plan), ('paint-stop', stop_plan)]],
        'events': [public]}), encoding='utf-8')
    run_id = str(uuid.uuid4())
    endpoint = f'\\\\.\\pipe\\domiro-presentation-{run_id}' if WINDOWS else str(directory / 'presentation.sock')
    command = [str(driver), run_id, endpoint, str(manifest), 'presentation']

    def raw(method, params=None, *, target=endpoint, request_run=run_id):
        with connect(target) as stream:
            write_all(stream, frame(method, params, request_run))
            return json.loads(stream.readline())

    def rpc(method, params=None):
        return raw(method, params)['result']

    def start(text, name='paint'):
        return rpc('actions.call', {'name': name, 'arguments': {'text': text}})['executionId']

    other_id = str(uuid.uuid4())
    other_endpoint = (f'\\\\.\\pipe\\domiro-presentation-{other_id}' if WINDOWS
                      else str(directory / 'other-presentation.sock'))
    other_command = [str(driver), other_id, other_endpoint, str(manifest), 'presentation']

    def submit(proc, value):
        proc.stdin.write((value + '\n').encode())
        proc.stdin.flush()

    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc, \
         subprocess.Popen(other_command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as other:
        try:
            assert proc.stdout.readline().strip() == b'READY'
            assert other.stdout.readline().strip() == b'READY'
            expect_error(raw('actions.call', {'name': 'paint', 'arguments': {'text': 7}}), 'invalid_arguments')
            first, second = start('first-private'), start('second-private')
            until = time.monotonic() + 2
            while True:
                diagnostic = rpc('runs.watch', {'after': 0})
                entered = {e['executionId'] for e in diagnostic['events'] if e.get('marker') == 'first'}
                if entered == {first, second}:
                    break
                assert time.monotonic() < until
                time.sleep(0.005)
            cancelled = rpc('actions.cancel', {'executionId': first})
            assert cancelled['state'] == 'cancelled'
            until = time.monotonic() + 3
            while True:
                completed = rpc('actions.status', {'executionId': second})
                if completed['state'] == 'succeeded':
                    break
                assert time.monotonic() < until
                time.sleep(0.01)
            diagnostic = rpc('runs.watch', {'after': 0})
            published = rpc('runs.connect', {'after': 0})
            assert [(e['executionId'], e['marker']) for e in diagnostic['events'] if 'marker' in e] == [
                (first, 'first'), (second, 'first'), (second, 'last')]
            # The legacy public publisher can emit, but only its static payload.
            assert [e['payload'] for e in published['events']] == [{}, {}]
            # Read the owner's answers after exit; RPC polls confirm the commit occurred.
            submit(proc, second.replace(run_id, other_id))
            submit(proc, second.replace(':', ':0'))
            submit(proc, run_id + ':99999')
            submit(proc, '!' + second)
            submit(proc, second)
            submit(other, second)
            until = time.monotonic() + 2
            while True:
                rejection = rpc('runs.watch', {'after': diagnostic['cursor']})
                if rejection['events']:
                    break
                assert time.monotonic() < until
                time.sleep(0.005)
            assert len(rejection['events']) == 1
            event = rejection['events'][0]
            assert event == {'type': 'presentation.rejected', 'reason': 'pose_rejected', 'runId': run_id,
                             'executionId': second, 'seq': diagnostic['cursor'] + 1, 'tickMs': event['tickMs']}
            assert event['tickMs'] >= completed['finishedAtMs']
            assert rpc('actions.status', {'executionId': second}) == completed
            assert rpc('runs.connect', {'after': 0}) == published
            assert not raw('runs.watch', {'after': 0}, target=other_endpoint, request_run=other_id)['result']['events']
            expect_error(raw('runs.watch', {'after': 0}, target=other_endpoint), 'wrong_run')
            expect_error(raw('presentation.reject', {'executionId': second, 'reason': 'pose_rejected'}), 'unknown_method')
            public_wire = json.dumps([diagnostic, published, rejection, cancelled, completed, rpc('runs.status')])
            assert 'first-private' not in public_wire and 'second-private' not in public_wire
            stopping = start('stopping-private', 'paint-stop')
            until = time.monotonic() + 3
            while not any(e.get('executionId') == stopping and e.get('marker') == 'first'
                          for e in rpc('runs.watch', {'after': rejection['cursor']})['events']):
                assert time.monotonic() < until
                time.sleep(0.005)
            submit(proc, 'done')
            submit(other, 'done')
            assert raw('runs.stop', target=other_endpoint, request_run=other_id)['result']['state'] == 'stopping'
            assert other.wait(timeout=2) == 0 and other.stdout.read().splitlines() == [b'NOT-REPORTED', b'STOPPED']
            assert rpc('runs.stop')['state'] == 'stopping' and proc.wait(timeout=2) == 0
            output = proc.stdout.read().splitlines()
            assert [line for line in output if line in (b'REPORTED', b'NOT-REPORTED')] == [b'NOT-REPORTED'] * 4 + [b'REPORTED']
            observed = [json.loads(line) for line in output if line.startswith(b'[')]
            assert observed[:3] == [['paint', 'first', first, 'first-private'],
                                    ['paint', 'first', second, 'second-private'],
                                    ['paint', 'last', second, 'second-private']]
            assert observed[3:] == [['paint-stop', 'first', stopping, 'stopping-private']]
            pending, = [line.split() for line in output if line.startswith(b'START ')]
            assert pending[2:] == [b'fixture', b'hold', b'never']
            assert [line for line in output if line.startswith(b'CANCEL ')] == [b'CANCEL ' + pending[1]]
            assert b'MARKER paint last' in output and output[-1] == b'STOPPED'
        finally:
            for child in (proc, other):
                if child.poll() is None:
                    child.kill()


def exercise_native_presentation(directory, driver):
    node = {'op': 'playUntilMarker', 'instance': 'pet', 'clip': 'wave', 'marker': 'peak', 'timeoutMs': 3000}
    tool = {'name': 'play', 'description': '', 'inputSchema': {'type': 'object'},
            'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'sequence', 'children': [
                node, {'op': 'emit', 'marker': 'next'}]}}}

    def with_node(name, root, lane='foreground'):
        return {**tool, 'name': name, 'plan': {**tool['plan'], 'root': root, 'lane': lane}}

    marker = {'op': 'emit', 'marker': 'next'}

    def group(op, *children):
        return {'op': op, 'children': list(children)}

    parallel = with_node('both', group('sequence', group('parallel', node, {**node, 'instance': 'peer'}), marker))
    emit_route = with_node('emits', {'op': 'emit', 'marker': 'published'})
    public = {'type': 'fixture.emit', 'description': '', 'visibility': 'public', 'scope': 'current-user',
              'payloadSchema': {'type': 'object', 'additionalProperties': False}, 'payload': {},
              'publisher': {'action': 'emits', 'marker': 'published'}}

    manifest = directory / 'clip.json'
    app = {'format': 'domiro.app/1', 'projectId': 'clip', 'tools': [
        tool, with_node('background', node, 'background'),
        with_node('timeout', {**node, 'timeoutMs': 90}),
        with_node('reject', {**node, 'clip': 'reject'})]}
    def check(data, valid):
        manifest.write_text(json.dumps(data), encoding='utf-8')
        result = subprocess.run([str(HOST), '--check-manifest', str(manifest)], capture_output=True, timeout=4)
        assert (result.returncode == 0) == valid, result.stderr

    for invalid in ({**node, 'timeoutMs': 0}, {**node, 'marker': 'peak\0secret'},
                    group('parallel', node, node), {**node, 'plugin': 'not-allowed'}):
        check({**app, 'tools': [with_node('invalid', invalid)]}, False)

    removed = {'op': 'flyPanel', 'panel': 'inbox', 'marker': 'arrive', 'timeoutMs': 3000}
    check({**app, 'tools': [with_node('obsolete', removed)], 'presentation': {'bindings': [
        {'action': 'obsolete', 'marker': 'arrive', 'op': 'panel.flight', 'panel': 'inbox',
         'instance': 'pet', 'mesh': 'body', 'joint': 'hand', 'localPoint': [0, 0, 0], 'to': [30, 30],
         'size': [160, 120], 'durationMs': 300, 'arcDip': 10}]}}, False)
    check({**app, 'tools': [with_node('too-many', group('sequence', *([node] * 129)))]}, False)
    app['tools'].extend([parallel, emit_route])
    app['events'] = [public]

    check(app, True)

    def launch(label, desktop):
        run_id = str(uuid.uuid4())
        endpoint = f'\\\\.\\pipe\\domiro-clip-{run_id}' if WINDOWS else str(directory / f'{label}.sock')
        argv = ([str(driver), run_id, endpoint, str(manifest), 'clip'] if desktop else
                [str(HOST), '--run', run_id, '--endpoint', endpoint, '--manifest', str(manifest)])
        return (subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE), run_id, endpoint)

    def raw(target, method, params=None):
        with connect(target[2]) as stream:
            write_all(stream, frame(method, params, target[1]))
            return json.loads(stream.readline())

    def call(target, name):
        return raw(target, 'actions.call', {'name': name, 'arguments': {}})

    def line(target):
        return target[0].stdout.readline().decode().strip()

    def send(target, value):
        target[0].stdin.write((value + '\n').encode())
        target[0].stdin.flush()

    def started(target, name='play', clip='wave'):
        execution = call(target, name)['result']
        start, ticket, instance, actual_clip, marker = line(target).split()
        assert (start, instance, actual_clip, marker) == ('START', 'pet', clip, 'peak')
        return ticket, {'executionId': execution['executionId']}

    def finish(target, args, state, reason=None, code=0):
        end = time.monotonic() + 2
        while True:
            status = raw(target, 'actions.status', args)['result']
            if status['state'] != 'running':
                break
            assert time.monotonic() < end
            time.sleep(0.005)
        assert status['state'] == state
        if reason:
            assert status['failure'] == {'operation': 'playUntilMarker', 'reason': reason, 'code': code}
            trace = raw(target, 'runs.watch', {'after': 0})['result']['events']
            terminal = next(e for e in trace if e['type'] == 'execution.terminal' and e['executionId'] == args['executionId'])
            assert terminal['state'] == 'failed' and terminal['failure'] == status['failure']
        return status

    a, b, headless = launch('clip-a', True), launch('clip-b', True), launch('clip-head', False)
    with a[0], b[0], headless[0]:
        try:
            assert line(a) == line(b) == line(headless) == 'READY'
            expect_error(call(headless, 'play'), 'presentation_unavailable')
            expect_error(call(headless, 'both'), 'presentation_unavailable')
            assert not raw(headless, 'runs.status')['result']['activeExecutions']
            first, execution = started(a)
            foreign, foreign_execution = started(b)
            assert first != foreign
            expect_error(raw(a, 'clips.complete', {'ticket': first, 'success': True}), 'unknown_method')
            send(b, '+' + first)
            assert line(b) == 'STALE'
            send(a, '+' + first)
            assert line(a) == 'QUEUED'
            # No RPC pumps A while we wait for the next authored marker.
            assert line(a) == 'MARKER play next'
            finish(a, execution, 'succeeded')
            send(a, '+' + first)
            assert line(a) == 'STALE'
            send(b, '-' + foreign)
            assert line(b) == 'QUEUED' and line(b) == f'CANCEL {foreign}'
            finish(b, foreign_execution, 'failed', 'reported', 2)
            timed, timed_execution = started(a, 'timeout')
            assert line(a) == f'CANCEL {timed}'
            finish(a, timed_execution, 'failed', 'timed_out')
            send(a, '+' + timed)
            assert line(a) == 'STALE'
            rejected, rejected_execution = started(a, 'reject', 'reject')
            assert line(a) == f'CANCEL {rejected}'
            finish(a, rejected_execution, 'failed', 'reported', 1)
            old, old_execution = started(a, 'background')
            newer = call(a, 'play')['result']
            assert line(a) == f'CANCEL {old}'
            new = line(a).split()[1]
            assert new != old
            assert finish(a, old_execution, 'cancelled')['cancellation'] == 'interrupted'
            send(a, '+' + old)
            assert line(a) == 'STALE'
            assert raw(a, 'actions.cancel', {'executionId': newer['executionId']})['result']['state'] == 'cancelled'
            assert line(a) == f'CANCEL {new}'
            send(a, '+' + new)
            assert line(a) == 'STALE'
            # Distinct playback channels within a generic parallel group must
            # both complete before the sequence can emit its next marker.
            cursor = raw(a, 'runs.watch')['result']['cursor']
            public_cursor = raw(a, 'runs.connect')['result']['cursor']
            mixed = call(a, 'both')['result']
            pending = [line(a).split(), line(a).split()]
            assert all(kind == 'START' and clip == 'wave' and mark == 'peak'
                       for kind, _, _, clip, mark in pending)
            tickets = {instance: ticket for _, ticket, instance, _, _ in pending}
            assert set(tickets) == {'pet', 'peer'} and tickets['pet'] != tickets['peer']
            send(b, '+' + tickets['peer'])
            assert line(b) == 'STALE'
            send(a, '+' + tickets['pet'])
            assert line(a) == 'QUEUED'
            mixed_id = {'executionId': mixed['executionId']}
            assert raw(a, 'actions.status', mixed_id)['result']['state'] == 'running'
            send(a, '+' + tickets['peer'])
            assert line(a) == 'QUEUED' and line(a) == 'MARKER both next'
            finish(a, mixed_id, 'succeeded')
            trace = raw(a, 'runs.watch', {'after': cursor})['result']['events']
            assert [(e['name'], e['marker']) for e in trace if e['type'] == 'execution.marker'] == [('both', 'next')]
            assert not raw(a, 'runs.connect', {'after': public_cursor})['result']['events']
            published = call(a, 'emits')['result']
            assert line(a) == 'MARKER emits published'
            finish(a, {'executionId': published['executionId']}, 'succeeded')
            assert [e['type'] for e in raw(a, 'runs.connect', {'after': public_cursor})['result']['events']] == ['fixture.emit']

            shutdown, _ = started(a)
            assert raw(a, 'runs.stop')['result']['state'] == 'stopping'
            assert line(a) == f'CANCEL {shutdown}' and line(a) == 'STOPPED'
            send(a, '+' + shutdown)
            assert line(a) == 'STALE'
            send(a, 'done')
            peer_shutdown, _ = started(b)
            assert raw(b, 'runs.stop')['result']['state'] == 'stopping'
            assert line(b) == f'CANCEL {peer_shutdown}' and line(b) == 'STOPPED'
            send(b, '+' + peer_shutdown)
            assert line(b) == 'STALE'
            send(b, 'done')
            assert raw(headless, 'runs.stop')['result']['state'] == 'stopping'
            assert all(target[0].wait(timeout=3) == 0 for target in (a, b, headless))
        finally:
            for target in (a, b, headless):
                if target[0].poll() is None:
                    target[0].kill()


def occurrence_fixture():
    def tool(name, *children):
        return {'name': name, 'description': '', 'inputSchema': {'type': 'object', 'additionalProperties': False},
                'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'sequence', 'children': children}}}

    def clip(model):
        return tool(f'clip-{model}', {'op': 'playUntilMarker', 'instance': model, 'clip': 'wave',
                                     'marker': 'peak', 'timeoutMs': 3000})

    finish = {'op': 'emit', 'marker': 'finish'}
    delay = {'op': 'wait', 'durationMs': 750}
    return {
        'tools': [clip('pet'), clip('peer'), tool('work', delay, finish), tool('quick', finish),
                  tool('pose', delay, finish), tool('mount', finish)],
        'lifecycleModels': [{'id': name, 'triangleOffset': i, 'triangleCount': 1}
                            for i, name in enumerate(('pet', 'peer'))],
        'presentation': {'bindings': [
            {'action': 'pose', 'marker': 'finish', 'op': 'animation.play', 'instance': 'pet', 'clip': 'wave'},
            {'action': 'mount', 'marker': 'finish', 'op': 'model.mount', 'instance': 'pet'}]},
    }


def exercise_occurrence(directory, driver, authorized_manifest=None):
    manifest = authorized_manifest or directory / 'occurrence.json'
    if not authorized_manifest:
        app = {'format': 'domiro.app/1', 'projectId': 'occurrence', **occurrence_fixture()}
        for rows in ([*app['lifecycleModels'], app['lifecycleModels'][0]], [{'id': 'pet'}]):
            manifest.write_text(json.dumps({**app, 'lifecycleModels': rows}), encoding='utf-8')
            assert subprocess.run([str(HOST), '--check-manifest', str(manifest)], capture_output=True, timeout=4).returncode
        manifest.write_text(json.dumps(app), encoding='utf-8')
        subprocess.run([str(HOST), '--check-manifest', str(manifest)], check=True, timeout=4)

    class Run:
        def __init__(self):
            self.id = str(uuid.uuid4())
            self.endpoint = f'\\\\.\\pipe\\domiro-occurrence-{self.id}' if WINDOWS else str(directory / (self.id[:8] + '.sock'))
            self.proc = subprocess.Popen([str(driver), self.id, self.endpoint, str(manifest), 'occurrence'],
                                         stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            self.output = Queue()
            Thread(target=self.read_output, daemon=True).start()

        def read_output(self):
            for line in self.proc.stdout:
                self.output.put(line.decode().strip())

        def line(self):
            return self.output.get(timeout=4)

        def owner(self, op, **kwargs):
            write_all(self.proc.stdin, (json.dumps({'op': op, **kwargs}) + '\n').encode())
            self.proc.stdin.flush()
            prefix, value = self.line().split(' ', 1)
            assert prefix == 'OWNER', (prefix, value)
            return json.loads(value)

        def raw(self, method, params=None):
            with connect(self.endpoint) as stream:
                write_all(stream, frame(method, params, self.id))
                return json.loads(stream.readline())

        def call(self, name):
            return self.raw('actions.call', {'name': name, 'arguments': {}})

        def status(self, execution):
            return self.raw('actions.status', {'executionId': execution})['result']['state']

        def change(self, model, mounted):
            return self.owner('change', id=model, mounted=mounted)

        def effect(self, model, action, generation=None):
            stamp = {} if generation is None else {'generation': generation}
            return self.owner('effect', id=model, name=action, args={}, **stamp)

        def accepted(self, name):
            return [e['executionId'] for e in self.raw('runs.watch', {'after': 0})['result']['events']
                    if e['type'] == 'execution.accepted' and e['name'] == name]

        def clip(self, model):
            execution = self.call(f'clip-{model}')['result']['executionId']
            start, ticket, instance, clip, marker = self.line().split()
            assert (start, instance, clip, marker) == ('START', model, 'wave', 'peak')
            return execution, int(ticket)

    def eventually(observe, expected):
        limit = time.monotonic() + 3
        while (actual := observe()) != expected:
            assert time.monotonic() < limit, (actual, expected)
            time.sleep(0.005)

    a, b = Run(), Run()
    with a.proc, b.proc:
        try:
            assert a.line() == b.line() == 'READY'
            old = a.owner('generation', id='pet')
            peer_gen = a.owner('generation', id='peer')
            assert old > 0 and peer_gen > old
            assert not a.owner('native-effect', id='pet', name='quick', args={}, generation=old)
            assert not a.change('unknown', False) and a.owner('generation', id='unknown') is None
            if authorized_manifest:
                assert not a.effect('pet', 'quick') and not a.effect('pet', 'mount', old)
                # Ready is deliberately held: accepted into the native queue, not into ActionEngine yet.
                assert a.effect('pet', 'quick', old)
                assert a.change('pet', False) and a.change('pet', True)
                assert not a.effect('pet', 'quick', old)
            assert a.owner('release') and b.owner('release')
            assert a.accepted('quick') == []
            current = a.owner('generation', id='pet')
            completed = behavior_pet = behavior_peer = None
            if authorized_manifest:
                assert a.effect('pet', 'quick', current)
                eventually(lambda: len(a.accepted('quick')), 1)
                completed, = a.accepted('quick')
                eventually(lambda: a.status(completed), 'succeeded')
                assert a.owner('guard', id=completed) and not b.owner('guard', id=completed)
                assert a.effect('pet', 'work', current)
                eventually(lambda: len(a.accepted('work')), 1)
                assert a.effect('peer', 'work', peer_gen)
                eventually(lambda: len(a.accepted('work')), 2)
                behavior_pet, behavior_peer = a.accepted('work')
                eventually(lambda: 'startedAtMs' in a.raw('actions.status', {'executionId': behavior_pet})['result'], True)

            independent = a.call('work')['result']['executionId']
            pose = a.call('pose')['result']['executionId']
            old_clip, old_ticket = a.clip('pet')
            other_clip, other_ticket = a.clip('peer')
            _, foreign_ticket = b.clip('pet')
            assert a.owner('ticket-current', ticket=old_ticket) and not b.owner('ticket-current', ticket=old_ticket)
            assert a.change('pet', False)
            assert a.line() == f'CANCEL {old_ticket}'  # No IPC request needed to wake the serving thread.
            assert not a.change('pet', False)
            assert a.owner('generation', id='pet') is None
            assert not a.owner('complete', ticket=old_ticket) and not a.owner('complete', ticket=foreign_ticket)
            assert a.status(old_clip) == a.status(pose) == 'cancelled'
            assert not a.owner('guard', id=pose) and a.owner('guard', id=independent)
            expect_error(a.call('clip-pet'), 'presentation_unavailable')
            expect_error(a.call('pose'), 'presentation_unavailable')
            assert 'result' in a.call('mount')  # Intentionally name-addressed lifecycle control.
            if authorized_manifest:
                assert a.status(behavior_pet) == 'cancelled'
                assert a.status(completed) == 'succeeded' and not a.owner('guard', id=completed)
                eventually(lambda: a.status(behavior_peer), 'succeeded')
            eventually(lambda: a.status(independent), 'succeeded')
            assert a.owner('complete', ticket=other_ticket) and b.owner('complete', ticket=foreign_ticket)
            eventually(lambda: a.status(other_clip), 'succeeded')
            assert a.change('pet', True)
            newest = a.owner('generation', id='pet')
            assert newest > current and a.owner('generation', id='peer') == peer_gen
            assert b.owner('generation', id='pet') == old and not a.owner('guard', id=pose)
            fresh_clip, fresh_ticket = a.clip('pet')
            assert not a.owner('ticket-current', ticket=old_ticket) and a.owner('ticket-current', ticket=fresh_ticket)
            assert fresh_ticket != old_ticket and a.owner('complete', ticket=fresh_ticket)
            eventually(lambda: a.status(fresh_clip), 'succeeded')
            assert not a.owner('ticket-current', ticket=fresh_ticket)
            if authorized_manifest:
                assert not a.effect('pet', 'quick', current) and a.effect('pet', 'quick', newest)
                eventually(lambda: len(a.accepted('quick')), 2)
                fresh = a.accepted('quick')[-1]
                eventually(lambda: a.status(fresh), 'succeeded')
                assert a.owner('guard', id=fresh) and not a.owner('guard', id=completed)
            for run in (a, b):
                expect_error(run.raw('model.unmount', {'id': 'pet'}), 'unknown_method')
                assert run.raw('runs.stop')['result']['state'] == 'stopping'
                write_all(run.proc.stdin, b'done\n')
                run.proc.stdin.flush()
                assert run.proc.wait(timeout=4) == 0
        finally:
            for run in (a, b):
                if run.proc.poll() is None:
                    run.proc.kill()


def main():
    with tempfile.TemporaryDirectory(prefix='domiro-host-') as tmp:
        directory = Path(tmp)
        manifest = directory / 'manifest.json'
        endpoint = f'\\\\.\\pipe\\domiro-smoke-{RUN_ID}' if WINDOWS else str(directory / 'run.sock')
        manifest_data = {'format': 'domiro.app/1', 'projectId': 'smoke', 'tools': [TOOL, SLOW_TOOL, FAST_TOOL]}
        command = [str(HOST), '--run', RUN_ID, '--endpoint', endpoint, '--manifest', str(manifest)]
        if not WINDOWS:
            directory.chmod(0o700)
        manifest.write_text(json.dumps({**manifest_data, 'tools': [
            {**TOOL, 'inputSchema': {'type': 'object', 'not': {}}}
        ]}), encoding='utf-8')
        assert subprocess.run(command, capture_output=True, timeout=4).returncode == 1
        manifest.write_text(json.dumps(manifest_data), encoding='utf-8')
        if not WINDOWS:
            directory.chmod(0o755)
            try:
                assert subprocess.run(command, capture_output=True, timeout=4).returncode == 1
            finally:
                directory.chmod(0o700)
            Path(endpoint).write_text('keep', encoding='ascii')
            assert subprocess.run(command, capture_output=True, timeout=4).returncode == 1
            assert Path(endpoint).read_text(encoding='ascii') == 'keep'
            Path(endpoint).unlink()
        with subprocess.Popen(command, stdout=subprocess.PIPE) as proc:
            try:
                assert proc.stdout.readline().rstrip(b'\r\n') == b'READY'
                if not WINDOWS:
                    assert stat.S_IMODE(os.stat(endpoint).st_mode) == 0o600
                exercise_resources(proc, endpoint, RUN_ID, 'headless')
                with connect(endpoint) as stream:
                    write_all(stream, frame('runs.status', {'playback': {'instance': 'pet', 'clip': 'wave'}}))
                    expect_error(json.loads(stream.readline()), 'presentation_unavailable')
                exercise(endpoint)
                assert proc.wait(timeout=4) == 0
                if not WINDOWS:
                    assert not Path(endpoint).exists()
            finally:
                if proc.poll() is None:
                    proc.kill()
        exercise_events(directory)
        if len(sys.argv) > 2:
            exercise_embedding(directory, Path(sys.argv[2]).resolve())
            exercise_program_publisher(directory, Path(sys.argv[2]).resolve())
            exercise_duplex(directory, Path(sys.argv[2]).resolve())
            exercise_grip_publisher(directory, Path(sys.argv[2]).resolve())
            exercise_presentation(directory, Path(sys.argv[2]).resolve())
            exercise_native_presentation(directory, Path(sys.argv[2]).resolve())
            exercise_occurrence(directory, Path(sys.argv[2]).resolve())
    print('RunControl native smoke passed')


if __name__ == '__main__':
    main()
