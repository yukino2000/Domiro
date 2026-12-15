# SPDX-License-Identifier: MIT
"""Verify a data-only shadow receiver's stock Player window on an inactive desktop."""
import ctypes as c
import json
import msvcrt
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import uuid


def main(player, manifest):
    helpers = runpy.run_path(str(Path(__file__).with_name('windows-overlay-routing-smoke.py')))
    startup_type, process_type = helpers['Startup'], helpers['ProcessInfo']
    check, wait = helpers['check'], helpers['wait']
    run = str(uuid.uuid4())
    name, pipe = f'DomiroShadowOnly-{run}', rf'\\.\pipe\domiro-{run}'
    desktop = helpers['create_desktop'](name, None, None, 0, 0x01ff, None)
    check(desktop)
    info = process_type()
    try:
        with tempfile.TemporaryDirectory(prefix='domiro-private-shadow-') as scratch:
            log_path, trace_path = (Path(scratch) / path for path in ('player.log', 'frames.tsv'))
            with log_path.open('wb') as log, open(os.devnull, 'rb') as null:
                for file in (log, null):
                    os.set_inheritable(file.fileno(), True)
                startup = startup_type(cb=c.sizeof(startup_type), desktop='WinSta0\\' + name, flags=0x100,
                                       stdin=msvcrt.get_osfhandle(null.fileno()), stdout=msvcrt.get_osfhandle(log.fileno()),
                                       stderr=msvcrt.get_osfhandle(log.fileno()))
                args = [player, '--manifest', manifest, '--run', run, '--endpoint', pipe]
                cmd = c.create_unicode_buffer(subprocess.list2cmdline(list(map(str, args))))
                env = c.create_unicode_buffer(f'DOMIRO_WIN_PROFILE_FRAMES={trace_path}\0SystemRoot={os.environ["SystemRoot"]}\0\0')
                check(helpers['create_process'](None, cmd, None, None, True, 0x408, env, str(player.parent),
                                                c.byref(startup), c.byref(info)))
                helpers['close_handle'](info.thread)
            try:
                status = wait(lambda: helpers['rpc'](pipe, run, 'runs.status'), 'private Player did not become ready')
                assert status['state'] == 'ready', status
                assert status['renderer']['backend'] == 'vulkan', status
                windows = helpers['owned_windows'](desktop, info.pid)
                scene = windows['Domiro.Player.Scene']
                assert helpers['is_visible'](scene)
                assert helpers['get_window_long'](scene, -20) & 0x80000, 'Player window is not layered'
                assert 'Domiro.Player.Scene' not in helpers['input_desktop_windows'](info.pid), 'private window reached input desktop'
                helpers['rpc'](pipe, run, 'runs.stop')
                assert helpers['wait_process'](info.process, 8000) == 0
                code = c.c_ulong()
                check(helpers['exit_code'](info.process, c.byref(code)))
                trace = trace_path.read_text().splitlines()
                assert code.value == 0 and 'end\tcomplete' in trace and any(line.startswith('frame\tpresent\tgui\t') for line in trace)
                print(json.dumps({'privateDesktop': True, 'inputDesktopUnchanged': True, 'presented': True,
                                  'layered': True, 'renderer': status['renderer']}))
            except Exception:
                print(log_path.read_text(errors='replace'), file=sys.stderr)
                raise
            finally:
                if helpers['wait_process'](info.process, 0) != 0:
                    helpers['terminate'](info.process, 1)
                    helpers['wait_process'](info.process, 3000)
                helpers['close_handle'](info.process)
    finally:
        helpers['close_desktop'](desktop)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit('usage: windows-shadow-receiver-probe.py PLAYER PACKED_MANIFEST')
    main(*(Path(arg).resolve(strict=True) for arg in sys.argv[1:]))
