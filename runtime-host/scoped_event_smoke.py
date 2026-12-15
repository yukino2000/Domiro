"""Run against a native host. --isolated-grants requires a disposable Linux user."""

import hashlib
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import time
import uuid

sys.dont_write_bytecode = True
from smoke_test import connect, exercise_grip_publisher, frame, write_all


def fixture_grant(store, run, permission, session, file_run=None):
    ticket = secrets.token_hex(32)
    locator = hashlib.sha256(ticket.encode('ascii')).hexdigest()[:32]
    verifier = hashlib.sha256('\0'.join(('domiro.event.read/1', ticket, run, permission, session)).encode('ascii')).hexdigest()
    private_run = store / (file_run or run)
    private_run.mkdir(mode=0o700, exist_ok=True)
    path = private_run / (locator + '.json')
    record = {'format': 'domiro.event.read/1', 'runId': run, 'permission': permission,
              'session': session, 'verifier': verifier}
    with os.fdopen(os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600), 'w', encoding='utf-8') as out:
        json.dump(record, out)
    return ticket, path


def exercise(host, root, store):
    run_a, run_b = str(uuid.uuid4()), str(uuid.uuid4())
    routes = [('legacy', 'current-user'), ('alpha', {'permission': 'read', 'session': 'one'}),
              ('beta', {'permission': 'audit', 'session': 'one'}),
              ('gamma', {'permission': 'read', 'session': 'two'})]
    declaration = {'description': '', 'visibility': 'public',
                   'payloadSchema': {'type': 'object', 'additionalProperties': False,
                                     'required': ['text'], 'properties': {'text': {'type': 'string'}}}}
    emit = {'op': 'emit', 'marker': 'commit'}
    tool = {'name': 'emit', 'description': '', 'inputSchema': {'type': 'object'},
            'plan': {'lane': 'foreground', 'channels': [], 'root': emit}}
    burst = {**tool, 'name': 'burst', 'plan': {**tool['plan'], 'root': {'op': 'sequence', 'children': [emit] * 70}}}
    events = [{**declaration, 'type': type_, 'scope': scope,
               'publisher': {'action': 'emit', 'marker': 'commit'}, 'payload': {'text': type_}}
              for type_, scope in routes]
    events.append({**declaration, 'type': 'burst.alpha', 'scope': routes[1][1],
                   'publisher': {'action': 'burst', 'marker': 'commit'}, 'payload': {'text': 'alpha'}})
    manifest = root / 'app.manifest.json'
    data = {'format': 'domiro.app/1', 'projectId': 'scoped-smoke', 'tools': [tool, burst], 'events': events}
    check = [str(host), '--check-manifest', str(manifest)]
    for bad_scope in ({'permission': 'read', 'session': '*'}, {'permission': 'read', 'session': ''},
                      {'permission': 'read', 'session': 'one', 'extra': True}):
        manifest.write_text(json.dumps({**data, 'events': [{**events[0], 'scope': bad_scope}]}), encoding='utf-8')
        result = subprocess.run(check, timeout=4, capture_output=True)
        assert result.returncode != 0 and b'invalid event scope' in result.stderr
    manifest.write_text(json.dumps(data), encoding='utf-8')
    subprocess.run(check, timeout=4, check=True)

    def endpoint(run_id):
        return (f'\\\\.\\pipe\\domiro-scoped-{run_id}' if os.name == 'nt'
                else str(root / (run_id[:8] + '.sock')))

    def launch(run_id):
        return subprocess.Popen([str(host), '--run', run_id, '--endpoint', endpoint(run_id),
                                 '--manifest', str(manifest)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def raw(method, params=None, *, run=run_a, target=run_a):
        with connect(endpoint(target)) as stream:
            write_all(stream, frame(method, params, run))
            return json.loads(stream.readline())

    def rpc(method, params=None, **where):
        return raw(method, params, **where)['result']

    def emit_action(name):
        execution = rpc('actions.call', {'name': name, 'arguments': {'text': 'not-in-event'}})['executionId']
        end = time.monotonic() + 2
        while rpc('actions.status', {'executionId': execution})['state'] != 'succeeded':
            assert time.monotonic() < end
            time.sleep(0.005)

    def types(result):
        return [e['type'] for e in result['events']]

    def grant(permission, session, file_run=run_a):
        return fixture_grant(store, run_a, permission, session, file_run)

    denied = {'id': 1, 'error': {'code': 'permission_denied', 'message': 'Event access denied'}}
    with launch(run_a) as a, launch(run_b) as b:
        try:
            assert a.stdout.readline().strip() == b.stdout.readline().strip() == b'READY'
            assert types(rpc('events.list')) == ['legacy']
            absent = raw('runs.connect', {'after': 0, 'type': 'missing'})
            assert absent == raw('runs.connect', {'after': 0, 'type': 'alpha'})
            assert absent['error']['code'] == 'unknown_event_type'
            for invalid in (None, 17, '*', '0' * 63, 'A' * 64, secrets.token_hex(32)):
                assert raw('events.list', {'ticket': invalid}) == denied
                assert raw('runs.connect', {'ticket': invalid, 'after': 0, 'type': 'alpha'}) == denied
            assert raw('runs.connect', {'ticket': None}, run=run_b) == denied
            emit_action('emit')
            legacy = rpc('runs.connect', {'after': 0})
            assert types(legacy) == ['legacy'] and legacy['cursor'] == 4 and 'gap' not in legacy
            assert legacy['events'][0]['payload'] == {'text': 'legacy'}
            assert not types(rpc('runs.connect', {'after': 0}, run=run_b, target=run_b))
            if store:
                read, read_record = grant('read', 'one')
                audit, _ = grant('audit', 'one')
                other_session, _ = grant('read', 'two')
                wrong_permission, _ = grant('write', 'one')
                wrong_run, _ = grant('read', 'one', run_b)
                assert raw('events.list', {'ticket': wrong_run}, run=run_b, target=run_b) == denied
                assert raw('events.list', {'ticket': read}, run=run_b, target=run_b) == denied
                assert raw('runs.connect', {'ticket': read}, run=run_b) == denied
                assert types(rpc('events.list', {'ticket': read})) == ['legacy', 'alpha', 'burst.alpha']
                assert types(rpc('events.list', {'ticket': audit})) == ['legacy', 'beta']
                assert types(rpc('events.list', {'ticket': other_session})) == ['legacy', 'gamma']
                assert types(rpc('events.list', {'ticket': wrong_permission})) == ['legacy']
                assert raw('runs.connect', {'after': 0, 'ticket': audit, 'type': 'alpha'}) == absent
                replay = rpc('runs.connect', {'after': 0, 'ticket': audit})
                assert types(replay) == ['legacy', 'beta'] and replay['cursor'] == 4 and 'gap' not in replay
                assert [e['seq'] for e in replay['events']] == [1, 3]
                assert [e['payload'] for e in replay['events']] == [{'text': 'legacy'}, {'text': 'beta'}]
                for _ in range(4):
                    emit_action('burst')
                gap = rpc('runs.connect', {'after': 0, 'ticket': read})
                assert gap['gap'] == {'after': 0, 'oldest': 29} and gap['cursor'] == 284 and not gap['events']
                first = rpc('runs.connect', {'after': 28, 'ticket': read})
                assert first['cursor'] == 92 and types(first) == ['burst.alpha'] * 64 and 'gap' not in first
                filtered = rpc('runs.connect', {'after': 28, 'ticket': audit})
                assert filtered['cursor'] == first['cursor'] and not filtered['events'] and 'gap' not in filtered
                read_record.unlink()
                assert raw('runs.connect', {'after': first['cursor'], 'ticket': read}) == denied
                assert raw('events.list', {'ticket': read}) == denied
                diagnostic = json.dumps(rpc('runs.watch', {}))
                assert read not in diagnostic and audit not in diagnostic
            assert rpc('runs.stop')['state'] == 'stopping'
            assert rpc('runs.stop', run=run_b, target=run_b)['state'] == 'stopping'
            assert a.wait(timeout=2) == b.wait(timeout=2) == 0
            assert not a.stderr.read() and not b.stderr.read()
        finally:
            for proc in (a, b):
                if proc.poll() is None:
                    proc.kill()


def main():
    host = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix='domiro-scoped-') as directory:
        root = Path(directory)
        if '--isolated-grants' not in sys.argv[2:]:
            exercise(host, root, None)
        else:
            import pwd
            assert os.geteuid() != 0, 'use a disposable non-root user'
            home = Path(pwd.getpwuid(os.geteuid()).pw_dir)
            base = home / '.domiro'
            base.mkdir(mode=0o700)  # Never write into an existing user store.
            store = base / 'event-read-v1'
            store.mkdir(mode=0o700)
            try:
                exercise(host, root, store)
                if '--embedding-driver' in sys.argv[2:]:
                    driver = Path(sys.argv[sys.argv.index('--embedding-driver') + 1]).resolve()
                    exercise_grip_publisher(root, driver, lambda run, perm, session: fixture_grant(store, run, perm, session))
            finally:
                import shutil
                shutil.rmtree(base)
    print('Native scoped event smoke passed')


if __name__ == '__main__':
    main()
