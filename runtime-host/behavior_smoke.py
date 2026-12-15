"""Exercise direct headless JS/native package execution without profile writes."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import uuid

sys.dont_write_bytecode = True
from smoke_test import connect, exercise_occurrence, frame, occurrence_fixture, write_all


def digest(data):
    return hashlib.sha256(data).hexdigest()


def release(root, component, source, *, capabilities=None, tools=(), events=()):
    root.mkdir(mode=0o700)
    shutil.copyfile(component, root / component.name)
    binding = {'model': 'pet', 'label': 'move.js', 'source': source, 'refs': []}
    if capabilities is not None:
        binding['capabilities'] = capabilities
    payload = json.dumps({
        'format': 'domiro.behavior.input/1', 'releaseId': 'a' * 64,
        'scene': {'models': [{'id': 'pet', 'position': [0, 0, 0]}]},
        'behaviors': [binding],
        'fixedStep': {'dt': 0.125, 'steps': 2},
    }).encode()
    (root / 'behavior.source.json').write_bytes(payload)
    manifest = root / 'app.manifest.json'
    manifest.write_text(json.dumps({
        'format': 'domiro.app/1', 'projectId': 'script-smoke', 'tools': list(tools), 'events': list(events),
        'behavior': {'format': 'domiro.app.behavior/1', 'source': 'behavior.source.json',
                     'sha256': digest(payload), 'componentSha256': digest(component.read_bytes())},
    }), encoding='utf-8')
    return manifest


def launch_command(host, manifest, directory):
    run_id = str(uuid.uuid4())
    endpoint = f'\\\\.\\pipe\\domiro-behavior-{run_id}' if os.name == 'nt' else str(directory / (run_id[:8] + '.sock'))
    return [str(host), '--run', run_id, '--endpoint', endpoint, '--manifest', str(manifest)], run_id, endpoint


def assert_denied(host, manifest, directory, reason=None):
    argv, _, endpoint = launch_command(host, manifest, directory)
    rejected = subprocess.run(argv, capture_output=True, timeout=4)
    assert rejected.returncode == 1 and (reason is None or reason in rejected.stderr), rejected.stderr
    assert not rejected.stdout and not Path(endpoint).exists()


def exercise_run(host, manifest, directory, *, faults):
    argv, run_id, endpoint = launch_command(host, manifest, directory)

    def rpc(method):
        with connect(endpoint) as stream:
            write_all(stream, frame(method, run_id=run_id))
            return json.loads(stream.readline())['result']

    with subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        try:
            assert proc.stdout.readline().strip() == b'READY'
            time.sleep(0.4)
            status = rpc('runs.status')['behavior']
            assert status['state'] == 'running' and status['ticks'] >= 2, status
            x = 0 if faults else status['ticks'] * 0.5
            assert status['positions'] == [{'id': 'pet', 'position': [x, 0, 0]}], status
            time.sleep(0.15)
            assert rpc('runs.status')['behavior']['ticks'] > status['ticks']
            assert rpc('runs.stop')['state'] == 'stopping'
            assert proc.wait(timeout=2) == 0 and not Path(endpoint).exists()
            expected_warning = [b"domiro-host: behavior binding 'pet' disabled (fixedUpdate)"] if faults else []
            assert proc.stderr.read().splitlines() == expected_warning
        finally:
            if proc.poll() is None:
                proc.kill()


def exercise_effects(host, driver, component, directory):
    def tool(name):
        return {'name': name, 'description': '', 'inputSchema': {'type': 'object',
            'required': ['text'], 'additionalProperties': False, 'properties': {'text': {'type': 'string'}}},
            'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': 'paint'}}}

    tools = [tool(name) for name in ('first', 'second', 'blocked')]
    def event(type_, text):
        return {'type': type_, 'description': '', 'visibility': 'public', 'scope': 'current-user',
                'publisher': {'action': 'first', 'marker': 'paint'}, 'payload': {'text': text},
                'payloadSchema': tools[0]['inputSchema']}

    manifest = release(directory / 'effects', component, '''
        self => {
          let fired = false;
          return {
            fixedUpdate(scene) {
              if (fired) return;
              fired = true;
              try { scene.callAction('blocked', {text:'never'}); } catch (e) {}
              scene.callAction('second', {text: 9});
              scene.callAction('first', {text:'initial-private'});
            },
            onEvent(scene, {type, data}) { scene.callAction('second', {text:data.text}); }
          };
        }''', capabilities={'actions': ['first', 'second'], 'events': ['allowed']},
        tools=tools, events=[event('allowed', 'projected'), event('ignored', 'not-subscribed')])
    _, run_id, endpoint = launch_command(host, manifest, directory)

    def rpc(method, params=None):
        with connect(endpoint) as stream:
            write_all(stream, frame(method, params, run_id=run_id))
            return json.loads(stream.readline())['result']

    with subprocess.Popen([str(driver), run_id, endpoint, str(manifest), 'headless-effects'],
                          stdout=subprocess.PIPE) as proc:
        try:
            assert proc.stdout.readline().strip() == b'READY'
            end = time.monotonic() + 4
            while True:
                diagnostic = rpc('runs.watch', {'after': 0})
                markers = [e for e in diagnostic['events'] if e['type'] == 'execution.marker']
                if len(markers) >= 2:
                    break
                assert time.monotonic() < end, rpc('runs.status')
                time.sleep(0.03)
            accepted = [e['name'] for e in diagnostic['events'] if e['type'] == 'execution.accepted']
            assert accepted == ['first', 'second']
            assert [e['name'] for e in markers] == ['first', 'second']
            assert markers[1]['tickMs'] > markers[0]['tickMs']
            assert 'initial-private' not in json.dumps(diagnostic)
            events = rpc('runs.connect', {'after': 0})['events']
            assert [e['payload'] for e in events] == [{'text': 'projected'}, {'text': 'not-subscribed'}]
            assert rpc('runs.status')['behavior']['state'] == 'running'
            assert rpc('runs.stop')['state'] == 'stopping' and proc.wait(timeout=2) == 0
            observed = [json.loads(line) for line in proc.stdout.read().splitlines() if line.startswith(b'[')]
            assert observed == [['first', 'paint', markers[0]['executionId'], 'initial-private'],
                                ['second', 'paint', markers[1]['executionId'], 'projected']]
        finally:
            if proc.poll() is None:
                proc.kill()


def exercise_occurrence_effects(driver, component, directory):
    fixture = occurrence_fixture()
    manifest = release(directory / 'occurrences', component, 'self => (scene, dt) => {}',
                       tools=fixture['tools'], capabilities={'actions': ['quick', 'work'], 'events': []})
    source = manifest.with_name('behavior.source.json')
    input_data = json.loads(source.read_bytes())
    input_data['scene']['models'].append({'id': 'peer', 'position': [0, 0, 0]})
    input_data['behaviors'].append({**input_data['behaviors'][0], 'model': 'peer'})
    source.write_bytes(json.dumps(input_data).encode())
    app = {**json.loads(manifest.read_bytes()), **fixture}
    app['behavior']['sha256'] = digest(source.read_bytes())
    manifest.write_bytes(json.dumps(app).encode())
    exercise_occurrence(directory, driver, manifest)


def exercise_native_frame(host, fixture, directory):
    root = directory / 'native-frame'
    root.mkdir(mode=0o700)
    image = root / ('native-frame-0.dll' if os.name == 'nt' else 'native-frame-0.so')
    shutil.copyfile(fixture, image)
    manifest = root / 'app.manifest.json'
    manifest.write_text(json.dumps({
        'format': 'domiro.app/1', 'projectId': 'native-frame-smoke', 'tools': [],
        'behaviorModels': [{'id': model, 'translation': [3, 4, 0], 'triangleOffset': i, 'triangleCount': 1}
                           for i, model in enumerate(('self', 'target'))],
        'nativeFrame': {'format': 'domiro.app.native-frame/1', 'modules': [
            {'model': 'self', 'library': image.name, 'sha256': digest(image.read_bytes()),
             'refs': [{'alias': 'w', 'model': 'target', 'writable': True}]}]},
    }), encoding='utf-8')
    subprocess.run([str(host), '--check-manifest', str(manifest)], check=True, timeout=4)
    check_native_actions(host, manifest)
    original = manifest.read_bytes()
    trap = json.loads(original)
    trap['nativeFrame']['modules'][0]['refs'][0]['alias'] = 'mount-trap'
    manifest.write_text(json.dumps(trap), encoding='utf-8')
    # Metadata and image are valid; this alias is rejected only by the guest's create callback.
    subprocess.run([str(host), '--check-manifest', str(manifest)], check=True, timeout=4)
    assert_denied(host, manifest, directory, b'create rejected binding')
    manifest.write_bytes(original)
    scoped = json.loads(original)
    scoped['nativeFrame']['modules'][0]['capabilities'] = {'frameworkEvents': [
        {'type': 'input.pointer', 'surface': 'main'}]}
    manifest.write_text(json.dumps(scoped), encoding='utf-8')
    subprocess.run([str(host), '--check-manifest', str(manifest)], check=True, timeout=4)
    assert_denied(host, manifest, directory, b'desktop framework events require the desktop Player')
    manifest.write_bytes(original)
    argv, run_id, endpoint = launch_command(host, manifest, directory)

    def rpc(method):
        with connect(endpoint) as stream:
            write_all(stream, frame(method, run_id=run_id))
            return json.loads(stream.readline())['result']

    with subprocess.Popen(argv, stdout=subprocess.PIPE) as proc:
        try:
            assert proc.stdout.readline().strip() == b'READY'
            time.sleep(0.12)
            status = rpc('runs.status')['nativeFrame']
            ticks = status['ticks']
            positions = {row['id']: row['position'] for row in status['positions']}
            assert status['state'] == 'running' and ticks >= 2, status
            assert abs(positions['self'][0] - (3 + ticks)) < 1e-8
            assert abs(positions['target'][1] - (4 + 2 * ticks)) < 1e-8
            assert rpc('runs.stop')['state'] == 'stopping'
            assert proc.wait(timeout=2) == 0 and not Path(endpoint).exists()
        finally:
            if proc.poll() is None:
                proc.kill()
    image.write_bytes(image.read_bytes() + b'tampered')
    assert_denied(host, manifest, directory, b'digest mismatch')


def check_native_actions(host, manifest):
    # Reuse a valid image to verify the static action declaration rules.
    original = manifest.read_bytes()
    data = json.loads(manifest.read_bytes())
    module = data['nativeFrame']['modules'][0]
    names = ['Case-sensitive', '\u00e9' * 64] + [f'action-{i}' for i in range(62)]
    data['tools'] = [
        {'name': name, 'description': '', 'inputSchema': {'type': 'object'},
         'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': 'tested'}}}
        for name in names
    ]
    check = [str(host), '--check-manifest', str(manifest)]
    for actions in ([], names):
        module['actions'] = actions
        manifest.write_text(json.dumps(data), encoding='utf-8')
        subprocess.run(check, check=True, timeout=4)
    for actions in (
        ['case-sensitive'], [names[0], names[0]], ['*'], ['\u00e9' * 65],
        names + [names[0]], [1], names[0], None,
    ):
        module['actions'] = actions
        manifest.write_text(json.dumps(data), encoding='utf-8')
        rejected = subprocess.run(check, capture_output=True, timeout=4)
        assert rejected.returncode == 1, (actions, rejected.stdout, rejected.stderr)
    manifest.write_bytes(original)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('host', type=lambda v: Path(v).resolve())
    parser.add_argument('--embedding-driver', type=lambda v: Path(v).resolve())
    parser.add_argument('--native-frame', type=lambda v: Path(v).resolve())
    args = parser.parse_args()
    component = args.host.with_name('domiro-behavior-runtime.dll' if os.name == 'nt' else 'libdomiro-behavior-runtime.so')
    with tempfile.TemporaryDirectory(prefix='domiro-script-') as tmp:
        directory = Path(tmp)
        mount_failure = release(directory / 'mount-failure', component, '() => { throw Error("mount must not run in checks"); }')
        check = [str(args.host), '--check-manifest', str(mount_failure)]
        verified = subprocess.run(check, capture_output=True, timeout=4)
        assert verified.returncode == 0 and not verified.stdout and not verified.stderr, verified.stderr
        staged_component = mount_failure.with_name(component.name)
        staged_component.unlink()
        assert subprocess.run(check, capture_output=True, timeout=4).returncode == 1  # Never use the host's sibling.
        shutil.copyfile(component, staged_component)
        assert_denied(args.host, mount_failure, directory)  # The real mount encounters the throwing factory.
        source = mount_failure.with_name('behavior.source.json')
        source.write_bytes(source.read_bytes() + b' ')
        tampered = subprocess.run(check, capture_output=True, timeout=4)
        assert tampered.returncode == 1 and b'digest mismatch' in tampered.stderr, tampered.stderr
        assert_denied(args.host, mount_failure, directory, b'digest mismatch')
        moving = release(directory / 'move', component,
            'self => (scene, dt) => { const [[x,y,z]] = scene.readPositions([self]); '
            'scene.writePositions([[self, x + 4 * dt, y, z]]); }')
        fault = release(directory / 'fault', component,
            'self => (scene, dt) => { throw Error("script-secret"); }')
        exercise_run(args.host, moving, directory, faults=False)
        exercise_run(args.host, fault, directory, faults=True)
        scoped = release(directory / 'surface-input', component, 'self => () => {}', capabilities={
            'actions': [], 'events': [], 'frameworkEvents': [{'type': 'input.key', 'surface': 'main', 'key': 'Any'}]})
        subprocess.run([str(args.host), '--check-manifest', str(scoped)], check=True, timeout=4)
        assert_denied(args.host, scoped, directory, b'desktop framework events require the desktop Player')
        metadata = json.loads(scoped.read_bytes())
        input_source = scoped.with_name('behavior.source.json')
        request = json.loads(input_source.read_bytes())
        grants = request['behaviors'][0]['capabilities']
        metadata['display'] = {'surfaces': [{'id': 'main', 'layer': 'overlay'}, {'id': 'other', 'layer': 'regular'}]}
        body = {'id': 'body', 'surface': 'main', 'rect': [-1, 0, 65536, 0]}
        metadata['inputComponents'] = [body]

        def check_scope(rows, components=None, *, error=None):
            if rows:
                grants['frameworkEvents'] = rows
            else:
                grants.pop('frameworkEvents', None)
            data = json.dumps(request).encode()
            input_source.write_bytes(data)
            metadata['behavior']['sha256'] = digest(data)
            metadata['inputComponents'] = [body] if components is None else components
            scoped.write_text(json.dumps(metadata), encoding='utf-8')
            verified = subprocess.run([str(args.host), '--check-manifest', str(scoped)], capture_output=True, timeout=4)
            if error is None:
                assert verified.returncode == 0, verified.stderr
            else:
                assert verified.returncode == 1 and error in verified.stderr, verified.stderr

        pointer = {'type': 'input.pointer', 'surface': 'main', 'component': 'body'}
        key = {'type': 'input.key', 'surface': 'main', 'key': 'Any'}
        check_scope([pointer, key])
        assert_denied(args.host, scoped, directory, b'desktop framework events require the desktop Player')
        check_scope([{'type': 'input.pointer', 'surface': 'main'}], error=b'require a component')
        check_scope([dict(pointer, component='sibling')], error=b'same surface')
        check_scope([dict(pointer, surface='other')], error=b'same surface')
        check_scope([dict(pointer, region='previous')], error=b'invalid surface input selector fields')
        check_scope([key], [dict(body, surface='other')], error=b'same surface')
        check_scope([], [body, dict(body, surface='other')], error=b'duplicate input component ID')
        check_scope([], [dict(body, rect=[0, 0, 1.5, 10])], error=b'expected integer')
        check_scope([], [dict(body, canvasItem='widget')], error=b'packed canvas inventory')
        metadata['scriptProperties'] = [{'runtime': 'js', 'program': 'pet', 'access': 'read',
                                         'target': {'kind': 'component.rect', 'id': 'body'}}]
        check_scope([])
        assert_denied(args.host, scoped, directory, b'component.rect requires the desktop Player')
        metadata['scriptProperties'][0]['target']['id'] = 'missing'
        check_scope([], error=b'target an existing input component')
        metadata.pop('scriptProperties')
        check_scope([pointer, key])
        valid = json.loads(scoped.read_bytes())
        for reserved_type in ('input.key', 'input.pointer', 'input.unknown'):
            valid['events'] = [{'type': reserved_type, 'description': '', 'visibility': 'public',
                'scope': 'current-user', 'publisher': {'program': 'pet'},
                'payloadSchema': {'type': 'object', 'additionalProperties': False, 'properties': {}}}]
            scoped.write_text(json.dumps(valid), encoding='utf-8')
            rejected = subprocess.run([str(args.host), '--check-manifest', str(scoped)], capture_output=True, timeout=4)
            assert rejected.returncode == 1 and b'framework event types cannot be public' in rejected.stderr, rejected
        if args.embedding_driver:
            exercise_effects(args.host, args.embedding_driver, component, directory)
            exercise_occurrence_effects(args.embedding_driver, component, directory)
        if args.native_frame:
            exercise_native_frame(args.host, args.native_frame, directory)
    print('Direct native Host behavior smoke passed')


if __name__ == '__main__':
    main()
