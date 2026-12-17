# SPDX-License-Identifier: MIT
"""Generate the original Paper Lantern authored project (fresh directory only)."""
import argparse
import json
from pathlib import Path
import struct

FULL = dict(msaa=4, temporalAA=True, directionalShadows=True, viewTransform='agx', targetFps=120)
VARIANTS = {
    'full': {}, 'right': {}, 'no-mask': {}, 'no-ink': {},
    'no-shadow': {'directionalShadows': False}, 'right-no-shadow': {'directionalShadows': False},
    'standard': {'viewTransform': 'standard'}, 'no-taa': {'temporalAA': False},
    'single-sample': {'msaa': 1, 'temporalAA': False},
    'static': {}, 'static-no-taa': {'temporalAA': False},
}
SIZE, HEIGHT, ORTHO = 384, 288, 4.0


def author(source, variant):
    source.mkdir()

    import runpy
    write_asset = runpy.run_path(str(Path(__file__).with_name('fixture_mesh.py')))['write_asset']
    def write(file, kind, **fields):
        write_asset(source / file, {'format': f'domiro.{kind}/1', **fields})

    # Original hand-designed lantern: a skewed six-corner silhouette, two diamond
    # windows and a ring of sub-threshold opacity around each. The UVs are fixed
    # to the four corners of the caster; no receiver or ink is baked into the art.
    side = 128
    pixels = bytearray()
    for y in range(side):
        for x in range(side):
            u, v = (x + .5) / side, 1 - (y + .5) / side
            extent = min(.43, .22 + min(v - .05, .94 - v) * 1.8)
            margin = extent - abs(u - (.46 + .08 * v))
            holes = min(abs(u - .49) / .21 + abs(v - .69) / .17,
                        abs(u - .49) / .17 + abs(v - .28) / .14)
            alpha = 0 if margin < 0 or holes < .78 else 90 if holes < 1 or margin < .012 else 255
            stripe = int(.12 < v < .17 or .83 < v < .88)
            pixels.extend((32 + 44 * stripe, 83 + int(67 * v) + 25 * stripe, 236, alpha))
    header = struct.pack('<BBBHHBHHHHBB', 0, 0, 2, 0, 0, 0, 0, 0, side, side, 32, 0x28)
    (source / 'lantern.tga').write_bytes(header + pixels)

    masked = variant != 'no-mask'
    write('paper.material.json', 'material', baseTexture='lantern.tga', alphaMode='mask' if masked else 'opaque',
          **({'alphaCutoff': .5} if masked else {}))
    ink = {} if variant == 'no-ink' else {'toonInteriorInk': {
        'widthPx': 4, 'color': [.014, .017, .032], 'materialBoundary': True}}
    write('left.material.json', 'material', baseColorFactor=[.48, .53, .57, 1], alphaMode='opaque', **ink)
    write('right.material.json', 'material', baseColorFactor=[.47, .52, .56, 1], alphaMode='opaque', **ink)

    def corner(name, uv):
        return {'vertex': name, 'uv': uv}

    uv = [[0, 0], [1, 0], [1, 1], [0, 1]]
    write('lantern.mesh', 'mesh', vertices=[
        {'id': f'c{i}', 'position': [x, y, 0], 'weights': {'root': 1}}
        for i, (x, y) in enumerate([(-.78, -.46), (.79, -.40), (.86, 1.24), (-.81, 1.22)])],
        faces=[{'id': 'paper', 'material': 'paper.material.json', 'corners': [corner(f'c{i}', uv[i]) for i in range(4)]}])
    # Shared vertex IDs and identical endpoints weld the opposite-facing sides of
    # the *interior* edge at x=0. Both panels are coplanar, not overlapping shells.
    write('receiver.mesh', 'mesh', vertices=[{'id': f'r{i}', 'position': [x, y, 0]} for i, (x, y) in
          enumerate([(-2.53, -1.46), (0, -1.46), (2.53, -1.46), (-2.53, .23), (0, .23), (2.53, .23)])],
          faces=[{'id': name, 'material': f'{name}.material.json',
                  'corners': [corner(f'r{i}', tex) for i, tex in zip(indices, uv)]}
                 for name, indices in [('left', [0, 1, 4, 3]), ('right', [1, 2, 5, 4])]])
    for name in ('lantern', 'receiver'):
        write(f'{name}.model.json', 'model', meshes=[f'{name}.mesh'])
    x = .80 if variant.startswith('right') else -.80
    write('stage.scene.json', 'scene', instances=[
        {'id': 'receiver', 'model': 'receiver.model.json'},
        {'id': 'lantern', 'model': 'lantern.model.json', 'transform': {'translation': [x, 0, 1]}}],
        lights=[{'id': 'key', 'type': 'directional', 'direction': [.82, .84, 1], 'color': [1, .95, .82], 'intensity': 5},
                {'id': 'fill', 'type': 'directional', 'direction': [.18, .14, 1], 'color': [.65, .79, 1], 'intensity': .25}])
    identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    write('lantern.rig.json', 'rig', id='lantern', joints=[{'id': 'root', 'parent': None}])
    write('lantern.skin.json', 'skin', rig='lantern', mesh='lantern.mesh', modelFromRig=identity,
          inverseBind={'root': identity})
    write('sway.clip.json', 'clip', rig='lantern', duration=3.2, tracks=[{
        'joint': 'root', 'translation': [{'time': t, 'value': [p, 0, 0]} for t, p in
        [(0, 0), (.60, 0), (1.45, 1.60), (2, 1.60), (2.85, 0), (3.2, 0)]]}])
    deformation = {'instance': 'lantern', 'rig': 'lantern.rig.json', 'skins': [
        {'mesh': 'lantern.mesh', 'skin': 'lantern.skin.json'}], 'clips': {'sway': 'sway.clip.json'}}
    if not variant.startswith('static'):
        deformation['graph'] = {'initial': 'idle', 'parameters': {},
                                'states': {'idle': {'clip': 'sway', 'loop': True}}, 'transitions': []}
    # Source uses `rendering`; public CLI writes `renderQuality` into the release.
    write('domiro.project.json', 'project', application={'id': 'fixture.paper-lantern', 'entryScene': 'stage.scene.json'},
          rendering=FULL | VARIANTS[variant], deformation=[deformation],
          display={'surfaces': [{'id': 'paper', 'viewport': 'stage', 'layer': 'overlay', 'transparent': True,
                                'borderless': True, 'resizable': False, 'windowMovable': False,
                                'extent': {'mode': 'fixed', 'unit': 'dip', 'width': SIZE, 'height': HEIGHT}}]},
          cameras=[{'id': 'view', 'projection': 'orthographic', 'eye': [0, 0, 8], 'target': [0, 0, 0],
                    'up': [0, 1, 0], 'orthoHeight': ORTHO, 'near': .1, 'far': 20}],
          viewports=[{'id': 'stage', 'camera': 'view'}])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('--variant', choices=VARIANTS, default='full')
    args = parser.parse_args()
    author(args.source, args.variant)
