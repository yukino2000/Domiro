#!/usr/bin/env python3
"""Build and run lifecycle releases; native input only on a private Xvfb."""
import argparse
from collections import Counter
import ctypes as c
import hashlib
import json
import math
import os
from pathlib import Path
import pwd
import re
from runpy import run_path
import shutil
import socket
import subprocess as sp
import sys
import tempfile
import time
import uuid


REPO = Path(__file__).resolve().parents[1]
qa = run_path(str(REPO / 'scripts/linux-wallpaper-occlusion-smoke.py'))
command, until, X11 = (qa[key] for key in ('command', 'until', 'X11'))
EMPTY = {'type': 'object', 'properties': {}, 'additionalProperties': False}


def save(path, doc):
    path.write_text(json.dumps(doc), encoding='utf-8')


def author(cli, root, capture):
    sp.run([cli, 'init', root], check=True, stdout=sp.DEVNULL, timeout=15)
    marker = root / 'domiro.project.json'
    project = json.loads(marker.read_text())
    project['application']['id'] = 'gtk.lifetime.capture' if capture else 'gtk.lifetime.script'
    scene_path = root / project['application']['entryScene']
    scene = json.loads(scene_path.read_text())
    first = scene['instances'][0]
    model = first['model']
    scene['instances'] = [{**first, 'id': id_, 'transform': {'translation': [x, 0, 0]}}
                          for id_, x in [('a', -2.4), ('b', 2.4)]]
    save(scene_path, scene)
    project['display'] = {'surfaces': [
        {'id': 'main', 'viewport': 'desktop', 'layer': 'regular', 'extent': {
            'mode': 'fixed', 'unit': 'dip', 'width': 480, 'height': 320},
         'borderless': True, 'resizable': False}]}
    project['camera'] = {'projection': 'orthographic', 'orthoHeight': 7, 'eye': [0, 0, 12]}
    names = ['pulse', 'schedule', 'retire', 'restore', 'hide', 'show']
    project['behaviors'] = {'modules': []}
    shared = 'observer.js'
    (root / shared).write_text('''self => {
    let count = 0, owner;
    return { onEvent(scene, {type}) {
        const [[x,y,z]] = scene.readPositions([self]);
        owner ??= x < 0 ? 'a' : 'b';
        if (type === 'lifetime.schedule') scene.callAction(owner + '-delayed', {});
        else if (type === 'lifetime.pulse') scene.callAction(owner + (++count === 1 ? '-first' : '-next'), {});
        else if (type === 'grip.a.pressed') {
            let blocked = 0;
            try { scene.writePositions([[self, x + 20, y, z]]); } catch (_) { ++blocked; }
            try { scene.callAction('forbidden', {}); } catch (_) { ++blocked; }
            try { scene.callAction('uninstalled-extension', {}); } catch (_) { ++blocked; }
            // Authoring operations are not methods of the runtime scene.
            try { scene.editMesh({op:'mesh.set_weights',rows:[]}); } catch (e) {
                if (e instanceof TypeError) ++blocked;
            }
            if (blocked === 4) scene.callAction('zoom', {});
        } else if (type === 'grip.b.pressed') scene.callAction('b-grip', {});
    } };
}''', encoding='utf-8')
    for id_ in ('a', 'b'):
        replies = [id_ + '-' + suffix for suffix in ('first', 'next', 'delayed')]
        subscriptions = ['lifetime.pulse', 'lifetime.schedule']
        if capture:
            subscriptions += [f'grip.{id_}.{phase}' for phase in ('pressed', 'released', 'cancelled')]
            replies.append('zoom' if id_ == 'a' else 'b-grip')
        names.extend(replies)
        project['behaviors']['modules'].append({'model': id_, 'module': shared, 'refs': [],
            'capabilities': {'events': subscriptions, 'actions': replies, 'positions': 'read'}})
    if capture:
        model_doc = json.loads((root / model).read_text())
        names += ['wide', 'forbidden']
        camera = project.pop('camera')
        camera['target'] = [0, 0, 0]
        camera['up'] = [0, 1, 0]
        project['cameras'] = [dict(camera, id='wide'), dict(camera, id='zoom', orthoHeight=5.8)]
        project['viewports'] = [{'id': 'desktop', 'camera': 'wide'}]
        project['interaction'] = {'grabs': [
            {'instance': id_, 'mesh': model_doc['meshes'][0], 'face': 'front', 'mode': 'static'}
            for id_ in ('a', 'b')]}
    paths = []
    for name in names:
        root_node = {'op': 'emit', 'marker': name}
        if name.endswith('-delayed'):
            root_node = {'op': 'sequence', 'children': [{'op': 'wait', 'durationMs': 1700}, root_node]}
        path = f'{name}.action.json'
        save(root / path, {'format': 'domiro.action/1', 'id': name, 'plan': {
            'lane': 'background' if name.endswith('-delayed') else 'foreground',
            'channels': [], 'root': root_node}})
        paths.append(path)
    project['actions'] = {'sources': paths}
    project['mcp'] = {'tools': [{'name': name, 'action': name, 'description': name, 'inputSchema': EMPTY}
                                for name in names]}
    project['events'] = {'public': [
        {'type': 'lifetime.' + name, 'visibility': 'public', 'scope': 'current-user', 'payloadSchema': EMPTY,
         'payload': {}, 'publisher': {'action': name, 'marker': name}}
        for name in names if name in ('pulse', 'schedule') or name.endswith('-delayed')]}
    project['presentation'] = {'bindings': [
        {'action': verb, 'marker': verb, 'op': 'model.' + op, 'instance': 'a'}
        for verb, op in [('retire', 'unmount'), ('restore', 'mount')]] + [
        {'action': verb, 'marker': verb, 'op': 'surface.' + verb, 'surface': 'main'}
        for verb in ('hide', 'show')]}
    if capture:
        project['events']['public'] += [
            {'type': f'grip.{id_}.{phase}', 'visibility': 'public', 'scope': 'current-user',
             'payloadSchema': EMPTY, 'payload': {}, 'publisher': {'grab': {'instance': id_, 'phase': phase}}}
            for id_ in ('a', 'b') for phase in ('pressed', 'released', 'cancelled')]
        project['presentation']['bindings'] += [
            {'action': name, 'marker': name, 'op': 'camera.activate', 'viewport': 'desktop', 'camera': name}
            for name in ('wide', 'zoom')]
    save(marker, project)


