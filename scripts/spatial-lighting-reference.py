# SPDX-License-Identifier: MIT
"""Run the Godot Mobile Vulkan conformance fixture on a never-switched Win32 desktop."""
import argparse
import ctypes as c
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import uuid


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('godot', type=Path, help='Godot 4.8 RC win64 executable')
    parser.add_argument('output', type=Path, help='new JSON output path')
    parser.add_argument('--fixtures', type=Path, help='private fixture directory containing reference.gd')
    args = parser.parse_args()
    if os.name != 'nt' or not args.godot.is_file() or args.output.exists():
        parser.error('requires Windows, a Godot executable, and a new output path')
    scripts = Path(__file__).resolve().parent
    spec = importlib.util.spec_from_file_location('private_win', scripts / 'windows-overlay-routing-smoke.py')
    win = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(win)
    with tempfile.TemporaryDirectory(prefix='domiro-godot-light-oracle-') as folder:
        root = Path(folder)
        fixture_dir = args.fixtures or scripts / 'spatial-lighting-fixtures'
        for fixture in fixture_dir.iterdir():
            if fixture.is_file():
                shutil.copyfile(fixture, root / fixture.name)
        (root / 'project.godot').write_text('''config_version=5

[application]
config/name="Domiro spatial reference"

[display]
window/size/viewport_width=96
window/size/viewport_height=96

[rendering]
renderer/rendering_method="mobile"
lights_and_shadows/use_physical_light_units=false
''', encoding='utf-8')
        log = root / 'godot.log'
        cmd = [str(args.godot.resolve()), '--path', folder, '--script', 'reference.gd',
               '--display-driver', 'windows', '--rendering-method', 'mobile', '--rendering-driver', 'vulkan',
               '--audio-driver', 'Dummy', '--disable-crash-handler', '--log-file', str(log)]
        name = 'DomiroGodotLight-' + uuid.uuid4().hex
        desktop = win.create_desktop(name, None, None, 0, 0x01ff, None)
        win.check(desktop)
        process = win.ProcessInfo()
        startup = win.Startup(cb=c.sizeof(win.Startup), desktop='WinSta0\\' + name)
        profile = root / 'profile'
        profile.mkdir()
        child_env = dict(os.environ, APPDATA=str(profile), LOCALAPPDATA=str(profile))
        env = c.create_unicode_buffer('\0'.join(f'{k}={v}' for k, v in sorted(child_env.items(), key=lambda item: item[0].upper())) + '\0\0')
        try:
            win.check(win.create_process(None, c.create_unicode_buffer(subprocess.list2cmdline(cmd)), None, None,
                                         False, 0x400 | 0x08000000, c.cast(env, c.c_void_p), folder,
                                         c.byref(startup), c.byref(process)))
            result = win.wait_process(process.process, 90_000)
            if result != 0:
                win.terminate(process.process, 1)
                win.wait_process(process.process, 5_000)
                raise RuntimeError(f'Godot process timed out or wait failed: {result}')
            code = win.w.DWORD()
            win.check(win.exit_code(process.process, c.byref(code)))
            output = root / 'reference.json'
            if code.value or not output.is_file():
                raise RuntimeError(f'Godot reference failed ({code.value}):\n{log.read_text(encoding="utf-8",errors="replace") if log.exists() else "no log"}')
            if log.exists():
                print(log.read_text(encoding='utf-8', errors='replace').strip())
            with args.output.open('xb') as stream:
                stream.write(output.read_bytes())
        finally:
            if process.thread:
                win.close_handle(process.thread)
            if process.process:
                win.close_handle(process.process)
            win.close_desktop(desktop)


if __name__ == '__main__':
    main()
