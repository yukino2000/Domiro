"""Run native-only synthetic packages directly, without profile writes."""
from contextlib import ExitStack
import hashlib
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import time
import uuid

from smoke_test import connect, expect_error, frame, write_all


def encode(value):
    return json.dumps(value, separators=(',', ':')).encode()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def fixture(image):
    empty = {'type': 'object', 'additionalProperties': False, 'properties': {}}
    def shape(key):
        return {**empty, 'properties': {key: {'type': 'string'}}, 'required': [key]}
    def tool(name, root):
        return {'name': name, 'description': name, 'inputSchema': empty,
                'plan': {'lane': 'foreground', 'channels': [], 'root': root}}
    public = {'visibility': 'public', 'scope': 'current-user', 'description': ''}
    return {'format': 'domiro.app/1', 'projectId': 'native-event-qa', 'scene': 'scene.tri', 'pose': 'rest',
            'tools': [tool('seed', {'op': 'emit', 'marker': 'ready'}),
                      tool('follow', {'op': 'wait', 'durationMs': 80})],
            'behaviorModels': [],
            'nativeFrame': {'format': 'domiro.app.native-frame/1', 'modules': [
                {'model': 'listener', 'controller': True, 'library': image.name, 'sha256': digest(image.read_bytes()),
                 'refs': [], 'actions': ['follow'], 'capabilities': {
                    'events': ['fixture.seed'], 'frameworkEvents': [
                        {'type': 'connection.changed'}, {'type': 'message.note'},
                        {'type': 'action.completed', 'action': 'follow'}]}}]},
            'inboundMessages': [{'type': 'note', 'description': '', 'payloadSchema': shape('message')}],
            'events': [{**public, 'type': 'fixture.seed', 'publisher': {'action': 'seed', 'marker': 'ready'},
                        'payloadSchema': shape('label'), 'payload': {'label': 'static'}},
                       {**public, 'type': 'fixture.native', 'publisher': {'program': 'listener', 'runtime': 'native'},
                        'payloadSchema': shape('observed')}]}


