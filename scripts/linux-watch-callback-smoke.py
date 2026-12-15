#!/usr/bin/env python3
"""Real source-watch regression. Run with --network none in a nonroot Docker account, no home mounts."""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import select
import signal
import subprocess as sp
import sys
import tempfile
import time


MODULE = 'reload-observer.js'
EMPTY = {'type': 'object', 'properties': {}, 'additionalProperties': False}


def command(cli, *args, check=True):
    child = sp.run([cli, *args], capture_output=True, text=True, timeout=18)
    if not check:
        return child
    assert child.returncode == 0, (args, child.stderr, child.stdout)
    return json.loads(child.stdout)


class Frames:
    def __init__(self, child):
        self.child = child
        self.buffer = b''

    def wait(self, predicate, timeout=18):
        deadline = time.monotonic() + timeout
        seen = []
        while time.monotonic() < deadline:
            if b'\n' in self.buffer:
                line, self.buffer = self.buffer.split(b'\n', 1)
                row = json.loads(line)
                if predicate(row):
                    return row
                seen.append(row)
                continue
            stream = self.child.stdout.fileno()
            if not select.select([stream], [], [], max(0, deadline - time.monotonic()))[0]:
                break
            chunk = os.read(stream, 65536)
            if not chunk:
                raise AssertionError(('unexpected stream EOF', self.child.poll(), self.child.stderr.read(), seen))
            self.buffer += chunk
        raise AssertionError(('missing stream state', seen, self.buffer))


@contextmanager
def stream(cli, *args):
    with sp.Popen([cli, *args], stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE) as child:
        try:
            yield Frames(child)
        finally:
            if child.poll() is None:
                child.send_signal(signal.SIGTERM)
                try:
                    child.wait(timeout=12)
                except sp.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=3)
                    raise
            assert child.returncode == 0, (args, child.returncode, child.stderr.read())


def put_json(path, value):
    path.write_text(json.dumps(value), encoding='utf-8')


def write_behavior(root, version):
    source = r'''self => {
        let count = 0;
        return { onEvent(scene, {type}) {
            if (type === 'reload.schedule') scene.callAction('old-delayed', {});
            if (type === 'reload.pulse') scene.callAction('VERSION-' + (++count === 1 ? 'first' : 'next'), {});
        } };
    }
'''.replace('VERSION', version)
    (root / MODULE).write_text(source, encoding='utf-8')


def author(cli, root):
    command(cli, 'init', root)
    marker = root / 'domiro.project.json'
    project = json.loads(marker.read_text())
    scene = json.loads((root / project['application']['entryScene']).read_text())
    model = scene['instances'][0]['id']
    replies = ['old-first', 'old-next', 'new-first', 'new-next', 'old-delayed']
    names = ['pulse', 'schedule', *replies]
    sources = []
    for name in names:
        body = {'op': 'emit', 'marker': name}
        delayed = name == 'old-delayed'
        if delayed:
            body = {'op': 'sequence', 'children': [{'op': 'wait', 'durationMs': 8500}, body]}
        path = f'{name}.action.json'
        put_json(root / path, {'format': 'domiro.action/1', 'id': name, 'plan': {
            'lane': 'background' if delayed else 'foreground', 'channels': [], 'root': body}})
        sources.append(path)
    project['actions'] = {'sources': sources}
    project['mcp'] = {'tools': [{'name': name, 'action': name, 'description': name, 'inputSchema': EMPTY}
                                for name in names]}
    project['events'] = {'public': [
        {'type': f'reload.{name}', 'description': name, 'visibility': 'public', 'scope': 'current-user',
         'payloadSchema': EMPTY, 'payload': {}, 'publisher': {'action': name, 'marker': name}}
        for name in names]}
    project['behaviors'] = {'modules': [{'model': model, 'module': MODULE, 'refs': [], 'capabilities': {
        'events': ['reload.pulse', 'reload.schedule'], 'actions': replies, 'positions': 'read'}}]}
    put_json(marker, project)
    write_behavior(root, 'old')
    return model


