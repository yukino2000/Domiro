"""Check both paired offline package installs, using a private Xvfb.

Build original-author from scripts/clean-behavior-consumer.Dockerfile first
(same audited kit arguments as original-consumer). Pass that image tag as argv[1].
The second image is the runtime target of scripts/linux-consumer.Dockerfile.
"""
import json
import os
from pathlib import Path
import runpy
import subprocess as sp
import sys
import tempfile
import time
import uuid


def preview(manager):
    cli = ['/opt/node/bin/node', f'/tmp/clean-behavior/{manager}/install/node_modules/domiro/launcher.cjs']
    env = dict(os.environ, PATH='/no-system-developer-tools')
    def invoke(*args):
        p = sp.run([*cli, *args], capture_output=True, text=True, env=env, timeout=150)
        assert p.returncode == 0, (p.stdout, p.stderr)
        return json.loads(p.stdout)
    info = invoke('--package-info')
    assert info['version'] == os.environ['DOMIRO_CLEAN_BEHAVIOR_VERSION'] and info['releaseQualified'] is False
    make_project = runpy.run_path('/opt/acceptance/clean-behavior-author.py')['project']
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder) / 'source-mixed'
        make_project(cli, root, 'mixed', frame_cpp=True)
        cache = Path(folder) / 'cache'
        assert not cache.exists()
        rid = None
        try:
            ready = invoke('scene', 'preview', '--project', root, '--cache', cache)
            rid = ready['runId']
            uuid.UUID(rid)
            status = invoke('runs', 'status', '--run', rid)
            revision = status['loadedRevision']
            manifest = json.loads((cache / 'revisions' / revision / 'app.manifest.json').read_bytes())
            assert manifest['revision'] == revision and manifest['nativeFrame'] and manifest['behavior']
            assert status['kind'] == 'desktop' and status['state'] == 'ready' and status['surfaces']
            endpoint = Path('/tmp') / f'domiro-run-{os.getuid()}' / f'{rid}.sock'
            consumer = runpy.run_path('/opt/acceptance/clean-behavior-consumer.py') if Path('/opt/acceptance/clean-behavior-consumer.py').exists() else runpy.run_path('/drivers/clean-behavior-consumer.py')
            display = consumer['Display']()
            try:
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    events = consumer['call'](endpoint, rid, 'runs.connect', {'after':0})['events']
                    window = display.window()
                    if events and window:
                        centers = [display.center(window, y) for y in (75,165)]
                        if all(x is not None for x in centers) and 218 <= centers[0] <= 221 and 157 <= centers[1] <= 159: break
                    time.sleep(.05)
                else: raise AssertionError('mixed preview did not reach expected rendered positions and event')
                assert [(e['type'],e['payload']) for e in events] == [('mixed.matched',{})], events
                print(json.dumps(dict(manager=manager, revision=revision, runId=rid, centers=centers)), flush=True)
            finally:
                display.close(display.dpy)
        finally:
            if rid:
                stopped = invoke('runs', 'stop', '--run', rid)
                assert stopped['state'] == 'stopping', stopped
                registry = Path('/tmp') / f'domiro-run-{os.getuid()}'
                paths = [registry / (rid + suffix) for suffix in ('.json', '.sock')]
                deadline = time.monotonic() + 6
                while any(p.exists() for p in paths) and time.monotonic() < deadline: time.sleep(.05)
                assert not any(p.exists() for p in paths)
        print(f'{manager}: direct preview stopped and unregistered', flush=True)


def orchestrate(author):
    runtime = 'domiro-clean-runtime:local'
    server = 'domiro-direct-preview-' + uuid.uuid4().hex
    volume = server + '-socket'
    def docker(*args): sp.run(['docker', *args], check=True)
    mount = volume + ':/tmp/.X11-unix'
    docker('volume', 'create', volume)
    try:
        docker('run','--rm','--network','none','-v',mount,runtime,'chmod','1777','/tmp/.X11-unix')
        docker('run','-d','--rm','--name',server,'--network','none','-u','1000:1000','--cap-drop','ALL','-v',mount,runtime,
               'Xvfb',':43','-screen','0','1024x768x24','-nolisten','tcp','-ac')
        try:
            docker('run','--rm','--network','none','-u','1000:1000','--cap-drop','ALL','--security-opt','no-new-privileges',
                   '-v',mount+':ro','-v',str(Path(__file__).resolve().parent)+':/drivers:ro','-e','DISPLAY=:43','-e','GDK_BACKEND=x11',
                   author,'python3','-B','/drivers/linux-original-preview-smoke.py','--private-author')
        finally: docker('stop',server)
    finally: docker('volume','rm',volume)


if __name__ == '__main__':
    if len(sys.argv) != 2: sys.exit('pass original-author image tag')
    if sys.argv[1] == '--private-author':
        assert os.getuid() == 1000 and {p.name for p in Path('/sys/class/net').iterdir()} == {'lo'}
        sys.path.insert(0, '/opt/acceptance')
        for manager in ('npm','bun'): preview(manager)
    else: orchestrate(sys.argv[1])
