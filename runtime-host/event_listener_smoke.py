"""Windows-only synthetic release smoke, with no profile writes or windows."""
from contextlib import ExitStack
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

from smoke_test import connect, expect_error, frame, write_all

SCRIPT = '''(self, refs, scene) => {
  let x=0,y=0,z=0;
  const place=s=>s.writePositions([[self,x,y,z]]);
  scene.event.on('connection.changed',(s,e)=>{x=e.data.attached?e.data.connections:-1;place(s);});
  const once=scene.event.on('message.note',(s,e)=>{
    if(e.data.run!==e.runId || e.data.n!==7 || !s.event.off(once)) throw Error('incorrect message');
    y+=e.data.n;place(s);
  });
  scene.event.on('action.completed',(s,e)=>{
    if(e.data.action==='long')throw Error('interrupted action completed');
    if(e.data.action!=='wave'||!e.data.executionId.startsWith(e.runId+':')) throw Error('incorrect execution');
    z++;place(s);
  });
  scene.event.on('action.interrupted',(s,e)=>{
    if(e.data.action!=='long'||!e.data.executionId.startsWith(e.runId+':')) throw Error('incorrect interruption');
    z+=10;place(s);
  });
  return {onEvent(s,e){if('runId' in e) throw Error('legacy envelope changed');}};
}'''

PUBLISHER = '''(self,refs,scene) => {
  scene.event.on('message.publish',(s,e)=>{
    const n=e.data.n;
    if(s.event.publish('other.program',{n}) || s.event.publish('fixture.published',{n:'wrong'})
       || !s.event.publish('fixture.published',{n})) throw Error('publish authorization mismatch');
    if(n===99)throw Error('deliberate publication rollback');
  });
  return {};
}'''


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def make_fixture(scratch, component):
    source = encode({
        'format': 'domiro.behavior.input/1', 'releaseId': '2' * 64,
        'scene': {'models': [{'id': 'probe', 'position': [0, 0, 0]}]},
        'fixedStep': {'dt': 1 / 60, 'steps': 1},
        'behaviors': [{'model': 'probe', 'refs': [], 'label': 'listener-probe.js', 'source': SCRIPT,
                       'capabilities': {'events': [], 'actions': [], 'frameworkEvents': [
                           {'type': 'connection.changed'}, {'type': 'message.note'},
                           {'type': 'action.completed', 'action': 'wave'},
                           {'type': 'action.completed', 'action': 'long'},
                           {'type': 'action.interrupted', 'action': 'long'},
                       ]}},
                      {'model': 'sender', 'controller': True, 'refs': [], 'label': 'sender.js',
                       'source': PUBLISHER, 'capabilities': {'events': [], 'actions': [], 'frameworkEvents': [
                           {'type': 'message.publish'}]}}],
    })
    (scratch / 'behavior.source.json').write_bytes(source)
    schema = {'type': 'object', 'additionalProperties': False, 'properties': {}}
    publication_schema = {**schema, 'required': ['n'], 'properties': {'n': {'type': 'number'}}}
    data = encode({'format': 'domiro.app/1', 'projectId': 'private.listener.probe',
                   'events': [{'type': kind, 'visibility': 'public', 'scope': 'current-user', 'description': '',
                               'publisher': {'program': sender}, 'payloadSchema': publication_schema}
                              for kind, sender in [('fixture.published', 'sender'), ('other.program', 'probe')]],
                   'tools': [{'name': name, 'description': name, 'inputSchema': schema,
                              'plan': {'lane': 'foreground', 'channels': [{'target': 'fixture', 'name': 'body'}],
                                       'root': {'op': 'wait', 'durationMs': 5000 if name == 'long' else 1}}}
                             for name in ('wave', 'ungranted', 'long')],
                   'behavior': {'format': 'domiro.app.behavior/1', 'source': 'behavior.source.json',
                                'sha256': digest(source), 'componentSha256': digest(component.read_bytes())},
                   'inboundMessages': [{'type': 'note', 'description': 'Synthetic test message', 'payloadSchema': {
                       **schema, 'required': ['run', 'n'],
                       'properties': {'run': {'type': 'string'}, 'n': {'type': 'number'}},
                   }}, {'type': 'publish', 'description': '', 'payloadSchema': publication_schema}]})
    manifest = scratch / 'app.manifest.json'
    manifest.write_bytes(data)
    return manifest


