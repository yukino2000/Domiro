# SPDX-License-Identifier: MIT
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def encode(document):
    return json.dumps(document, separators=(',', ':')).encode()



def exercise(driver, fixture, runtime=None):
    with tempfile.TemporaryDirectory(prefix='domiro-native-motion-') as temp:
        root = Path(temp)
        manifest = root / 'app.manifest.json'
        image = root / ('native-frame-0.dll' if sys.platform == 'win32' else 'native-frame-0.so')
        shutil.copyfile(fixture, image)
        digest = hashlib.sha256(image.read_bytes()).hexdigest()
        app = {'format': 'domiro.app/1', 'projectId': 'native-motion-fixture', 'tools': []}

        def run(mode, expected=None, js=None):
            extra = [] if js is None else [str(js)]
            proc = subprocess.run([driver, mode, str(manifest), *extra], capture_output=True, text=True, timeout=5)
            assert proc.returncode == 0, proc.stdout + proc.stderr
            if expected:
                assert expected in proc.stdout, proc.stdout
            return proc.stdout.strip()

        manifest.write_bytes(encode(app))
        run('pure')
        models = [{'id': model, 'translation': [3, 4, 0], 'triangleOffset': i, 'triangleCount': 1}
                  for i, model in enumerate(('self', 'target', 'js'))]
        app['behaviorModels'] = models
        app['lifecycleModels'] = [{key: row[key] for key in ('id', 'triangleOffset', 'triangleCount')}
                                  for row in models[:2]]
        app['nativeFrame'] = {'format': 'domiro.app.native-frame/1', 'modules': [
            {'model': 'self', 'library': image.name, 'sha256': digest,
             'refs': [{'alias': 'w', 'model': 'target', 'writable': True}]}]}
        exact = encode(app)
        manifest.write_bytes(exact)
        run('validate')
        # Interleaved JS rows must not consume an ordinal in the native grant table.
        read = {'program': 'self', 'runtime': 'native',
                'target': {'kind': 'panel.rotation', 'id': 'info', 'node': 'angle'}, 'access': 'read'}
        write = {'program': 'self', 'runtime': 'native',
                 'target': {'kind': 'panel.text', 'id': 'info', 'node': 'label'}, 'access': 'write'}
        rows = [read, dict(read, runtime='js'), write]
        property_app = dict(app, scriptProperties=rows)
        property_app['nativeFrame'] = dict(app['nativeFrame'], modules=[
            dict(app['nativeFrame']['modules'][0], refs=[{'alias': 'p', 'model': 'target', 'writable': False}])])
        for bad, diagnostic in [
            ([dict(read, program='missing')], 'unknown native script property program'),
            ([dict(read, access='unknown')], 'invalid native script property access'),
            ([read] * 17, 'too many native script properties'),
        ]:
            manifest.write_bytes(encode(dict(property_app, scriptProperties=bad)))
            run('validate-denied', diagnostic)
        property_bytes = encode(property_app)
        manifest.write_bytes(property_bytes)
        run('validate')
        run('properties', 'native signed property bridge committed and rolled back')
        cap_app = dict(app, viewports=[{'id': 'main'}], panels=[{'id': 'chat'}],
                       deformation=[{'instance': 'target', 'mesh': 'rig'}], tools=[{'name': 'ping'}],
                       events=[{'type': kind, 'publisher': {'program': 'self', 'runtime': 'native'}}
                               for kind in ('public.in', 'public.abort', 'notice')])
        cap_app['inputComponents'] = [{'id': 'body', 'surface': 'main', 'rect': [0, 0, 320, 240]}]
        cap_app['webSurfaces'] = [{'id': 'panel.main'}]
        cap_app['nativeFrame'] = dict(app['nativeFrame'], modules=[
            dict(app['nativeFrame']['modules'][0],
                 refs=[{'alias': 'caps', 'model': 'target', 'writable': False}],
                 capabilities={
                     'events': ['public.in', 'public.abort'],
                     'projection': [{'viewport': 'main', 'world': True},
                                    {'viewport': 'main', 'instance': 'target', 'mesh': 'rig', 'joint': 'head'}],
                     'uiText': [{'panel': 'chat', 'node': 'history'}],
                     'localEvents': [{'panel': 'chat', 'node': 'entry', 'type': 'entry.submit'}],
                     'frameworkEvents': [
                         {'type': 'action.completed', 'action': 'ping'},
                         {'type': 'input.key', 'surface': 'main', 'key': 'Any'},
                         {'type': 'input.pointer', 'surface': 'main', 'component': 'body'},
                         {'type': 'web.message', 'page': 'panel.main'},
                     ],
                 })])
        cap_bytes = encode(cap_app)
        manifest.write_bytes(cap_bytes)
        run('validate')
        run('capabilities', 'native signed capability bridge verified without JS')
        manifest.write_bytes(encode(dict(cap_app, webSurfaces=[{'id': 'panel.other'}])))
        run('validate-denied', 'unknown web message page')
        manifest.write_bytes(encode(dict(cap_app, events=[{'type': 'web.message'}])))
        run('validate-denied', 'web message event type cannot be public')
        def ownership_app(controller):
            owner = 'app.controller' if controller else 'self'
            module = dict(app['nativeFrame']['modules'][0], model=owner, actions=['ping'],
                          refs=[] if controller else [{'alias': 'read-self', 'model': 'target', 'writable': True}],
                          capabilities={'events': ['public.in', 'public.abort']})
            if controller:
                module['controller'] = True
                module['capabilities']['projection'] = [{'viewport': 'main', 'world': True}]
                module['capabilities']['localEvents'] = [{'panel':'chat', 'node':'entry', 'type':'button.press'}]
            else:
                module['capabilities']['positions'] = 'read'
            result = dict(app, nativeFrame=dict(app['nativeFrame'], modules=[module]),
                         events=[{'type': kind,'publisher': {'program':owner,'runtime':'native'}}
                                 for kind in ('public.in','public.abort','notice')],
                         scriptProperties=[{'program':owner,'runtime':'native','access':'write',
                                            'target':{'kind':'panel.rotation','id':'chat','node':'entry'}}],
                         tools=[{'name':'ping'}], panels=[{'id':'chat'}], viewports=[{'id':'main'}])
            if controller:
                result.pop('lifecycleModels')
                result['behaviorModels'] = []
            else:
                result['interaction'] = {'grabs':[{'instance':'self','mode':'static'}]}
            return result

        for mode, expected in [('controller', 'controller without models verified'),
                               ('read-self', 'read-only self and writable reference verified')]:
            data = encode(ownership_app(mode == 'controller'))
            manifest.write_bytes(data)
            run('validate')
            run(mode, expected)
        if sys.platform == 'win32' and runtime:
            installed = root / 'installed'
            installed.mkdir()
            copied_driver = shutil.copy2(driver, installed / Path(driver).name)
            component = installed / 'domiro-behavior-runtime.dll'
            shutil.copy2(runtime, component)
            shutil.copy2(component, root / component.name)
            mixed = ownership_app(False)
            mixed.pop('interaction')
            source = encode({
                'format': 'domiro.behavior.input/1', 'releaseId': 'b' * 64,
                'fixedStep': {'dt': 1 / 60, 'steps': 1},
                'scene': {'models': [{'id': item['id'], 'position': item['translation']} for item in models]},
                'behaviors': [{'model':'self', 'label':'writer.js', 'refs':[], 'source':
                              'self => scene => {const [[x,y,z]]=scene.readPositions([self]);'
                              'scene.writePositions([[self,x+1,y,z]]);}'}],
            })
            (root / 'behavior.source.json').write_bytes(source)
            mixed['behavior'] = {'format': 'domiro.app.behavior/1', 'source': 'behavior.source.json',
                                 'sha256': hashlib.sha256(source).hexdigest(),
                                 'componentSha256': hashlib.sha256(component.read_bytes()).hexdigest()}
            data = encode(mixed)
            manifest.write_bytes(data)
            proc = subprocess.run([copied_driver,'mixed-read-self',str(manifest)],
                                  capture_output=True, text=True, timeout=8)
            assert proc.returncode == 0 and 'observed mixed pre-tick JS writer' in proc.stdout, proc.stdout + proc.stderr
            print(proc.stdout.strip())
        manifest.write_bytes(exact)
        js = root / 'behavior.source.json'
        js.write_bytes(encode({'fixedStep': {'dt': 1 / 60}, 'behaviors': [{'model': 'js', 'refs': ['target']}]}))
        mixed = dict(app, behavior={'sha256': hashlib.sha256(js.read_bytes()).hexdigest()})
        manifest.write_bytes(encode(mixed))
        run('validate-denied', 'validated JS behavior bytes')
        run('validate-denied', 'conflicting native and JS/grab position writers: target', js)
        js.write_bytes(encode({'fixedStep': {'dt': 1 / 60}, 'behaviors': [{'model': 'js', 'refs': []}]}))
        mixed['behavior']['sha256'] = hashlib.sha256(js.read_bytes()).hexdigest()
        manifest.write_bytes(encode(mixed))
        run('validate', js=js)
        mismatch = json.loads(js.read_bytes())
        mismatch['fixedStep']['dt'] = 0.25
        js.write_bytes(encode(mismatch))
        mixed['behavior']['sha256'] = hashlib.sha256(js.read_bytes()).hexdigest()
        manifest.write_bytes(encode(mixed))
        run('validate-denied', 'requires a 1/60 second fixed step', js)
        manifest.write_bytes(encode(dict(app, interaction={'hair': []})))
        run('validate')
        bad_lifecycle = dict(app, lifecycleModels=[{'id': 'unknown'}])
        manifest.write_bytes(encode(bad_lifecycle))
        run('validate-denied', 'unknown native frame model: unknown')
        app['interaction'] = {'grabs': [{'instance': 'target'}]}
        manifest.write_bytes(encode(app))
        run('validate-denied', 'conflicting native and JS/grab position writers: target')
        manifest.write_bytes(exact)
        assert run('move') == 'native ticks=9 self.x=12 ref.y=22'
        assert run('lifecycle') == 'native model lifecycle verified'
        # Independent fresh readers accept harmless manifest formatting but still verify images.
        manifest.write_bytes(exact + b'\n')
        run('validate')
        original = image.read_bytes()
        image.write_bytes(original + b'tamper')
        run('denied', 'digest mismatch')
        run('validate-denied', 'digest mismatch')
        image.write_bytes(original)
        app.pop('interaction')
        app['nativeFrame']['modules'][0]['refs'] = [{'alias': 'r', 'model': 'target', 'writable': False}]
        manifest.write_bytes(encode(app))
        assert run('read-only-lifecycle') == 'native model lifecycle verified'
        if sys.platform != 'win32' and runtime:
            installed = root / 'installed'
            installed.mkdir(mode=0o700)
            driver = shutil.copy2(driver, installed / Path(driver).name)
            component = installed / 'libdomiro-behavior-runtime.so'
            shutil.copy2(runtime, component)
            app['nativeFrame']['modules'][0]['refs'] = [{'alias': 'm', 'model': 'js', 'writable': False}]
            mixed_models = [{'id': id, 'translation': [x, 0, 0], 'triangleOffset': i, 'triangleCount': 1}
                            for i, (id, x) in enumerate((('self', 10), ('js', 3), ('observer', 0)))]
            app['behaviorModels'] = mixed_models
            app['lifecycleModels'] = [{k: row[k] for k in ('id', 'triangleOffset', 'triangleCount')}
                                      for row in mixed_models[:2]]
            app['tools'] = [{'name': 'observe'}]
            app['events'] = [{'type': 'fixture.fail'}]
            shutil.copyfile(component, root / component.name)
            js.write_bytes(encode({
                'format': 'domiro.behavior.input/1', 'releaseId': hashlib.sha256(b'mixed-fixture').hexdigest(),
                'fixedStep': {'dt': 1 / 60, 'steps': 1},
                'scene': {'models': [{'id': row['id'], 'position': row['translation']} for row in mixed_models]},
                'behaviors': [
                    {'model': 'js', 'label': 'write.js', 'refs': [], 'source':
                     'self => scene => {const [[x]] = scene.readPositions([self]);scene.writePositions([[self,x+1,0,0]]);}'},
                    {'model': 'observer', 'label': 'read.js', 'refs': ['self'],
                     'capabilities': {'events': ['fixture.fail'], 'actions': ['observe'], 'positions': 'read'},
                     'source': '(_,[other]) => ({onEvent(){throw new Error("fixture fault");},fixedUpdate(scene){'
                               'let x;try {x=scene.readPositions([other])[0][0];}'
                               'catch (e) {if (!(e instanceof ReferenceError)) throw e; x=-77;}'
                               'scene.callAction(\"observe\",{x});}})'},
                ]}))
            app['behavior'] = {'format': 'domiro.app.behavior/1', 'source': js.name,
                               'sha256': hashlib.sha256(js.read_bytes()).hexdigest(),
                               'componentSha256': hashlib.sha256(component.read_bytes()).hexdigest()}
            manifest.write_bytes(encode(app))
            print(run('mixed', 'mixed pre-step, backpressure, independence and remount verified'))


if __name__ == '__main__':
    exercise(*sys.argv[1:])