def scenario(driver, image, player=None):
    with tempfile.TemporaryDirectory(prefix='domiro-native-event-smoke-') as temp, ExitStack() as cleanup:
        root = Path(temp).resolve()
        driver = Path(shutil.copy2(driver, root))
        image = Path(shutil.copy2(image, root / 'native-frame-0.dll'))
        manifest = root / 'app.manifest.json'
        app = fixture(image)
        exact = encode(app)
        manifest.write_bytes(exact)

        def prepare():
            run = str(uuid.uuid4())
            pipe = rf'\\.\pipe\domiro-native-event-{run}'
            return run, pipe, [driver, run, pipe, manifest, 'headless-native-events']

        def launch(data=exact):
            manifest.write_bytes(data)
            run, pipe, args = prepare()
            proc = subprocess.Popen(args, creationflags=subprocess.CREATE_NO_WINDOW,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            def close():
                if proc.poll() is None:
                    proc.kill()
                proc.communicate(timeout=4)
            cleanup.callback(close)
            try:
                with connect(pipe):
                    return run, pipe, proc
            except OSError:
                raise AssertionError(proc.communicate(timeout=4))

        a, b = launch(), launch()
        assert not (root / 'domiro-behavior-runtime.dll').exists()
        assert app['behaviorModels'] == [] and 'behavior' not in app

        def call(handle, method, params=None, seq=1, stream=None):
            def get(f):
                write_all(f, frame(method, params, handle[0], seq))
                while line := f.readline():
                    row = json.loads(line)
                    if row.get('id') == seq:
                        return row
                raise AssertionError(f'No reply to {method}')
            if stream is not None:
                return get(stream)
            with connect(handle[1]) as f:
                return get(f)

        def observed(handle):
            records = call(handle, 'runs.connect', {'after': 0})['result']['events']
            assert all(row['runId'] == handle[0] for row in records)
            return [row['payload']['observed'] for row in records if row['type'] == 'fixture.native']

        def until(want, handle=a):
            end = time.monotonic() + 4
            got = observed(handle)
            while got != want and time.monotonic() < end:
                time.sleep(.025)
                got = observed(handle)
            assert got == want, (want, got)

        def native_state(handle):
            return call(handle, 'runs.status')['result']['nativeFrame']

        def wait_for_ticks(handle, count=2):
            tick = native_state(handle)['ticks']
            deadline = time.monotonic() + 4
            while native_state(handle)['ticks'] < tick + count:
                assert time.monotonic() < deadline, 'native clock stopped after the rejected tick'
                time.sleep(.02)

        assert native_state(a)['positions'] == native_state(b)['positions'] == []

        with connect(a[1]) as reader:
            assert call(a, 'runs.connect', {'readOnly': True}, stream=reader)['result']['mode'] == 'readOnly'
            expect_error(call(a, 'messages.send', {'type': 'note', 'payload': {'message': 'input'}}, 2, reader),
                         'permission_denied', 2)
        with connect(a[1]) as writer:
            assert call(a, 'runs.connect', {'attach': True}, stream=writer)['result']['attached']
            until(['attached'])
            expect_error(call(a, 'messages.send', {'type': 'note', 'payload': {'foreign': 'input'}}, 2, writer),
                         'invalid_params', 2)
            assert call(a, 'actions.call', {'name': 'seed', 'arguments': {}}, 3, writer)['result']['executionId']
            until(['attached', 'public'])
            assert call(a, 'messages.send', {'type': 'note', 'payload': {'message': 'rollback'}}, 4, writer)['result'] == {'accepted': True}
            wait_for_ticks(a, 8)
            assert observed(a) == ['attached', 'public'], 'rejected tick leaked a publication or follow action'
            assert call(a, 'messages.send', {'type': 'note', 'payload': {'message': 'input'}}, 5, writer)['result'] == {'accepted': True}
            until(['attached', 'public', 'message', 'completed'])
        until(['attached', 'public', 'message', 'completed', 'detached'])
        assert observed(b) == []
        assert call(b, 'actions.call', {'name': 'seed', 'arguments': {}})['result']['executionId']
        until(['public'], b)
        assert observed(a) == ['attached', 'public', 'message', 'completed', 'detached']
        for child in (a, b):
            assert call(child, 'runs.stop')['result']['state'] == 'stopping'
            assert child[2].wait(timeout=4) == 0 and not child[2].stderr.read()
        print('PASS model-less ABI4 controller in two isolated headless Runs: public, duplex and action events; publication and rollback; no JS')

        with_model = fixture(image)
        reader_module = with_model['nativeFrame']['modules'][0]
        del reader_module['controller']
        reader_module['capabilities']['positions'] = 'read'
        reader_module['capabilities']['frameworkEvents'] += [
            {'type': f'message.{name}'} for name in ('readonly', 'inspect')]
        mover = Path(shutil.copy2(image, root / 'native-frame-1.dll'))
        with_model['nativeFrame']['modules'].append({
            'model': 'mover', 'library': mover.name, 'sha256': digest(mover.read_bytes()),
            'refs': [{'alias': 'target', 'model': 'listener', 'writable': True}],
            'capabilities': {'frameworkEvents': [{'type': 'message.move'}]}
        })
        with_model['behaviorModels'] = [
            {'id': name, 'translation': [0, 0, 0], 'triangleOffset': i, 'triangleCount': 1}
            for i, name in enumerate(('listener', 'mover'))]
        with_model['inboundMessages'] += [
            {'type': name, 'description': '', 'payloadSchema': app['tools'][0]['inputSchema']}
            for name in ('move', 'readonly', 'inspect')]
        read_only = launch(encode(with_model))
        with connect(read_only[1]) as writer:
            call(read_only, 'runs.connect', stream=writer)
            for seq, name in enumerate(('move', 'readonly', 'inspect'), 2):
                assert call(read_only, 'messages.send', {'type': name, 'payload': {}}, seq, writer)['result'] == {'accepted': True}
                wait_for_ticks(read_only)
            until(['read-only'], read_only)
            positions = {row['id']: row['position'] for row in native_state(read_only)['positions']}
            assert positions['listener'] == [1, 2, 3], positions
        assert call(read_only, 'runs.stop')['result']['state'] == 'stopping'
        assert read_only[2].wait(timeout=4) == 0 and not read_only[2].stderr.read()
        # Legacy writable self and the mover would contend for the same destination.
        del reader_module['capabilities']['positions']
        conflicting = encode(with_model)
        manifest.write_bytes(conflicting)
        _, _, args = prepare()
        result = subprocess.run(args, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW, timeout=6)
        assert result.returncode != 0 and b'conflicting native frame writers' in result.stderr and b'READY' not in result.stdout, result
        print('PASS read-only model observes another native writer and cannot stage a self position; legacy writer conflict rejects')

        modules = app['nativeFrame']['modules']
        modules[0]['capabilities']['localEvents'] = [{'panel': 'controls', 'node': 'trigger', 'type': 'button.press'}]
        panel = encode({'id': 'controls', 'title': 'Private native event witness', 'root': {
            'id': 'root', 'type': 'column', 'children': [
                {'id': node, 'type': 'button', 'label': node.capitalize(), 'style': {'height': 40}}
                for node in ('trigger', 'foreign')]}})
        name = f'panel-{digest(panel)}.json'
        (root / name).write_bytes(panel)
        app['panels'] = [{'id': 'controls', 'resource': name}]
        denied = encode(app)
        manifest.write_bytes(denied)
        _, _, args = prepare()
        result = subprocess.run(args, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW, timeout=6)
        assert result.returncode != 0 and b'desktop Player' in result.stderr and b'READY' not in result.stdout, result
        if player is not None:
            # The executable and test app have neither a JS manifest nor a sibling JS runtime.
            player = Path(shutil.copy2(player, root / 'domiro-player.exe'))
            modules[0]['capabilities']['frameworkEvents'] += [
                {'type': f'panel.{phase}', 'panel': 'controls'} for phase in ('shown', 'hidden')]
            app['presentation'] = {'bindings': [{'action': 'seed', 'marker': 'ready', 'op': 'panel.show', 'panel': 'controls'}]}
            (root / 'scene.tri').write_text('DOMIRO_TRIANGLES 1\n', encoding='ascii')
            desktop_case(player, manifest, encode(app), call, observed)


def desktop_case(player, manifest, exact, call, observed):
    """Launch the Player on a private, never-switched desktop."""
    win = runpy.run_path(str(Path(__file__).resolve().parent.parent / 'scripts/windows-overlay-routing-smoke.py'))
    c, w = win['c'], win['w']
    name = 'DomiroNativeEventQA-' + uuid.uuid4().hex
    desktop = win['create_desktop'](name, None, None, 0, 0x01ff, None)
    win['check'](desktop)
    run = str(uuid.uuid4())
    pipe = rf'\\.\pipe\domiro-native-event-{run}'
    handle = (run, pipe)
    proc = win['ProcessInfo']()
    log = manifest.with_name('private-player.log')
    try:
        manifest.write_bytes(exact)
        args = c.create_unicode_buffer(subprocess.list2cmdline([
            str(player), '--manifest', str(manifest), '--run', run, '--endpoint', pipe]))
        with open(win['os'].devnull, 'rb') as stdin, log.open('wb') as stdout:
            fds = [win['msvcrt'].get_osfhandle(f.fileno()) for f in (stdin,stdout)]
            startup = win['Startup'](cb=c.sizeof(win['Startup']), desktop='WinSta0\\'+name,
                                     flags=0x100, stdin=fds[0], stdout=fds[1], stderr=fds[1])
            try:
                for fd in fds:
                    win['os'].set_handle_inheritable(fd, True)
                win['check'](win['create_process'](str(player),args,None,None,True,0x08000000,
                    None,str(manifest.parent),c.byref(startup),c.byref(proc)))
            finally:
                for fd in fds:
                    win['os'].set_handle_inheritable(fd,False)
        win['close_handle'](proc.thread)
        assert call(handle,'runs.status')['result']['kind'] == 'desktop'
        assert call(handle,'actions.call',{'name':'seed','arguments':{}})['result']['executionId']
        win['wait'](lambda: set(observed(handle)) == {'shown','public'}, 'native panel show/public event missing')
        get_text = win['bind'](win['u'], 'GetWindowTextW', c.c_int, w.HWND, w.LPWSTR,c.c_int)
        enum_children = win['bind'](win['u'], 'EnumChildWindows', w.BOOL, w.HWND, win['ENUM'], w.LPARAM)
        def find(enumerate_windows,parent,fn,predicate):
            result = {}
            @win['ENUM']
            def visit(hwnd, _):
                pid = w.DWORD()
                win['window_thread'](hwnd,c.byref(pid))
                if pid.value == proc.pid:
                    text = c.create_unicode_buffer(128)
                    fn(hwnd,text,len(text))
                    if predicate(text.value):
                        result[text.value] = hwnd
                return True
            enumerate_windows(parent,visit,0)
            return result
        popup = win['wait'](lambda: find(win['enum_windows'],desktop,win['get_class'],
            lambda text: text=='Domiro.NativePanel'), 'private popup missing')['Domiro.NativePanel']
        buttons = find(enum_children,popup,get_text,lambda text: text in ('Foreign','Trigger'))
        win['check'](win['post_message'](buttons['Foreign'],0xf5,0,0))
        # Same GUI-thread FIFO and observably processed before the granted button.
        win['check'](win['post_message'](buttons['Trigger'],0xf5,0,0))
        win['wait'](lambda: observed(handle).count('completed')==1, 'granted native button did not dispatch follow action')
        win['check'](win['post_message'](popup,0x10,0,0))
        win['wait'](lambda: observed(handle).count('hidden')==1, 'native dismiss not delivered')
        assert sorted(observed(handle)) == ['button','completed','hidden','public','shown']
        assert call(handle,'runs.stop')['result']['state'] == 'stopping'
        assert win['wait_process'](proc.process, 5000)==0
        code = w.DWORD()
        win['check'](win['exit_code'](proc.process,c.byref(code)))
        assert code.value == 0, log.read_text(errors='replace')
        print('PASS panel-only Player on an unswitched private desktop: exact button, follow action, panel lifecycle, public event; no JS/model')
    except Exception:
        if log.exists():
            print(log.read_text(errors='replace'),file=sys.stderr)
        raise
    finally:
        if proc.process:
            if win['wait_process'](proc.process,0)==0x102:
                win['terminate'](proc.process,1)
                win['wait_process'](proc.process,4000)
            win['close_handle'](proc.process)
        win['check'](win['close_desktop'](desktop))


if __name__ == '__main__':
    scenario(*(Path(arg).resolve(strict=True) for arg in sys.argv[1:]))
