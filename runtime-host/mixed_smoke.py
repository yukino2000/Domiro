"""Linux only: run with a compiled <domiro-cli> whose siblings are the host and JS component.
Use a disposable non-root OS user with no existing Domiro profile or Run registry.
Optional argument: a real version-matched legacy behavior component lacking position snapshots.
"""
import hashlib
import json
import os
from pathlib import Path
import pwd
import shutil
import subprocess
import sys
import tempfile
import time
import uuid

sys.dont_write_bytecode = True
from smoke_test import connect, frame, write_all


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def package(root, component, image, *, dt=1 / 60, mount_error=False, conflict=False, step_error=False):
    root.mkdir()
    library = 'native-frame-0.so'
    shutil.copyfile(image, root / library)
    shutil.copyfile(component, root / component.name)
    expected = [7, 102, 104]
    tools = [{'name': f'probe.{tick}', 'description': '',
              'inputSchema': {'type': 'object', 'additionalProperties': False, 'required': ['x'],
                              'properties': {'x': {'type': 'number', 'enum': [value]}}},
              'plan': {'root': {'op': 'emit', 'marker': 'observed'}, 'lane': 'foreground', 'channels': []}}
             for tick, value in enumerate(expected, start=1)]
    writer = '() => { throw Error("fixture-mount-executed"); }' if mount_error else '''
        self => (scene, dt) => {
          const [[x,y,z]] = scene.readPositions([self]);
          scene.writePositions([[self, x + 60 * dt, y, z]]);
        }'''
    observer = '''(self, [native]) => { let step = 0; return scene => {
        if (++step > 3) return;
        const [[x]] = scene.readPositions([native]);
        scene.callAction('probe.' + step, {x});
    }; }'''
    models = {'J': [1, 0, 0], 'N': [7, 0, -1 if step_error else 0], 'A': [0, 0, 0]}
    request = {'format': 'domiro.behavior.input/1', 'releaseId': 'd' * 64,
               'scene': {'models': [{'id': name, 'position': p} for name, p in models.items()]},
               'behaviors': [{'model': 'N' if conflict else 'J', 'label': 'writer.js', 'source': writer, 'refs': []},
                             {'model': 'A', 'label': 'observer.js', 'source': observer, 'refs': ['N'],
                              'capabilities': {'positions': 'read', 'events': [],
                                               'actions': [tool['name'] for tool in tools]}}],
               'fixedStep': {'dt': dt, 'steps': 1}}
    source = root / 'behavior.source.json'
    source.write_text(json.dumps(request), encoding='utf-8')
    manifest = root / 'app.manifest.json'
    manifest.write_text(json.dumps({
        'format': 'domiro.app/1', 'projectId': 'mixed-smoke', 'tools': tools,
        'behavior': {'format': 'domiro.app.behavior/1', 'source': source.name,
                     'sha256': sha(source), 'componentSha256': sha(component)},
        'nativeFrame': {'format': 'domiro.app.native-frame/1', 'modules': [
            {'model': 'N', 'library': library, 'sha256': sha(image),
             'refs': [{'alias': 'previous-js', 'model': 'J', 'writable': False}]}]},
        'behaviorModels': [{'id': name, 'triangleOffset': index, 'triangleCount': 1, 'translation': p}
                           for index, (name, p) in enumerate(models.items())],
    }), encoding='utf-8')
    return manifest


def call(cmd, *, ok=True):
    result = subprocess.run(cmd, capture_output=True, timeout=12)
    assert (result.returncode == 0) == ok, (cmd, result.stdout, result.stderr)
    return result


