#!/usr/bin/env python3
"""Build a data-only app; stop it normally, then kill only this test's private Sway.

Run as an isolated, ordinary Linux user with a matching CLI/native bundle, Sway
and a usable GPU. --software-vulkan uses Player's explicit standalone software
option instead of the generated launch.sh; the lifecycle assertions are the same.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time
import uuid


DIAGNOSTIC = 'Wayland display connection lost; cannot continue'


def run(*argv, env, check=True):
    return sp.run(argv, env=env, text=True, capture_output=True, check=check, timeout=20)


def until(probe, why):
    end = time.monotonic() + 18
    while time.monotonic() < end:
        if value := probe():
            return value
        time.sleep(.08)
    raise AssertionError(why)


def stop(child):
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=5)
        except sp.TimeoutExpired:
            child.kill()
            child.wait(timeout=5)


def exercise(cli, root, software):
    source, app, xdg = (root / name for name in ('source', 'app', 'xdg'))
    xdg.mkdir(mode=0o700)
    config = root / 'sway.conf'
    config.write_text('xwayland disable\noutput HEADLESS-1 mode --custom 1024x768 scale 1\n')
    env = os.environ.copy()
    for key in ('DISPLAY', 'XAUTHORITY', 'SWAYSOCK', 'WAYLAND_DISPLAY', 'WAYLAND_SOCKET',
                'GDK_SCALE', 'GDK_DPI_SCALE', 'DBUS_SESSION_BUS_ADDRESS', 'SESSION_MANAGER'):
        env.pop(key, None)
    env.update(XDG_RUNTIME_DIR=str(xdg), XDG_SESSION_TYPE='wayland', GDK_BACKEND='wayland',
               WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1', WLR_RENDERER='pixman',
               WLR_LIBINPUT_NO_DEVICES='1', NO_AT_BRIDGE='1')
    project_id = 'domiro.wayland-loss-' + uuid.uuid4().hex
    run(cli, 'init', source, env=env)
    settings = source / 'domiro.project.json'
    project = json.loads(settings.read_bytes())
    project['application']['id'] = project_id
    project['display'] = {'surfaces': [{'id': 'main', 'viewport': 'desktop', 'layer': 'wallpaper',
                                       'extent': {'mode': 'monitor'}}]}
    settings.write_text(json.dumps(project))
    run(cli, 'build', '--project', source, '--output', app, env=env)
    argv = ([app/'domiro-player', '--standalone', app/'app.manifest.json', '--gpu-backend', 'vulkan', '--allow-software-vulkan']
            if software else [app/'launch.sh'])
    registry = Path('/tmp') / f'domiro-run-{os.getuid()}'
    sway_log = root / 'sway.log'
    with sway_log.open('wb') as log, sp.Popen(['sway', '-c', config], env=env, stdout=log, stderr=log) as compositor:
        try:
            def compositor_ready():
                assert compositor.poll() is None, sway_log.read_text()
                ipc = [path for path in xdg.glob('sway-ipc.*.sock') if path.is_socket()]
                sockets = [path for path in xdg.glob('wayland-*') if path.is_socket()]
                return (ipc[0], sockets[0]) if len(ipc) == len(sockets) == 1 else None

            ipc, socket = until(compositor_ready, 'private Sway did not create its sockets')
            env.update(SWAYSOCK=str(ipc), WAYLAND_DISPLAY=socket.name)

            def sway(*args):
                return json.loads(run('swaymsg', '-s', ipc, *args, env=env).stdout)

            outputs = [o['name'] for o in sway('-t', 'get_outputs') if o['active']]
            assert outputs == ['HEADLESS-1'], outputs

            def registered():
                for p in registry.glob('*.json'):
                    try:
                        item = json.loads(p.read_bytes())
                        if item.get('projectId') == project_id and p.stem == str(uuid.UUID(item['runId'])):
                            return p.stem
                    except (OSError, ValueError, TypeError, KeyError, AttributeError):
                        pass
                return None

            def status(rid):
                r = run(cli, 'runs', 'status', '--run', rid, env=env, check=False)
                return json.loads(r.stdout) if r.returncode == 0 else None

            def scenario(disconnect):
                player_log = root / ('loss.log' if disconnect else 'stop.log')
                with player_log.open('wb') as err, sp.Popen(argv, env=env, stderr=err, stdout=sp.DEVNULL) as player:
                    rid = None
                    try:
                        def ready():
                            assert player.poll() is None, player_log.read_text()
                            rid = registered()
                            if rid and (reply := status(rid)) and reply['state'] == 'ready':
                                return reply

                        initial = until(ready, 'Player did not start a ready Run')
                        rid = initial['runId']
                        surface, = initial['surfaces']
                        assert initial['kind'] == 'desktop' and surface['layer'] == 'wallpaper', initial
                        assert (surface['width'], surface['height']) == (1024, 768), initial
                        if disconnect:
                            # Change the output configuration, not the display socket:
                            # the same Run must acknowledge the new buffer extent.
                            changed = sway('output HEADLESS-1 mode --custom 800x600')
                            assert changed and all(x['success'] for x in changed), changed
                            def resized():
                                assert player.poll() is None, player_log.read_text()
                                reply = status(rid)
                                return reply and reply['runId'] == rid and any(
                                    s['id'] == 'main' and (s['width'], s['height']) == (800, 600) for s in reply['surfaces'])
                            until(resized, 'wallpaper did not resize on the same Run')
                            print(f'output mode change: same Run {rid}, wallpaper 800x600', flush=True)
                            # Terminate the known child that owns this scratch Wayland socket.
                            stop(compositor)
                        else:
                            run(cli, 'runs', 'stop', '--run', rid, env=env)
                        code = player.wait(timeout=12)
                        diagnostic = player_log.read_text()
                        if disconnect:
                            assert code > 0 and DIAGNOSTIC in diagnostic, (code, diagnostic)
                        else:
                            assert code == 0 and DIAGNOSTIC not in diagnostic, (code, diagnostic)
                        result = run(cli, 'runs', 'status', '--run', rid, env=env, check=False)
                        assert result.returncode != 0 and not result.stdout.strip(), result
                        listed = json.loads(run(cli, 'runs', 'list', env=env).stdout)
                        assert not any(r['runId'] == rid for r in listed['runs']), listed
                        print(f'{"display disconnect" if disconnect else "ordinary stop"}: exit {code}, not live', flush=True)
                        if disconnect:
                            print(next(line for line in diagnostic.splitlines() if DIAGNOSTIC in line), flush=True)
                    finally:
                        stop(player)
                        # GDK may _exit() before standalone registration destructs.
                        # Remove only this unique fixture's orphan, never other Run records.
                        for id_ in {rid, registered()} - {None}:
                            (registry / (id_ + '.json')).unlink(missing_ok=True)
                            (registry / (id_ + '.sock')).unlink(missing_ok=True)

            scenario(False)
            scenario(True)
        finally:
            stop(compositor)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cli', type=Path)
    parser.add_argument('--isolated', action='store_true', required=True)
    parser.add_argument('--software-vulkan', action='store_true')
    args = parser.parse_args()
    if sys.platform != 'linux' or os.getuid() == 0:
        parser.error('requires an isolated non-root Linux user and a private headless Sway')
    with tempfile.TemporaryDirectory(prefix='domiro-wl-loss-') as directory:
        exercise(args.cli.resolve(strict=True), Path(directory), args.software_vulkan)


if __name__ == '__main__':
    main()
