"""Build only the repository-owned fixtures, as the disposable author image user."""
import hashlib
import json
import os
from pathlib import Path
import pwd
import re
import shutil
import subprocess as sp
import sys


NATIVE = '''#include "domiro_frame_behavior.h"
static DomiroFrameResult DOMIRO_FRAME_CALL mount(const DomiroFrameCreate* in, void** state) {
    (void)in;
    *state = 0;
    return DOMIRO_FRAME_OK;
}
static DomiroFrameResult DOMIRO_FRAME_CALL update(void* state, const DomiroFrameStep* step) {
    (void)state;
    DomiroFramePositionWrite write = {step->self.handle, step->self.position};
    if (write.position.x < 2.0) write.position.x += 2.0 * step->dt_seconds;
    return step->stage_positions(step->write_context, &write, 1);
}
static void DOMIRO_FRAME_CALL unmount(void* state) { (void)state; }
const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), mount, update, unmount};
    return abi == DOMIRO_FRAME_ABI_VERSION ? &api : 0;
}
'''


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def save(path, value):
    path.write_text(json.dumps(value, indent=2) + '\n', encoding='utf-8')


def project(cli, root, kind, frame_cpp=False):
    sp.run([*cli, 'init', root], stdout=sp.DEVNULL, check=True, timeout=15)
    marker = root / 'domiro.project.json'
    setup = json.loads(marker.read_bytes())
    setup['display'] = {'surfaces': [{'id': 'main', 'viewport': 'desktop', 'layer': 'regular',
        'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 320, 'height': 240},
        'borderless': True, 'resizable': False}]}
    setup['application']['id'] = f'clean.behavior.{kind}'
    setup['camera'] = {'projection': 'orthographic', 'orthoHeight': 8, 'eye': [0, 0, 12]}
    scene_path = root / setup['application']['entryScene']
    scene = json.loads(scene_path.read_bytes())
    instance = scene['instances'][0]
    instance['transform'] = {'translation': [-2, 0, 0]}
    if kind == 'script':
        instance['transform']['translation'][1] = 1.5
        scene['instances'].append({**instance, 'id': 'second', 'transform': {'translation': [2, -1.5, 0]}})
        (root / 'move.js').write_text('''self => (scene, dt) => {
    const [[x,y,z]] = scene.readPositions([self]);
    scene.writePositions([[self, Math.min(2, x + 2 * dt), y, z]]);
}
''', encoding='utf-8')
        (root / 'move.ts').write_text('''(self: number) => (scene: any, dt: number) => {
    const [[x,y,z]] = scene.readPositions([self]);
    const bound: number = -2;
    scene.writePositions([[self, Math.max(bound, x - 2 * dt), y, z]]);
}
''', encoding='utf-8')
        setup['behaviors'] = {'modules': [{'model': instance['id'], 'module': 'move.js'},
                                          {'model': 'second', 'module': 'move.ts'}]}
    elif kind == 'native':
        (root / 'frame.c').write_text(NATIVE, encoding='utf-8')
        setup['nativeFrame'] = {'modules': [{'model': instance['id'], 'sources': ['frame.c']}]}
    elif kind == 'mixed':
        # J writes x=-2+tick/16. N copies J's PREVIOUS x only on tick 32;
        # the observer publishes once iff it sees the right old values on every tick.
        instance['id'] = 'j'
        instance['transform']['translation'][1] = 1.5
        scene['instances'].append({**instance, 'id': 'n', 'transform': {'translation': [2, -1.5, 0]}})
        (root / 'move.js').write_text('''self => scene => {
    const [[x,y,z]] = scene.readPositions([self]);
    scene.writePositions([[self, Math.min(2,x+1/16), y,z]]);
}''', encoding='utf-8')
        (root / 'observe.js').write_text('''(self, refs) => {
    let t=0, valid=true;
    return scene => {
        ++t;
        if(t>33) return;
        const [[n],[j]] = scene.readPositions([self,refs[0]]);
        valid = valid && j===-2+(t-1)/16 && n===(t===33 ? -1/16 : 2);
        if(t===33 && valid) scene.callAction("witness",{});
    };
}''', encoding='utf-8')
        frame = 'frame.cpp' if frame_cpp else 'frame.c'
        (root / frame).write_text(NATIVE.replace(
            'if (write.position.x < 2.0) write.position.x += 2.0 * step->dt_seconds;',
            'if (step->ref_count != 1 || !step->refs[0].alive) return DOMIRO_FRAME_CALLBACK_FAILED;\n'
            '    if (step->tick != 32) return DOMIRO_FRAME_OK;\n'
            '    write.position.x = step->refs[0].position.x;'), encoding='utf-8')
        setup['nativeFrame'] = {'modules': [{'model': 'n', 'sources': [frame],
            'refs': [{'alias': 'j', 'model': 'j', 'writable': False}]}]}
        setup['behaviors'] = {'modules': [{'model': 'j', 'module': 'move.js'},
            {'model': 'n', 'module': 'observe.js', 'refs': ['j'],
             'capabilities': {'positions': 'read', 'actions': ['witness'], 'events': []}}]}
        save(root / 'witness.json', {'format': 'domiro.action/1', 'id': 'witness', 'plan': {
            'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': 'matched'}}})
        schema = {'type': 'object', 'properties': {}, 'additionalProperties': False}
        setup['actions'] = {'sources': ['witness.json']}
        setup['mcp'] = {'tools': [{'name':'witness', 'action':'witness', 'description':'Observe synchronized step',
                                  'inputSchema':schema}]}
        setup['events'] = {'public': [{'type':'mixed.matched', 'description':'Both snapshots agree',
            'scope':'current-user', 'visibility':'public', 'publisher':{'action':'witness','marker':'matched'},
            'payloadSchema':schema, 'payload':{}}]}
    save(scene_path, scene)
    save(marker, setup)


