# SPDX-License-Identifier: MIT
import hashlib
import json
import os
import pathlib
import pwd
import shutil
import subprocess
import sys
import tempfile


def digest(data):
    return hashlib.sha256(data).hexdigest()


def document(value):
    return json.dumps(value, separators=(',', ':')).encode()


def exercise(driver, preparer, install):
    cache = pathlib.Path(pwd.getpwuid(os.geteuid()).pw_dir) / '.domiro' / 'stencil-cache-v1'
    assert not os.path.lexists(cache), 'Run this test only in a disposable Linux test account with an empty cache'
    with tempfile.TemporaryDirectory(prefix='domiro-bytecode-test-') as temporary:
        root = pathlib.Path(temporary)
        bundle = root / 'bin'
        app = root / 'app'
        bundle.mkdir()
        app.mkdir()
        binary = bundle / driver.name
        shutil.copy2(driver, binary)
        prepare = bundle / preparer.name
        shutil.copy2(preparer, prepare)
        tool = bundle / 'domiro-behavior'
        runtime = bundle / 'libdomiro-behavior-runtime.so'
        for path in (tool, runtime):
            shutil.copy2(install / path.name, path)
        manifest = app / 'app.manifest.json'
        doc = {'format': 'domiro.app/1', 'projectId': 'native-cache-test', 'tools': []}
        manifest.write_bytes(document(doc))

        def run(mode='read', expected='source 2 2 0 0'):
            out = subprocess.run([binary, mode, manifest], capture_output=True, text=True, timeout=12)
            assert out.returncode == 0 and out.stdout.strip() == expected, (out.stdout, out.stderr)

        def warm(expected):
            out = subprocess.run([prepare, manifest], capture_output=True, text=True, timeout=12)
            assert out.returncode == 0, out.stderr
            assert json.loads(out.stdout) == {'format': 'domiro.behavior.cache-prepare/1', 'state': expected}

        def denied():
            out = subprocess.run([prepare, manifest], capture_output=True, text=True, timeout=12)
            assert out.returncode == 1 and 'digest mismatch' in out.stderr, (out.stdout, out.stderr)

        warm('data-only')
        assert not cache.exists()
        code = ('self => (scene, dt) => {const [[x,y,z]] = scene.readPositions([self]);'
                ' scene.writePositions([[self,x+4*dt,y,z]]);}')
        source = document({'format': 'domiro.behavior.input/1', 'releaseId': digest(b'cache-fixture'),
            'scene': {'models': [{'id': 'pet', 'position': [0, 0, 0]}]},
            'behaviors': [{'model': 'pet', 'label': 'move.js', 'source': code, 'refs': []}],
            'fixedStep': {'dt': 0.25, 'steps': 2}})
        (app / 'behavior.source.json').write_bytes(source)
        shutil.copy2(runtime, app / runtime.name)
        doc['behavior'] = {'format': 'domiro.app.behavior/1', 'source': 'behavior.source.json',
                           'sha256': digest(source), 'componentSha256': digest(runtime.read_bytes())}
        manifest.write_bytes(document(doc))
        source_file = app / doc['behavior']['source']
        source_file.write_bytes(source + b' ')
        denied()
        assert not cache.exists()
        source_file.write_bytes(source)
        try:
            run()
            assert not cache.exists()
            warm('compiled')
            warm('hit')
            run(expected='hit 2 2 0 0')
            entry, = cache.glob('*.stencil')
            intact = entry.read_bytes()
            assert (cache / 'secret.key').stat().st_mode & 0o077 == 0
            assert entry.stat().st_mode & 0o077 == 0
            (app / entry.name).write_bytes(intact)
            entry.unlink()
            run()  # package copy never consulted
            entry.write_bytes(intact)
            entry.chmod(0o600)
            tag, payload = intact.split(b'\n', 1)
            forged = json.loads(payload)
            forged['bindings'][0]['bytecodeHex'] = '00'
            forged['bindings'][0]['bytecodeSha256'] = digest(b'\0')
            entry.write_bytes(tag + b'\n' + document(forged))
            run()  # attacker recomputed bytecode SHA, but not a local authenticator
            entry.write_bytes(intact)
            old = tool.with_suffix('.saved')
            tool.rename(old)
            run('read', 'hit 2 2 0 0')  # A verified local stencil needs no installed compiler at Run.
            shutil.copy2(old, tool)
            with tool.open('ab') as output:
                output.write(b'compiler image replacement')
            run('read', 'hit 2 2 0 0')  # Cache hit keyed to the packed component, not the current compiler.
            mismatched = install / 'domiro-behavior-incompatible'
            if mismatched.is_file():
                tool.unlink()
                shutil.copy2(mismatched, tool)
                def fingerprint(binary):
                    return json.loads(subprocess.check_output([binary, '--version'], timeout=5))['buildFingerprint']
                assert fingerprint(tool) != fingerprint(old)
                entry.unlink()
                warm('source')  # even genuine compiler output needs the installed runtime fingerprint
                assert not list(cache.glob('*.stencil'))
                entry.write_bytes(intact)
                entry.chmod(0o600)
            tool.unlink()
            old.rename(tool)
            run(expected='hit 2 2 0 0')
            (cache / 'secret.key').unlink()
            run()  # copied artifact with no account key
            warm('compiled')  # obtains a fresh key from the OS, not the test
            entry.write_bytes(intact)
            run()  # replay from the old key is no longer authenticated
            warm('compiled')
            source_file.write_bytes(source + b' ')
            denied()  # A local cache hit cannot substitute for the verified package source.
            out = subprocess.run([binary, 'read', manifest], capture_output=True, text=True, timeout=12)
            assert out.returncode == 1 and 'digest mismatch' in out.stderr, (out.stdout, out.stderr)
        finally:
            if cache.is_dir():
                shutil.rmtree(cache)


if __name__ == '__main__':
    exercise(*(pathlib.Path(arg) for arg in sys.argv[1:]))