def build_release(cli, source, app):
    sp.run([cli, 'build', '--project', source, '--output', app], check=True, timeout=90, stdout=sp.DEVNULL)
    shutil.rmtree(source)
    return app / 'app.manifest.json'


def exercise(cli, parent, capture):
    source, app = parent / 'source', parent / 'app'
    author(cli, source, capture)
    pack = build_release(cli, source, app)
    def asset_digests():
        return {p.relative_to(app): hashlib.sha256(p.read_bytes()).digest()
                for p in app.rglob('*') if p.is_file() and p.suffix in ('.tri', '.render', '.json')}
    original_assets = asset_digests()
    player = app / 'domiro-player'
    compiled = json.loads(pack.read_text())
    assert compiled['lifecycleModels'][0]['id'] == 'a' and (app / 'libdomiro-behavior-runtime.so').is_file()

    # Corrupt the packed source, not its declared digest. Nothing should mount.
    endpoint = parent / 'denied.sock'
    packaged = app / compiled['behavior']['source']
    intact = packaged.read_bytes()
    try:
        packaged.write_bytes(intact + b'\n')
        denied = sp.run([player, '--manifest', pack, '--run', str(uuid.uuid4()), '--endpoint', endpoint],
                        text=True, capture_output=True, timeout=5)
        assert denied.returncode == 1 and 'release behavior source digest mismatch' in denied.stderr, denied
        assert not endpoint.exists()
    finally:
        packaged.write_bytes(intact)
    try:
        with qa['run_fixture'](player, pack, False) as (rpc, surface, _):
            assert (surface['width'], surface['height']) == (480, 320), surface

            def call(name):
                return rpc('actions.call', {'name': name, 'arguments': {}})['executionId']

            def runlog():
                return rpc('runs.watch', {'after': 0})['events']

            def accepted():
                return Counter(e['name'] for e in runlog() if e['type'] == 'execution.accepted')

            def events():
                return [e['type'] for e in rpc('runs.connect', {'after': 0})['events']]

            info = command('xwininfo', '-name', 'Domiro').decode()
            xid = int(re.search(r'Window id: (0x[\da-f]+)', info)[1], 16)
            x0, y0 = (int(re.search(r'Absolute upper-left ' + axis + r':\s*(-?\d+)', info)[1]) for axis in ('X', 'Y'))
            x11 = X11()
            held = False

            def scan():
                image = x11.image(x11.dpy, xid, 0, 160, 480, 1, c.c_ulong(-1).value, 2)
                assert image
                try:
                    xs = [x for x in range(480) if (x11.pixel(image, x, 0) & 0xffffff) != 0]
                    return tuple(x for x in xs if x < 240), tuple(x for x in xs if x >= 240)
                finally:
                    x11.destroy_image(image)

            def both_visible():
                rows = scan()
                return rows if all(rows) else None

            try:
                before = until(both_visible, 'initial A/B pixels absent')
                call('hide')
                until(lambda: 'IsUnMapped' in command('xwininfo', '-id', hex(xid)).decode(), 'FIFO surface.hide did not run')
                call('show')
                until(lambda: 'IsViewable' in command('xwininfo', '-id', hex(xid)).decode(), 'FIFO surface.show did not run')
                if capture:
                    nx = before[0][len(before[0]) // 2] + x0
                    y = y0 + 160
                    command('xdotool', 'mousemove', str(x0 + 240), str(y), 'click', '1')
                    assert scan() == before and not any(e.startswith('grip.') for e in events())
                    command('xdotool', 'mousemove', str(nx), str(y), 'mousedown', '1')
                    held = True
                    zoomed = until(lambda: rows if (rows := scan())[0]
                                   and len(rows[0]) > len(before[0]) + 5 else None,
                                   'read-only A observer did not reject both forbidden calls and switch camera')
                    command('xdotool', 'mousemove', str(nx + 26), str(y))
                    until(lambda: scan()[0] and scan()[0][0] >= zoomed[0][0] + 20 and scan()[1] == zoomed[1],
                          'same-viewport camera change cancelled or redirected native drag')
                    assert accepted()['zoom'] == 1 and accepted()['forbidden'] == accepted()['b-grip'] == 0
                    assert [e for e in events() if e.startswith('grip.')] == ['grip.a.pressed']
                    command('xdotool', 'mouseup', '1')
                    held = False
                    until(lambda: 'grip.a.released' in events(), 'real Release was not published')
                    # Start a second drag at its currently rendered location and retire while held.
                    row = scan()[0]
                    x = row[len(row) // 2] + x0
                    command('xdotool', 'mousemove', str(x), str(y), 'mousedown', '1')
                    held = True
                    until(lambda: events().count('grip.a.pressed') == 2, 'second native press was not published')
                call('pulse')
                until(lambda: accepted()['b-first'] == accepted()['a-first'] == 1,
                      'initial JS event did not reach all script occurrences')
                call('schedule')

                def pending_delays():
                    pending = {e['name']: e['executionId'] for e in runlog()
                               if e['type'] == 'execution.accepted' and e['name'].endswith('-delayed')}
                    return pending if {'a-delayed', 'b-delayed'} <= pending.keys() else None

                delayed = until(pending_delays, 'JS did not start delayed actions')
                call('retire')
                surviving_b = zoomed[1] if capture else before[1]
                until(lambda: scan() == ((), surviving_b), 'retiring A also changed independent B or left A pixels')
                if capture:
                    until(lambda: 'grip.a.cancelled' in events(), 'retiring held A did not publish Cancel')
                    call('wide')
                    until(lambda: scan() == ((), before[1]), 'camera did not reset after retirement')
                call('pulse')
                until(lambda: accepted()['b-next'] == 1, 'B did not handle pulse while A was absent')
                assert accepted()['a-next'] == 0 and scan() == ((), before[1])
                call('restore')
                until(lambda: scan() == before, 'same-name A did not return at fresh pixels')
                if held:
                    command('xdotool', 'mousemove', str(x + 60), str(y), 'mouseup', '1')
                    held = False
                    time.sleep(.15)
                    assert scan() == before, 'old native held gesture moved the replacement A'
                    command('xdotool', 'mousemove', str(nx), str(y), 'mousedown', '1')
                    held = True
                    until(lambda: accepted()['zoom'] == 3 and scan() == zoomed, 'fresh A did not zoom on press')
                    command('xdotool', 'mousemove', str(nx + 26), str(y))
                    until(lambda: scan()[0] and scan()[0][0] >= zoomed[0][0] + 20, 'fresh gesture did not move replacement A')
                    command('xdotool', 'mouseup', '1')
                    held = False
                call('pulse')
                until(lambda: accepted()['b-next'] == accepted()['a-first'] == 2,
                      'B lost its state or the new A did not start with fresh JS state')
                until(lambda: 'lifetime.b-delayed' in events(), 'independent delayed B action did not finish')
                assert 'lifetime.a-delayed' not in events() and accepted()['a-next'] == 0
                state = rpc('actions.status', {'executionId': delayed['a-delayed']})['state']
                assert state == 'cancelled', state
                if capture:
                    assert [e for e in events() if e.startswith('grip.')] == [
                        'grip.a.pressed', 'grip.a.released', 'grip.a.pressed', 'grip.a.cancelled',
                        'grip.a.pressed', 'grip.a.released']
                    assert accepted()['forbidden'] == accepted()['b-grip'] == 0
                print(('scoped press -> read-only JS zoom -> same held drag; exact release/cancel; ' if capture else '') +
                      'old delayed A command cancelled; B command survives; A JS closure fresh' +
                      f'; pixel A={before[0][0]}..{before[0][-1]}, B={before[1][0]}..{before[1][-1]}', flush=True)
            finally:
                if held:
                    command('xdotool', 'mouseup', '1')
                x11.close(x11.dpy)
    finally:
        assert asset_digests() == original_assets, 'runtime changed a packaged asset'


def exercise_rig(cli, parent):
    source, app = parent / 'source', parent / 'app'
    # Share the platform-independent colored-bone asset author, not its Win32 input driver.
    run_path(str(REPO / 'scripts/windows-torso-hand-smoke.py'))['author'](source)
    path = source / 'domiro.project.json'
    project = json.loads(path.read_text())
    project['display']['surfaces'][0].update(borderless=True, resizable=False)
    project['cameras'].append(dict(project['cameras'][0], id='zoom', orthoHeight=6))
    save(source / 'zoom.action.json', {'format': 'domiro.action/1', 'id': 'zoom', 'plan': {
        'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': 'zoom'}}})
    project['actions']['sources'].append('zoom.action.json')
    project['mcp']['tools'].append({'name': 'zoom', 'action': 'zoom', 'description': 'zoom on grip', 'inputSchema': EMPTY})
    project['presentation']['bindings'].append({'action': 'zoom', 'marker': 'zoom', 'op': 'camera.activate',
                                                 'viewport': 'desktop', 'camera': 'zoom'})
    project['events'] = {'public': [
        {'type': 'hand.' + phase, 'visibility': 'public', 'scope': 'current-user',
         'payloadSchema': EMPTY, 'payload': {}, 'publisher': {'grab': {'instance': 'A', 'phase': phase}}}
        for phase in ('pressed', 'released')]}
    (source / 'observer.js').write_text(
        "self => ({onEvent(scene) { const [[x]] = scene.readPositions([self]); "
        "if (x < 0) scene.callAction('zoom', {}); }})", encoding='utf-8')
    project['behaviors'] = {'modules': [{'model': 'A', 'module': 'observer.js', 'refs': [],
        'capabilities': {'events': ['hand.pressed'], 'actions': ['zoom'], 'positions': 'read'}}]}
    save(path, project)
    pack = build_release(cli, source, app)
    intact = pack.read_bytes()
    output = parent / 'player.log'
    revision = json.loads(pack.read_text())['revision']
    try:
        with output.open('wb') as log, sp.Popen(
            [app / 'domiro-player', '--standalone', pack, '--allow-software-gl'], stdout=log, stderr=log,
        ) as player:
            run_id = None
            try:
                def ready():
                    assert player.poll() is None, output.read_text()
                    return next((r for r in json.loads(command(cli, 'runs', 'list'))['runs']
                                 if r.get('loadedRevision') == revision), None)

                surface_run = until(ready, 'standalone software-GL fixture did not register')
                run_id = surface_run['runId']
                def events():
                    with socket.socket(socket.AF_UNIX) as conn:
                        conn.settimeout(3)
                        conn.connect(f'/tmp/domiro-run-{os.getuid()}/{run_id}.sock')
                        request = {'id': 1, 'runId': run_id, 'method': 'runs.connect', 'params': {'after': 0}}
                        conn.sendall((json.dumps(request) + '\n').encode())
                        with conn.makefile() as stream:
                            return json.loads(stream.readline())['result']['events']

                verify_rig(events, surface_run['surfaces'][0])
            finally:
                try:
                    if run_id and player.poll() is None:
                        command(cli, 'runs', 'stop', '--run', run_id)
                        assert player.wait(timeout=6) == 0, output.read_text()
                finally:
                    if player.poll() is None:
                        player.kill()
    finally:
        assert pack.read_bytes() == intact, 'runtime changed the manifest'


def verify_rig(events, surface):
    width, height = surface['width'], surface['height']
    assert (width, height) == (640, 460), surface
    info = command('xwininfo', '-name', 'Domiro').decode()
    xid = int(re.search(r'Window id: (0x[\da-f]+)', info)[1], 16)
    left, top = (int(re.search(r'Absolute upper-left ' + a + r':\s*(-?\d+)', info)[1]) for a in ('X', 'Y'))
    x11 = X11()
    held = False

    def pixels():
        image = x11.image(x11.dpy, xid, 0, 0, width, height, c.c_ulong(-1).value, 2)
        assert image
        colors = {(True, False, False): 'torso', (False, True, False): 'hand',
                  (False, False, True): 'hair', (True, True, False): 'torso-axis'}
        points = {}
        try:
            for py in range(0, height, 3):
                for px in range(0, width, 3):
                    p = x11.pixel(image, px, py)
                    rgb = p >> 16 & 255, p >> 8 & 255, p & 255
                    if max(rgb) - min(rgb) < 35:
                        continue
                    marker = colors.get(tuple(v > 45 for v in rgb))
                    if marker:
                        sums = points.setdefault(('A' if px < width//2 else 'B', marker), [0, 0, 0])
                        sums[0] += px
                        sums[1] += py
                        sums[2] += 1
        finally:
            x11.destroy_image(image)
        wanted = {(who, part) for who in ('A', 'B') for part in ('torso', 'hand', 'hair', 'torso-axis')}
        actual = {key: (sx/n, sy/n) for key, (sx, sy, n) in points.items() if n >= 5}
        return actual if wanted <= actual.keys() else None

    def move(point):
        command('xdotool', 'mousemove', str(round(left + point[0])), str(round(top + point[1])))

    def diff(a, b):
        return a[0]-b[0], a[1]-b[1]

    try:
        baseline = until(pixels, 'missing articulated rig marker pixels')
        move(baseline['A', 'hand'])
        command('xdotool', 'mousedown', '1')
        held = True
        scale = height / 6
        target = width/2 - 2.18*scale, height/2 - 1.28*scale
        zoomed = until(lambda: m if (m := pixels()) and
                       abs(m['B', 'torso'][0] - (width/2 + 2.1*scale)) < 4 else None,
                       'physical hand press did not trigger JS viewport zoom')
        for t in (.35, .65, 1):
            move(tuple(a + (b-a)*t for a, b in zip(zoomed['A', 'hand'], target)))
            time.sleep(.07)
        gripped = until(lambda: m if (m := pixels()) and math.dist(m['A', 'hand'], target) < 5 and
                        m['A', 'torso'][1] > target[1]+43 else None,
                        'held hand did not follow new camera while torso hangs')
        hand, torso = gripped['A', 'hand'], gripped['A', 'torso']
        axis = diff(gripped['A', 'torso-axis'], torso)
        scalp = tuple(p-d*.48*scale/math.hypot(*axis) for p,d in zip(torso, axis))
        span = math.dist(hand, torso)/scale
        hair = math.dist(gripped['A', 'hair'], scalp)/scale
        assert abs(span-1.2) < .06 and abs(hair-.6) < .08, (span, hair)
        assert abs(gripped['B', 'torso'][0]-zoomed['B', 'torso'][0]) < 3
        assert math.dist(diff(gripped['B', 'hand'], gripped['B', 'torso']), (1.2*scale, 0)) < 4
        command('xdotool', 'mouseup', '1')
        held = False
        middle = until(lambda: m if (m := pixels()) and hand[1]+12 < m['A', 'hand'][1] < hand[1]+65 else None,
                       'release skipped the intermediate blended pose')
        returned = until(lambda: m if (m := pixels()) and
                         math.dist(diff(m['B', 'hand'], m['A', 'hand']), (4.2*scale, 0)) < 4 else None,
                         'released rig did not return to current peer graph pose')
        edges = [e['type'] for e in events()]
        assert edges == ['hand.pressed', 'hand.released'], edges
        print(f'rig hand/JS zoom: held={hand}, blend={middle["A", "hand"]}, live={returned["A", "hand"]}; '
              f'rigid span={span:.3f}, hair reach={hair:.3f}; B independent', flush=True)
    finally:
        if held:
            command('xdotool', 'mouseup', '1')
        x11.close(x11.dpy)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cli', type=Path)
    parser.add_argument('--isolated-account', action='store_true', required=True)
    args = parser.parse_args()
    if not Path('/.dockerenv').is_file() or os.getuid() == 0 or pwd.getpwuid(os.getuid()).pw_name != 'domiroframeqa':
        raise SystemExit('requires disposable Docker account domiroframeqa (nonroot)')
    if os.environ.get('DOMIRO_LIFETIME_XVFB') != str(os.getpid()):
        env = {k: v for k, v in os.environ.items() if k not in ('DISPLAY', 'WAYLAND_DISPLAY', 'XAUTHORITY')}
        env.update(XDG_SESSION_TYPE='x11', GDK_BACKEND='x11', NO_AT_BRIDGE='1', PYTHONDONTWRITEBYTECODE='1')
        sp.run(['xvfb-run', '-a', '-s', '-screen 0 1024x768x24', 'sh', '-c',
                'export DOMIRO_LIFETIME_XVFB=$$; exec "$@"', 'sh', sys.executable, *sys.argv],
               env=env, check=True)
    else:
        for capture in (False, True):
            with tempfile.TemporaryDirectory(prefix='domiro-lifetime-') as directory:
                exercise(args.cli.resolve(), Path(directory), capture)
        with tempfile.TemporaryDirectory(prefix='domiro-rig-grip-') as directory:
            exercise_rig(args.cli.resolve(), Path(directory))
