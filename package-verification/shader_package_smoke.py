# SPDX-License-Identifier: MIT
"""Run offscreen Player/Renderer on a scratch copy of a compiled synthetic shader app."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile


def sha(data):
    return hashlib.sha256(data).hexdigest()


def run(binary, *args, error=None):
    result = subprocess.run([binary, *args], capture_output=True, text=True, timeout=45)
    if error is not None:
        assert result.returncode != 0 and error in result.stderr, (result.stdout, result.stderr)
        assert 'backend=' not in result.stderr, result.stderr
    else:
        assert result.returncode == 0, result.stderr
    return result

def build_fixture(author, work):
    source, package = work / 'source', work / 'app'
    run(author, 'init', source)
    mark = source / 'domiro.project.json'
    config = json.loads(mark.read_bytes())
    config['display'] = {'surfaces': [{'id': 'main', 'viewport': 'desktop', 'layer': 'regular',
        'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 80, 'height': 80}}]}
    mark.write_text(json.dumps(config), encoding='utf-8')
    for mesh in source.rglob('*.mesh.json'):
        doc = json.loads(mesh.read_bytes())
        for face in doc['faces']:
            face['material'] = 'color.material.json'
        mesh.write_text(json.dumps(doc), encoding='utf-8')
    (source / 'color.material.json').write_text(json.dumps({
        'format': 'domiro.material/1', 'shader': 'color.gdshader',
    }), encoding='utf-8')
    (source / 'color.gdshader').write_text(
        'shader_type spatial; render_mode unshaded, cull_disabled;\n'
        'void fragment() { ALBEDO = vec3(0.1, 0.85, 0.35); }\n', encoding='utf-8')
    run(author, 'build', '--project', source, '--output', package)
    shutil.rmtree(source)
    return package


def has_authored_green(data):
    start = 18 + data[0]
    return any(g > 225 and g > r + 60 and g > b + 45 and a == 255
               for b, g, r, a in struct.iter_unpack('BBBB', data[start:]))



def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('player', type=Path)
    parser.add_argument('renderer', type=Path)
    parser.add_argument('package', type=Path, nargs='?', help='synthetic built app with real compiler output')
    parser.add_argument('--author', type=Path, help='staged CLI beside shader tools; build a synthetic fixture')
    parser.add_argument('--gpu-backend', choices=('vulkan', 'opengl'), default='vulkan')
    args = parser.parse_args()
    if bool(args.package) == bool(args.author):
        parser.error('specify a synthetic package or --author')
    player, renderer = [path.resolve(strict=True) for path in (args.player, args.renderer)]
    with tempfile.TemporaryDirectory(prefix='domiro-shader-package-') as directory:
        work = Path(directory)
        package = (build_fixture(args.author.resolve(strict=True), work) if args.author else
                   shutil.copytree(args.package.resolve(strict=True), work / 'app',
                                   ignore=shutil.ignore_patterns('*.exe', 'launch.cmd')))
        manifest = package / 'app.manifest.json'
        document = json.loads(manifest.read_bytes())
        assert 'behavior' not in document and 'nativeFrame' not in document, 'fixture must be shader-only'
        descriptor = document['shaderPrograms']
        scene = package / 'scene.render'
        scene_bytes = scene.read_bytes()
        assert sha(scene_bytes) == descriptor['sceneSha256']
        program = package / descriptor['programs'][0]
        program_bytes = program.read_bytes()
        assert program.name == f'shader-{sha(program_bytes)}.dsh'

        def check(error=None):
            return run(player, '--check-manifest', manifest, error=error)

        def verify_render(proc, out, error):
            if error:
                assert not out.exists()
            else:
                assert f'backend={args.gpu_backend}' in proc.stderr, proc.stderr
                assert 'known_software=no' in proc.stderr and 'fallback_reason=\n' in proc.stderr, proc.stderr
            return out

        def render(name, error=None):
            out = work / f'{name}.tga'
            proc = run(player, '--render-manifest', manifest, '--backend', 'gpu', '--gpu-backend',
                       args.gpu_backend, '--output', out, error=error)
            return verify_render(proc, out, error)

        def write_manifest():
            manifest.write_text(json.dumps(document), encoding='utf-8')

        assert json.loads(check().stdout)['materialShader'] == 1
        out = render('direct')
        assert out.read_bytes() == render('repeat').read_bytes()
        width, height, bpp = struct.unpack_from('<HHB', out.read_bytes(), 12)
        assert bpp == 32 and any(out.read_bytes()[21::4]), 'direct render has no covered pixels'

        def standalone(name, error=None):
            out = work / f'{name}.tga'
            proc = run(renderer, '--gpu', '--scene', '--gpu-backend', args.gpu_backend,
                       scene, out, str(width), str(height), error=error)
            return verify_render(proc, out, error)

        standalone_frame = standalone('renderer-direct').read_bytes()
        assert any(standalone_frame[21::4]), 'direct Renderer has no covered pixels'
        assert standalone_frame == standalone('renderer-repeat').read_bytes()
        if args.author:
            assert has_authored_green(out.read_bytes()) and has_authored_green(standalone_frame)

        program.write_bytes(program_bytes + b'\n')
        check('shader program SHA-256 mismatch')
        render('changed-program', error='shader program SHA-256 mismatch')
        standalone('renderer-changed-program', error='shader program SHA-256 mismatch')
        program.write_bytes(program_bytes)
        scene.write_bytes(scene_bytes + b'\n')
        check('shader scene SHA-256 mismatch')
        render('changed-scene', error='shader scene SHA-256 mismatch')
        standalone('renderer-changed-scene', error='shader scene SHA-256 mismatch')
        scene.write_bytes(scene_bytes)

        del document['shaderPrograms']
        write_manifest()
        check('require package')
        render('no-inventory', error='require package')
        standalone('renderer-no-inventory', error='require package')
        document['shaderPrograms'] = descriptor
        other_bytes = program_bytes + b'\n'
        other = f'shader-{sha(other_bytes)}.dsh'
        (package / other).write_bytes(other_bytes)
        scene.write_bytes(scene_bytes.replace(program.name.encode(), other.encode()))
        descriptor['sceneSha256'] = sha(scene.read_bytes())
        write_manifest()
        render('undeclared-program', error='not in authorized package snapshot')
        scene.write_bytes(scene_bytes)
        descriptor['sceneSha256'] = sha(scene_bytes)
        descriptor['programs'].append(other)
        write_manifest()
        render('unused-program', error='unused authorized shader artifact')
    print('Shader package: static check, deterministic direct Player/Renderer, scene/program digest and inventory checks passed')


if __name__ == '__main__':
    main()