def main(tarballs, work):
    assert os.getuid() == 1000 and pwd.getpwuid(os.getuid()).pw_name == 'domiro'
    assert Path.home() == Path('/home/domiro') and os.environ.get('DOMIRO_CLEAN_BEHAVIOR_AUTHOR') == '1'
    version = os.environ['DOMIRO_CLEAN_BEHAVIOR_VERSION']
    assert re.fullmatch(r'(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)(?:-[a-zA-Z0-9]+(?:[.-][a-zA-Z0-9]+)*)?', version)
    pins = {
        f'domiro-{version}.tgz': os.environ['DOMIRO_THIN_SHA256'],
        f'domiro-linux-x64-{version}.tgz': os.environ['DOMIRO_LINUX_SHA256'],
    }
    for name, sha in pins.items():
        assert re.fullmatch('[a-f0-9]{64}', sha) and digest(tarballs / name) == sha, name
    work.mkdir()
    assert {p.name for p in Path('/sys/class/net').iterdir()} == {'lo'}
    node = shutil.which('node')
    assert node and shutil.which('npm') and shutil.which('bun')
    for manager in ('npm', 'bun'):
        install_and_export(tarballs, work / manager, version, manager, node)


def install_and_export(tarballs, work, version, manager, node):
    work.mkdir(exist_ok=True)
    prefix = work / 'install'
    sp.run([node, 'packaging/install.cjs', tarballs, version, prefix, manager], check=True, timeout=240)
    platform = prefix / 'node_modules/@domiro/linux-x64'
    info = json.loads((platform / 'installation.json').read_bytes())
    assert info['distribution'] == 'toolchain-candidate' and info['releaseQualified'] is False
    assert info['version'] == version and info['target'] == 'linux-x64'
    assert digest(platform / 'toolchain.lock.json') == info['toolchainLockSha256']
    assert info['behaviorRuntime'] is True and info['behaviorCacheHelper'] is True
    cli = [node, prefix / 'node_modules/domiro/launcher.cjs']
    public_info = json.loads(sp.check_output([*cli, '--package-info'], timeout=15))
    assert all(public_info.get(key) == info[key] for key in (
        'version', 'target', 'distribution', 'releaseQualified', 'behaviorRuntime', 'behaviorCacheHelper',
        'toolchainLockSha256'))
    output = work / 'exports'
    output.mkdir()
    for kind in ('static', 'script', 'native', 'mixed'):
        root = work / f'source-{kind}'
        project(cli, root, kind, frame_cpp=True)
        build = [*cli, 'build', '--project', root, '--output', output / kind]
        # The installed native adapter resolves and verifies its own tools.
        env = dict(os.environ, PATH='/no-system-developer-tools')
        sp.run(build, env=env, check=True, timeout=300)
    print(f'{manager}: directly exported four fixtures using installed {version}, '
          f'toolchain lock {info["toolchainLockSha256"]}', flush=True)


if __name__ == '__main__':
    assert len(sys.argv) == 3
    main(*[Path(value).resolve() for value in sys.argv[1:]])
