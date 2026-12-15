# SPDX-License-Identifier: MIT
"""Author the repository-owned game with the installed, archive-locked compiler."""
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess as sp
import sys


WIDTH, HEIGHT = 560, 440
EVENT_Y = tuple(range(-2, -10, -1))
MARKERS = [f'possession-{i}' for i in range(1, 5)] + [f'goal-{i}' for i in range(1, 5)] + ['changes', 'idle']
KINDS = (('script', 2), ('script', 3), ('native-c', 2), ('native-cpp', 3), ('static', 2))


def project(cli, root, kind, seed):
    sp.run([cli, 'init', root], check=True, stdout=sp.DEVNULL, timeout=15)
    marker = root / 'domiro.project.json'
    setup = json.loads(marker.read_bytes())
    setup['application']['id'] = f'detached.match.{kind}.{seed}'
    setup['display'] = {'surfaces': [{'id': 'main', 'viewport': 'desktop', 'layer': 'regular',
        'extent': {'mode': 'fixed', 'unit': 'dip', 'width': WIDTH, 'height': HEIGHT},
        'borderless': True, 'resizable': False}]}
    setup['camera'] = {'projection': 'orthographic', 'orthoHeight': 22, 'eye': [0, 0, 24]}

    def put(path, value):
        (root / path).write_text(json.dumps(value) + '\n', encoding='utf-8')

    def model(leaf, dy, half):
        mesh = f'meshes/{leaf}.mesh.json'
        points = [(-half, dy-half), (half, dy-half), (half, dy+half), (-half, dy+half)]
        put(mesh, {'format': 'domiro.mesh/1',
                   'vertices': [{'id': str(i), 'position': [x, y, 0]} for i, (x, y) in enumerate(points)],
                   'faces': [{'id': 'square', 'corners': [{'vertex': str(i), 'uv': uv}
                              for i, uv in enumerate(((0, 0), (1, 0), (1, 1), (0, 1)))]}]})
        file = f'models/{leaf}.model.json'
        put(file, {'format': 'domiro.model/1', 'meshes': [mesh]})
        return file

    board = model('witness', 0, .14)
    red = model('red-pet', 2, .24)
    blue = model('blue-pet', 3, .24)
    ball = model('ball', 4, .16)
    score = model('score', 5, .17)
    instances = []
    for id_, file, pos in [('red', red, [-2, 0, 1]), ('blue', blue, [2, 0, 2]),
                          ('ball', ball, [0, 0, 0]), ('score', score, [0, 0, seed]),
                          ('recorder', board, [-11.5, 0, 0])]:
        instances.append({'id': id_, 'model': file, 'transform': {'translation': pos}})
    for id_, y in zip(MARKERS, (*EVENT_Y, 8, 9)):
        instances.append({'id': id_, 'model': board, 'transform': {'translation': [-11.5, y, 0]}})
    put(setup['application']['entryScene'], {'format': 'domiro.scene/1', 'instances': instances})
    game_refs = [('red', ['ball', 'score']), ('blue', ['ball', 'score']), ('ball', ['red', 'blue', 'score'])]
    recorder_refs = ['red', 'blue', 'ball', 'score', *MARKERS]
    assets = Path(__file__).parent
    if kind == 'script':
        # Keep gameplay verbatim; the in-process core test's audit action is replaced by a
        # separate recorder vertex stream, so this package needs no public action grant.
        game = (assets / 'parity_game.js').read_text(encoding='utf-8')
        lines = game.splitlines(keepends=True)
        audit = [line for line in lines if "scene.callAction('match.audit'," in line]
        assert len(audit) == 1
        (root / 'parity_game.js').write_text(game.replace(audit[0], ''), encoding='utf-8')
        shutil.copyfile(assets / 'detached_match_recorder.js', root / 'detached_match_recorder.js')
        setup['behaviors'] = {'modules': [{'model': m, 'module': 'parity_game.js', 'refs': refs}
                                           for m, refs in game_refs] + [
            {'model': 'recorder', 'module': 'detached_match_recorder.js', 'refs': recorder_refs}]}
    elif kind.startswith('native-'):
        for name in ('parity_game.c', 'parity_game_cpp.cpp', 'detached_match_recorder.c'):
            shutil.copyfile(assets / name, root / name)
        source = 'parity_game.c' if kind == 'native-c' else 'parity_game_cpp.cpp'
        setup['nativeFrame'] = {'modules': [
            {'model': m, 'sources': [source], 'refs': [
                {'alias': r, 'model': r, 'writable': m == 'ball' and r == 'score'} for r in refs]}
            for m, refs in game_refs] + [{'model': 'recorder', 'sources': ['detached_match_recorder.c'],
                'refs': [{'alias': r, 'model': r, 'writable': r in MARKERS} for r in recorder_refs]}]}
    put(marker.name, setup)


def main(tarballs, work):
    assert os.getuid() == 1000 and Path.home() == Path('/home/domiro')
    assert not (Path.home() / '.domiro').exists()
    common = runpy.run_path('/opt/acceptance/clean-behavior-author.py')
    version, digest = common['VERSION'], common['digest']
    for name, sha in common['TARBALLS'].items():
        assert digest(tarballs / name) == sha, name
    work.mkdir()
    prefix = work / 'install'
    sp.run(['bun', 'packaging/install.cjs', tarballs, version, prefix, 'bun'], check=True, timeout=120)
    platform = prefix / 'node_modules/@domiro/linux-x64'
    build_info = json.loads((platform / 'installation.json').read_bytes())
    assert build_info['distribution'] == 'toolchain-candidate' and build_info['releaseQualified'] is False
    lock_sha = build_info['toolchainLockSha256']
    assert digest(platform / 'toolchain.lock.json') == lock_sha
    out = work / 'exports'
    out.mkdir()
    bin_dir = platform / 'bin'
    for leaf in ('domiro', 'domiro-player', 'domiro-host', 'domiro-render', 'domiro-behavior', 'libdomiro-behavior-runtime.so'):
        dest = bin_dir / leaf
        dest.unlink(missing_ok=True)
        shutil.copy2(Path('dist') / leaf, dest)
    cli = bin_dir / 'domiro'
    for kind, seed in KINDS:
        name = f'{kind}-{seed}'
        root = work / ('source-' + name)
        project(cli, root, kind, seed)
        argv = [cli, 'build', '--project', root, '--output', out / name]
        env = dict(os.environ, PATH='/no-system-developer-tools')
        sp.run(argv, env=env, check=True, timeout=300)
    (out / 'author.json').write_text(json.dumps({'compilerVersion': version, 'toolchainLockSha256': lock_sha,
        'compilerDistribution': 'toolchain-candidate', 'releaseQualified': False}) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main(*[Path(value).resolve() for value in sys.argv[1:]])
