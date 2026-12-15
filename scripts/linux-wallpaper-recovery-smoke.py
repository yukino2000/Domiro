#!/usr/bin/env python3
"""Test wallpaper loss on an Xvfb spawned by this script; never stop a session WM."""
import argparse
import ctypes as c
import json
import os
import re
import subprocess as sp
import sys
import tempfile
import time
import uuid
from pathlib import Path
from runpy import run_path


qa = run_path(str(Path(__file__).with_name('linux-wallpaper-occlusion-smoke.py')))
command, until, X11 = (qa[key] for key in ('command', 'until', 'X11'))


def fixture(folder):
    pack = qa['fixture'](folder)
    data = json.loads(pack.read_text())
    data['display']['surfaces'][1] = {
        'id': 'peer', 'layer': 'regular', 'viewport': 'blank',
        'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 320, 'height': 200},
    }
    data['tools'] = [row for row in data['tools'] if row['name'] in ('left', 'right')]
    data['presentation']['bindings'] = [row for row in data['presentation']['bindings']
                                        if row['action'] in ('left', 'right')]
    pack.write_text(json.dumps(data))
    return pack


def xid(title):
    query = sp.run(['xwininfo', '-name', 'Domiro - ' + title], capture_output=True, text=True, timeout=3)
    found = re.search(r'Window id: (0x[\da-f]+)', query.stdout)
    return int(found[1], 16) if found and 'IsViewable' in query.stdout else None


def smoke(binary, folder):
    pack = fixture(folder / 'app')
    endpoint = folder / 'cold.sock'
    run = str(uuid.uuid4())
    output = (folder / 'native.log').open('wb')
    children = []

    def start(*argv):
        proc = sp.Popen(argv, stdout=output, stderr=output)
        children.append(proc)
        return proc

    def stop(proc):
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=2)

    def manager():
        proc = start('openbox')
        until(lambda: b'window id #' in command('xprop', '-root', '_NET_SUPPORTING_WM_CHECK'),
              'Openbox did not publish a desktop manager')
        return proc

    def compositor():
        proc = start('xcompmgr')
        time.sleep(.25)
        assert proc.poll() is None, (folder / 'native.log').read_text()
        return proc

    try:
        wm = manager()
        launch = [binary, '--manifest', pack, '--run', run, '--endpoint', endpoint]
        cold = sp.run(launch, capture_output=True, text=True, timeout=5)
        assert cold.returncode and 'active compositing manager' in cold.stderr and not endpoint.exists(), cold
        cm = compositor()
        x = X11()
        try:
            with qa['run_fixture'](binary, pack, False) as (rpc, wall, log):
                width, height = wall['width'], wall['height']
                root = int(re.search(r'Window id: (0x[\da-f]+)', command('xwininfo', '-root').decode())[1], 16)
                peer = until(lambda: xid('peer'), 'regular peer is not mapped')
                until(lambda: xid('foreground'), 'overlay is not mapped')
                wall_id = until(lambda: xid('main'), 'wallpaper is not mapped')

                def state(detached=()):
                    status = rpc('runs.status')
                    assert status['state'] == 'ready' and xid('peer') == peer, status
                    live = {row['id'] for row in status['surfaces']}
                    return set(status.get('detachedSurfaces', [])) == set(detached) and (
                        live == {'peer', 'main', 'foreground'}.difference(detached))

                def footprint():
                    image = x.image(x.dpy, root, 0, height // 2, width, 1, c.c_ulong(-1).value, 2)
                    assert image
                    try:
                        return [i for i in range(width) if (p := x.pixel(image, i, 0) & 0xffffff) & 255 > (p >> 16) + 40]
                    finally:
                        x.destroy_image(image)

                def interrupted(component, lost, restore, animation, expected_side):
                    previous = until(lambda: xid('main'), 'no wallpaper before interrupt')
                    overlay = xid('foreground')
                    affected = ('main', 'foreground') if component == 'compositor' else ('main',)
                    stop(lost)
                    until(lambda: state(affected) and all(xid(name) is None for name in affected),
                          component + ' did not detach affected surfaces')
                    baseline = log.read_text().splitlines().count('domiro-scene-draw peer')
                    rpc('actions.call', {'name': animation, 'arguments': {}})
                    time.sleep(1.35)
                    assert state(affected) and log.read_text().splitlines().count('domiro-scene-draw peer') > baseline + 5
                    replacement = restore()
                    until(state, component + ' did not remount affected surfaces')
                    current = until(lambda: xid('main'), 'no wallpaper after interrupt')
                    assert previous != current and xid('peer') == peer
                    new_overlay = until(lambda: xid('foreground'), 'overlay did not remount')
                    assert (new_overlay != overlay) == ('foreground' in affected)
                    assert x.region(new_overlay) == [], 'no-grant overlay accepts input'
                    assert b'_NET_WM_WINDOW_TYPE_DESKTOP' in command('xprop', '-id', hex(current), '_NET_WM_WINDOW_TYPE')
                    assert x.region(current) == [], 'replacement wallpaper accepts input'
                    pixels = until(lambda: (xs := footprint()) and expected_side(xs) and xs,
                                   'replacement missed final pose reached while detached')
                    print(f'{component}: wallpaper {previous:#x}->{current:#x}, same regular peer {peer:#x}, '
                          f'overlay {overlay:#x}->{new_overlay:#x}, current pixels x={pixels[0]}..{pixels[-1]}, '
                          'same ready RPC', flush=True)
                    return replacement

                cm = interrupted('compositor', cm, compositor, 'right', lambda xs: min(xs) > width // 2)
                wm = interrupted('WM', wm, manager, 'left', lambda xs: max(xs) < width // 2)
                assert wall_id != xid('main')

            # Never put the failed replacement back. The player must exit at
            # the bounded deadline, not leave behind a fake desktop window.
            child = start(*launch)
            until(lambda: endpoint.exists() and xid('main'), 'timeout fixture did not initially attach')
            began = time.monotonic()
            stop(cm)
            assert child.wait(timeout=7) != 0
            elapsed = time.monotonic() - began
            assert 4.75 <= elapsed <= 6.3 and not endpoint.exists(), elapsed
            assert 'wallpaper host recovery timed out' in (folder / 'native.log').read_text()
            print(f'missing compositor: initial launch failed closed; unrecovered mounted Run exited after {elapsed:.2f}s', flush=True)
        finally:
            x.close(x.dpy)
    finally:
        for child in reversed(children):
            stop(child)
        output.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    args = parser.parse_args()
    if os.environ.get('DOMIRO_RECOVERY_XVFB_PID') != str(os.getpid()):
        env = {k: v for k, v in os.environ.items() if k not in ('DISPLAY', 'WAYLAND_DISPLAY', 'XAUTHORITY')}
        env.update(XDG_SESSION_TYPE='x11', GDK_BACKEND='x11', NO_AT_BRIDGE='1', PYTHONDONTWRITEBYTECODE='1')
        sp.run(['xvfb-run', '-a', '-s', '-screen 0 1024x768x24', 'sh', '-c',
                'export DOMIRO_RECOVERY_XVFB_PID=$$; exec "$@"', 'sh', sys.executable, *sys.argv],
               env=env, check=True)
    else:
        with tempfile.TemporaryDirectory(prefix='domiro-recovery-') as path:
            smoke(args.binary.resolve(), Path(path))