def run(cli, host, component, image, tmp, registry, legacy=None):
    def check(manifest, ok=True, reason=None, executable=host):
        result = call([executable, '--check-manifest', manifest], ok=ok)
        if reason:
            assert reason in result.stderr, result.stderr

    def start(manifest):
        return json.loads(call([cli, 'run', manifest.parent]).stdout)['runId']

    def direct_denial(manifest, reason, executable=host):
        target = tmp / 'denied.sock'
        result = call([executable, '--run', str(uuid.uuid4()), '--manifest', manifest, '--endpoint', target], ok=False)
        assert reason in result.stderr and not result.stdout and not target.exists(), (result.stdout, result.stderr)

    def request(run_id, method, params=None):
        with connect(str(registry / f'{run_id}.sock')) as stream:
            write_all(stream, frame(method, params, run_id))
            return json.loads(stream.readline())['result']

    def snapshot(run_id, *, failure=False):
        status = request(run_id, 'runs.status')
        js, native = status['behavior'], status['nativeFrame']
        assert status['kind'] == 'headless' and js['ticks'] == native['ticks'], status
        assert js['state'] == native['state'] == ('failed' if failure else 'running'), status
        n = js['ticks']
        js_rows = {row['id']: row['position'] for row in js['positions']}
        c_rows = {row['id']: row['position'] for row in native['positions']}
        assert js_rows['J'][0] == 1 + n
        assert c_rows['N'][0] == (100 + 2 * n if n else 7), status
        assert js_rows['N'] == c_rows['N'], status
        return n

    def probes(run_id):
        trace = request(run_id, 'runs.watch', {'after': 0})['events']
        return [e['name'] for e in trace if e['type'] == 'execution.marker' and e['marker'] == 'observed']

    def until(predicate):
        until_ = time.monotonic() + 4
        while not predicate():
            assert time.monotonic() < until_, 'paired stepping or effects timed out'
            time.sleep(0.01)

    good = package(tmp / 'good', component, image)
    mount_trap = package(tmp / 'inspect', component, image, mount_error=True)
    wrong_dt = package(tmp / 'wrong-dt', component, image, dt=0.125, mount_error=True)
    conflict = package(tmp / 'conflict', component, image, conflict=True)
    fault = package(tmp / 'fault', component, image, step_error=True)
    check(good)
    check(mount_trap)  # Would throw at VM construction; static inspection must not execute it.
    check(wrong_dt, False, b'1/60')
    check(conflict, False, b'conflicting')
    direct_denial(wrong_dt, b'1/60')  # Refused before fixture-mount-executed.

    if legacy:
        legacy_bin = tmp / 'legacy-bin'
        legacy_bin.mkdir()
        executable = Path(shutil.copy2(host, legacy_bin / host.name))
        old = Path(shutil.copy2(legacy, legacy_bin / component.name))
        unsupported = package(tmp / 'unsupported', old, image, mount_error=True)
        check(unsupported, executable=executable)
        direct_denial(unsupported, b'does not support mixed step', executable)

    runs = []
    try:
        a = start(good)
        runs.append(a)
        until(lambda: snapshot(a) >= 9 and len(probes(a)) == 3)
        b = start(good)
        runs.append(b)
        until(lambda: len(probes(b)) == 3)
        before = snapshot(b)
        assert snapshot(a) > before  # Independent clocks even with identical exact release bytes.
        assert probes(a) == probes(b) == ['probe.1', 'probe.2', 'probe.3']
        assert request(a, 'runs.stop')['state'] == 'stopping'
        runs.remove(a)
        until(lambda: snapshot(b) > before)
        failed = start(fault)
        runs.append(failed)
        until(lambda: request(failed, 'runs.status')['behavior']['state'] == 'failed')
        n = snapshot(failed, failure=True)
        assert n in (0, 1)
        assert all(name == 'probe.1' for name in probes(failed))
        time.sleep(0.06)
        assert snapshot(failed, failure=True) == n
    finally:
        for run_id in runs:
            call([cli, 'runs', 'stop', '--run', run_id])
    assert json.loads(call([host, '--capabilities']).stdout)['mixedStep'] == 1


def main():
    assert sys.platform == 'linux' and os.geteuid() != 0, 'use a disposable non-root Linux user'
    profile = Path(pwd.getpwuid(os.geteuid()).pw_dir)
    registry = Path(f'/tmp/domiro-run-{os.getuid()}')
    assert not (profile / '.domiro').exists() and not registry.exists(), 'expected isolated empty profile and registry'
    cli = Path(sys.argv[1]).resolve()
    host = cli.with_name('domiro-host')
    component = cli.with_name('libdomiro-behavior-runtime.so')
    source = Path(__file__).resolve()
    with tempfile.TemporaryDirectory(prefix='mixed-step-') as directory:
        tmp = Path(directory)
        image = tmp / 'fixture.so'
        call([os.environ.get('CC', 'cc'), '-shared', '-fPIC', '-nostdlib', '-fvisibility=hidden',
              '-DDOMIRO_FRAME_BUILD_MODULE', '-I', source.parents[1] / 'native-behavior' / 'include',
              source.with_name('mixed_frame_smoke.c'), '-o', image])
        run(cli, host, component, image, tmp, registry, Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else None)
    print('Mixed headless CLI/UDS smoke passed')


if __name__ == '__main__':
    main()