def exercise(cli, root):
    model = author(cli, root)
    def cmd(*args, **opts): return command(cli, *args, **opts)
    def status(run): return cmd('runs', 'status', '--run', run)
    def action(run, name):
        child=cmd('actions', 'call', name, '--run', run, '--wait', check=False)
        assert child.returncode == 0, child.stderr
        records=[json.loads(line) for line in child.stdout.splitlines()]
        assert records[-1]['state'] == 'completed', records
    def active(run):
        row = next((row for row in status(run)['activeExecutions'] if row['name'] == 'old-delayed'), None)
        assert row and row['state'] == 'running', row
        return row['executionId']
    def gone(run):
        assert run not in {row['runId'] for row in cmd('runs', 'list')['runs']}
        reply = cmd('runs', 'status', '--run', run, check=False)
        assert reply.returncode and 'not registered' in reply.stderr, reply
    def types(row, run):
        assert row['runId'] == run and not row.get('gap'), row
        return [event['type'] for event in row['events']]
    def observe(run, args, predicate):
        # Subscribe with the CLI, not a second or privileged diagnostic transport.
        with stream(cli, 'runs', 'connect', '--run', run, *args) as rows:
            return rows.wait(lambda row: row.get('event') in ('connected','events.batch') and predicate(row['data']))['data']
    def marker(run, name):
        return observe(run, ('--after', '0', '--type', f'reload.{name}'), lambda row: bool(row['events']))
    def history(run):
        return types(observe(run, ('--after', '0'), lambda row: True), run)
    def ready(run, revision):
        row = status(run)
        assert row['runId'] == run and row['kind'] == 'desktop' and row['state'] == 'ready', row
        assert row['loadedRevision'] == revision and row['surfaces'], row
        return row
    independent = None
    try:
        with stream(cli, 'scene', 'preview', '--watch', '--project', root) as watch:
            start = watch.wait(lambda row: row['state'] in ('started', 'rejected'))
            assert start['state'] == 'started', start
            old, revision = start['runId'], start['loadedRevision']
            ready(old, revision)
            neighbor = cmd('scene', 'preview', '--project', root)
            independent = neighbor['runId']
            assert independent != old
            ready(independent, revision)
            for run in (old, independent):
                action(run, 'pulse')
                marker(run, 'old-first')
            action(old, 'schedule')
            # Read exact execution state (a pulse produces two public events, so use the diagnostic row
            # here rather than treating the schedule tool's own success as proof JS queued anything).
            def delayed(run):
                with stream(cli, 'runs', 'watch', '--run', run, '--after', '0') as rows:
                    rows.wait(lambda row: any(event.get('name') == 'old-delayed' and
                                              event['type'] == 'execution.accepted' for event in row['events']))
                return active(run)
            pending = delayed(old)
            action(independent, 'schedule')
            delayed(independent)

            (root / MODULE).write_text('self => {\n  const syntaxBreak = ;\n}\n', encoding='utf-8')
            rejected = watch.wait(lambda row: row['state'] == 'rejected')
            assert (rejected['runId'], rejected['loadedRevision']) == (old, revision), rejected
            ready(old, revision)
            assert active(old) == pending
            print('Rejected edit:', rejected['error'], flush=True)
            action(old, 'pulse')
            marker(old, 'old-next')
            assert history(old) == ['reload.pulse', 'reload.old-first', 'reload.schedule', 'reload.pulse', 'reload.old-next']

            write_behavior(root, 'new')
            replaced = watch.wait(lambda row: row['state'] == 'replaced')
            new, new_revision = replaced['runId'], replaced['loadedRevision']
            assert replaced['previousRunId'] == old and replaced['stateReset'] is True and new != old and new_revision != revision, replaced
            assert not ready(new, new_revision)['activeExecutions'] and history(new) == []
            gone(old)
            old_execution = cmd('actions', 'status', '--run', new, '--execution', pending, check=False)
            assert old_execution.returncode and 'not retained' in old_execution.stderr, old_execution
            action(new, 'pulse')
            marker(new, 'new-first')
            action(new, 'pulse')
            marker(new, 'new-next')
            # The independent Run was scheduled after the old Run. Its real marker witnesses that
            # the old delayed action's finish time has passed without a replay into the replacement.
            marker(independent, 'old-delayed')
            assert history(new) == ['reload.pulse', 'reload.new-first', 'reload.pulse', 'reload.new-next']
            ready(independent, revision)
            action(independent, 'pulse')
            marker(independent, 'old-next')
            assert history(independent) == ['reload.pulse', 'reload.old-first', 'reload.schedule',
                                             'reload.old-delayed', 'reload.pulse', 'reload.old-next']
        gone(new)
        ready(independent, revision)
        print(f'old={old} revision={revision}; replacement={new} revision={new_revision}; independent={independent}', flush=True)
        error = rejected['error']
        assert MODULE in error and model in error, ('syntax diagnostic lacks exact module/binding location', model, error)
    finally:
        if independent is not None:
            cmd('runs', 'stop', '--run', independent)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli', type=lambda path: Path(path).resolve(), required=True)
    args = parser.parse_args()
    if sys.platform != 'linux' or os.getuid() == 0 or not Path('/.dockerenv').is_file():
        parser.error('requires a disposable nonroot Docker account')
    if os.environ.get('DOMIRO_CALLBACK_XVFB') != str(os.getpid()):
        env = {key: value for key, value in os.environ.items() if key not in ('DISPLAY', 'WAYLAND_DISPLAY', 'XAUTHORITY')}
        env.update(XDG_SESSION_TYPE='x11', GDK_BACKEND='x11', NO_AT_BRIDGE='1')
        sp.run(['xvfb-run', '-a', '-s', '-screen 0 1024x768x24', 'sh', '-c',
                'export DOMIRO_CALLBACK_XVFB=$$; exec "$@"', 'sh', sys.executable, *sys.argv], env=env, check=True)
        return
    with tempfile.TemporaryDirectory(prefix='domiro-watch-callback-') as scratch:
        exercise(args.cli, Path(scratch) / 'source')


if __name__ == '__main__':
    main()
