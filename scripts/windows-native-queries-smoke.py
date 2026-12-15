# SPDX-License-Identifier: MIT
"""python -B scripts/windows-native-queries-smoke.py <paired-domiro.exe> <zig.exe>
Build the data with the CLI, then attach the test's own C module directly to
that disposable release to exercise native query capability scopes.
"""
from pathlib import Path
import hashlib, json, os, runpy, shutil, subprocess, sys, tempfile

here = Path(__file__).resolve().parent
private = runpy.run_path(str(here/'windows-card-smoke.py'))


def put(file, obj):
    file.write_text(json.dumps(obj), encoding='utf8')


def run(*args, **kwargs):
    return subprocess.run(args, check=True, timeout=120, **kwargs)


def test(root, cli, zig):
    src, app = root/'src', root/'app'
    run('bun', here/'hand-projection-card-project.ts', src)
    project = src/'domiro.project.json'
    doc = json.loads(project.read_bytes())
    for key in ('behaviors', 'events'):
        del doc[key]
    (src/'hand-card.js').unlink()
    doc['presentation']['bindings'] = [b for b in doc['presentation']['bindings'] if b['action']=='reframe']
    doc['presentation']['bindings'].insert(0, {'action':'reframe','marker':'show','op':'panel.show','panel':'dispatch'})
    put(src/'hand-card-reframe.action.json',{'format':'domiro.action/1','id':'reframe','plan':{'lane':'foreground','channels':[],
        'root':{'op':'sequence','children':[{'op':'emit','marker':marker} for marker in ('show','camera')]}}})
    doc['actions']['sources'] = ['hand-card-reframe.action.json','observed.action.json']
    reframe = next(t for t in doc['mcp']['tools'] if t['name']=='reframe')
    doc['mcp']['tools'] = [reframe,dict(reframe,name='observed',action='observed')]
    put(src/'observed.action.json',{'format':'domiro.action/1','id':'observed','plan':{'lane':'foreground','channels':[],
        'root':{'op':'emit','marker':'observed'}}})
    put(project,doc)
    panel = src/'hand-card.panel.json'
    ui = json.loads(panel.read_bytes())
    ui['root']['children'][1]['selectable'] = True
    put(panel,ui)
    run(cli,'build','--project',src,'--output',app,stdout=subprocess.DEVNULL)
    shutil.rmtree(src)
    dll = root/'native-frame-0.dll'
    run(zig,'cc','-target','x86_64-windows-gnu','-shared','-O2','-std=c11','-Wall','-Wextra','-Werror',
        '-DDOMIRO_FRAME_BUILD_MODULE','-I',here.parent/'native-behavior/include',here/'windows-native-queries-smoke.c','-o',dll,
        env=dict(os.environ,ZIG_GLOBAL_CACHE_DIR=str(root/'cache'),ZIG_LOCAL_CACHE_DIR=str(root/'local')))
    manifest = app/'app.manifest.json'
    packed = json.loads(manifest.read_bytes())
    assert 'behavior' not in packed and not (app/'domiro-behavior-runtime.dll').exists()
    packed['behaviorModels']=[{'id':'courier','triangleOffset':0,'triangleCount':4,'translation':[0,0,0]}]
    packed['nativeFrame']={'format':'domiro.app.native-frame/1','modules':[{'model':'courier','refs':[],
        'actions':['reframe','observed'],'library':dll.name,'sha256':hashlib.sha256(dll.read_bytes()).hexdigest(),
        'capabilities':{'projection':[{'viewport':'stage','world':True},
            {'viewport':'stage','instance':'courier','mesh':'hand-card.mesh.json','joint':'hand'}],
            'uiText':[{'panel':'dispatch','node':'body'}]}}]}
    dll.rename(app/dll.name)
    put(manifest,packed)
    check = json.loads(run(app/'domiro-player.exe','--check-manifest',manifest,stdout=subprocess.PIPE).stdout)
    assert check['nativeFrameCapabilities']==1
    with private['private_run'](app,kind='native') as (rpc,owned,status):
        def markers():
            return [e['marker'] for e in rpc('runs.watch',{'after':0})['events'] if e['type']=='execution.marker']
        try:
            private['wait'](lambda:'observed' in markers())
            assert markers()==['show','camera','observed'],markers()
        except Exception:
            print(rpc('runs.watch',{'after':0}), (root/'app.player.log').read_text(errors='replace'))
            raise
        print('native C (no VM): exact hand and world DIP, changed camera, denied elbow and heading, find/select/scroll/clear:',markers())


if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='domiro-native-queries-') as temp:
        test(Path(temp),Path(sys.argv[1]).resolve(strict=True),Path(sys.argv[2]).resolve(strict=True))