def scenario(driver, runtime):
    with tempfile.TemporaryDirectory(prefix='domiro-listeners-') as scratch, ExitStack() as cleanup:
        scratch = Path(scratch).resolve()
        driver = shutil.copy2(driver, scratch)
        component = Path(shutil.copy2(runtime, scratch / 'domiro-behavior-runtime.dll'))
        manifest = make_fixture(scratch, component)

        def start():
            run_id = str(uuid.uuid4())
            endpoint = rf'\\.\pipe\domiro-events-private-{run_id}'
            process = subprocess.Popen([driver, run_id, endpoint, str(manifest), 'headless-listeners'],
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            def stop():
                if process.poll() is None:
                    process.kill()
                process.communicate(timeout=3)
            cleanup.callback(stop)
            deadline = time.monotonic() + 5
            while process.poll() is None and time.monotonic() < deadline:
                try:
                    with connect(endpoint):
                        return run_id, endpoint, process
                except OSError:
                    pass
            raise AssertionError(process.communicate(timeout=2))

        a, b = start(), start()

        def call(handle, method, params=None, ident=1, stream=None):
            def invoke(open_stream):
                write_all(open_stream, frame(method, params, handle[0], ident))
                while line := open_stream.readline():
                    msg = json.loads(line)
                    if msg.get('id') == ident:
                        return msg
                raise AssertionError(f'No reply to {method}')
            if stream is not None:
                return invoke(stream)
            with connect(handle[1]) as opened:
                return invoke(opened)

        def pos(handle):
            state = call(handle, 'runs.status')['result']['behavior']
            assert state['state'] == 'running', state
            return state['positions'][0]['position']

        def wait_for(handle, expected):
            deadline = time.monotonic() + 4
            while time.monotonic() < deadline:
                if pos(handle) == expected:
                    return
                time.sleep(.01)
            raise AssertionError((expected, pos(handle)))

        def published(handle):
            return [event['payload']['n'] for event in call(handle, 'runs.connect', {'after': 0})['result']['events']
                    if event['type'] == 'fixture.published']

        with connect(a[1]) as viewer:
            assert call(a, 'runs.connect', {'readOnly': True}, stream=viewer)['result']['mode'] == 'readOnly'
            expect_error(call(a, 'messages.send', {'type': 'note', 'payload': {'run': a[0], 'n': 7}}, 2, viewer), 'permission_denied', 2)
        with connect(a[1]) as writer:
            assert call(a, 'runs.connect', {'attach': True}, stream=writer)['result']['attached']
            wait_for(a, [1, 0, 0])
            params = {'type': 'note', 'payload': {'run': a[0], 'n': 7}}
            assert call(a, 'messages.send', params, 2, writer)['result'] == {'accepted': True}
            wait_for(a, [1, 7, 0])
            assert call(a, 'messages.send', params, 3, writer)['result'] == {'accepted': True}
            def request(n, seq):
                assert call(a, 'messages.send', {'type': 'publish', 'payload': {'n': n}}, seq, writer)['result'] == {'accepted': True}
            request(7, 4)
            deadline = time.monotonic() + 4
            while published(a) != [7]:
                assert time.monotonic() < deadline, ('headless JS publication did not commit', published(a))
                time.sleep(.02)
            request(99, 5)
            deadline = time.monotonic() + 4
            tick = call(a, 'runs.status')['result']['behavior']['ticks']
            while call(a, 'runs.status')['result']['behavior']['ticks'] < tick + 3:
                assert time.monotonic() < deadline, 'headless clock did not advance after script fault'
                time.sleep(.02)
            assert published(a) == [7] and published(b) == [], 'failed publication escaped or crossed Runs'
        wait_for(a, [-1, 7, 0])
        for name in ('ungranted', 'long', 'wave'):
            assert call(a, 'actions.call', {'name': name, 'arguments': {}})['result']
        wait_for(a, [-1, 7, 11])
        time.sleep(.12)
        assert pos(a) == [-1, 7, 11] and pos(b) == [0, 0, 0]
        for child in (a, b):
            assert call(child, 'runs.stop')['result']['state'] == 'stopping'
            assert child[2].wait(timeout=4) == 0
            warnings = child[2].stderr.read().decode().splitlines()
            assert warnings == (["domiro-host: behavior binding 'sender' disabled (onEvent)"] if child is a else []), warnings
        print('PASS direct script Run: exact listener routes and isolation; successful publication commits, denied/failed publication does not')


if __name__ == '__main__':
    if os.name != 'nt':
        sys.exit('The process-only release test is Windows-only')
    scenario(Path(sys.argv[1]).resolve(strict=True), Path(sys.argv[2]).resolve(strict=True))
