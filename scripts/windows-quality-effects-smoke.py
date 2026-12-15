# SPDX-License-Identifier: MIT
"""Run real Windows CLI builds, packaged Player frames and unswitched Win32 Runs.

python scripts/windows-quality-effects-smoke.py <matched-bin> <fresh-output> [--only fixture|whale]
Optional --whale-probe adds deterministic animated beauty frames, not public Player evidence.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import importlib.util
import json
import msvcrt
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import time
import uuid
from PIL import Image, ImageChops, ImageDraw

sys.dont_write_bytecode = True
SCRIPTS = Path(__file__).resolve().parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fixture = load('effects_fixture', 'windows-quality-effects-fixture.py')
whale = load('whale_quality', 'windows-whale-quality/smoke.py')
win = whale.win


def store(path, data):
    path.write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')


def command(log, *args, timeout=75):
    line = subprocess.list2cmdline([str(a) for a in args])
    with log.open('a', encoding='utf-8') as stream:
        stream.write('> ' + line + '\n')
        result = subprocess.run(args, capture_output=True, encoding='utf-8', errors='replace', timeout=timeout)
        stream.write(result.stdout + result.stderr + f'Exit: {result.returncode}\n')
    if result.returncode:
        raise RuntimeError(f'{line}\n{result.stdout}{result.stderr}')
    return result.stdout


def package(bin_dir, source, folder, expected, profile=None):
    folder.mkdir()
    log = folder / 'commands.log'
    cli = bin_dir / 'domiro.exe'
    opts = ('--profile', profile) if profile else ()
    (folder / 'effective.json').write_text(command(log, cli, 'config', 'effective', '--project', source, *opts), encoding='utf-8')
    app = folder / 'app'
    command(log, cli, 'build', '--project', source, '--output', app, *opts)
    manifest = app / 'app.manifest.json'
    player = app / 'domiro-player.exe'
    data = json.loads(manifest.read_text(encoding='utf-8'))
    assert data['renderQuality'] == expected, data['renderQuality']
    assert whale.sha(player) == whale.sha(bin_dir / player.name), 'build copied a different Player'
    capabilities = json.loads(command(log, player, '--check-manifest', manifest))
    assert capabilities['qualityEffects'] == 1
    return manifest, {'revision': data['revision'], 'manifestSha256': whale.sha(manifest),
                      'playerSha256': whale.sha(player), 'settings': data['renderQuality'],
                      'capabilities': capabilities}


def draw(manifest, folder, stem='frame'):
    path = folder / f'{stem}.tga'
    command(folder / 'commands.log', manifest.parent / 'domiro-player.exe', '--render-manifest', manifest,
            '--backend', 'gpu', '--output', path, timeout=90)
    with Image.open(path) as source:
        assert source.mode == 'RGBA', source.mode
        frame = source.copy()
    frame.save(folder / f'{stem}.png')
    return frame


def desktop_name():
    desktop = win.open_input_desktop(0, False, 1)
    win.check(desktop)
    try:
        text = c.create_unicode_buffer(256)
        win.check(win.get_desktop_name(desktop, 2, text, c.sizeof(text), None))
        return text.value
    finally:
        win.close_desktop(desktop)


def trace_summary(path, fps, before_stop):
    rows = [line.split('\t') for line in path.read_text(encoding='ascii').splitlines()]
    assert rows[0][0] == 'meta' and int(rows[0][1]) == fps, rows[:2]
    freq = int(rows[0][2])
    submits = [[int(v) for v in row[1:]] for row in rows if row[0] == 'submit']
    assert all(row[0] == 0 and row[4] <= row[5] <= row[6] <= row[1] for row in submits)
    visible = [row for row in submits if row[2] == 1]
    paced = [row for row in visible if row[3] != 0]
    assert submits, 'no owned HWND upload, including startup'
    assert sum(row[0] == 'start' for row in rows) == sum(row[0] == 'stop' for row in rows)
    ticks = {int(row[1]): [int(value) for value in row[2:]] for row in rows if row[0] == 'tick'}
    assert all(row[3] in ticks for row in paced), 'visible paced upload without corresponding tick'
    slots, rephased = [], 0
    for a, b in zip(paced, paced[1:]):
        elapsed = (b[3] - a[3]) * fps / freq
        assert elapsed >= .999, (a, b)
        if abs(elapsed - round(elapsed)) < .001:
            slots.append(round(elapsed))
        else:
            # After work misses a slot the final pacer can rephase instead of
            # aligning with the old lattice, but not catch up in a burst.
            wake, done, _, skipped_after = ticks[a[3]]
            assert skipped_after > 0 and b[3] >= max(done, wake + (freq + fps - 1) // fps), (a, b, ticks[a[3]])
            rephased += 1
    return {'targetFps': fps, 'totalSceneSubmits': len(submits), 'visibleSceneSubmits': len(visible),
            'visiblePacedSubmits': len(paced), 'slotAdvances': sorted(set(slots)), 'rephasedTransitions': rephased,
            'medianPacedSubmitMs': round(statistics.median((b[1] - a[1]) * 1000 / freq
                                                         for a, b in zip(paced, paced[1:])), 3) if len(paced) > 1 else None,
            'submitsAfterStopRequest': sum(row[1] > before_stop for row in submits),
            'lastSceneSubmitBeforeStopRequestMs': round(
                (before_stop - max(row[1] for row in submits if row[1] <= before_stop)) * 1000 / freq, 3)}


def live(manifest, folder, fps, observe_seconds):
    # Public `run --desktop` strips diagnostics env. Directly spawn the exact
    # CLI-exported Player on a never-switched Win32 desktop in managed Run mode.
    # Only this child receives the trace path; no input or foreground operations.
    player = manifest.parent / 'domiro-player.exe'
    name, run = 'DomiroEffects-' + uuid.uuid4().hex, str(uuid.uuid4())
    pipe = rf'\\.\pipe\domiro-{run}'
    trace = folder / 'win-frame.tsv'
    args = [str(player), '--manifest', str(manifest), '--run', run, '--endpoint', pipe]
    line = subprocess.list2cmdline(args)
    with (folder / 'commands.log').open('a', encoding='utf-8') as stream:
        stream.write(f'Private desktop={name}; child-only DOMIRO_WIN_FRAME_TRACE={trace}\n> {line}\n')
    block = c.create_unicode_buffer(f'DOMIRO_WIN_FRAME_TRACE={trace}\0SystemRoot={os.environ["SystemRoot"]}\0\0')
    command_line = c.create_unicode_buffer(line)
    original = desktop_name()
    desktop = win.create_desktop(name, None, None, 0, 0x01ff, None)
    win.check(desktop)
    proc = win.ProcessInfo()
    peek = win.bind(win.k, 'PeekNamedPipe', w.BOOL, w.HANDLE, c.c_void_p, w.DWORD,
                    c.POINTER(w.DWORD), c.POINTER(w.DWORD), c.POINTER(w.DWORD))
    style = win.bind(win.u, 'GetWindowLongPtrW', c.c_ssize_t, w.HWND, c.c_int)
    is_window = win.bind(win.u, 'IsWindow', w.BOOL, w.HWND)
    try:
        with open(os.devnull, 'rb') as stdin, (folder / 'player.log').open('wb') as log:
            handles = [msvcrt.get_osfhandle(f.fileno()) for f in (stdin, log)]
            for handle in handles:
                os.set_handle_inheritable(handle, True)
            startup = win.Startup(cb=c.sizeof(win.Startup), desktop='WinSta0\\' + name, flags=0x100,
                                  stdin=handles[0], stdout=handles[1], stderr=handles[1])
            try:
                win.check(win.create_process(str(player), command_line, None, None, True, 0x400, c.byref(block),
                                             str(player.parent), c.byref(startup), c.byref(proc)))
            finally:
                for handle in handles:
                    os.set_handle_inheritable(handle, False)
        win.close_handle(proc.thread)

        def rpc(method, params=None):
            if win.wait_process(proc.process, 0) != 0x102:
                raise RuntimeError(f'Player exited: {(folder / "player.log").read_text(errors="replace")}')
            try:
                stream = open(pipe, 'r+b', buffering=0)
            except OSError as error:
                if method == 'runs.status' and (isinstance(error, FileNotFoundError) or error.winerror == 231):
                    return None
                raise
            with stream:
                stream.write(json.dumps({'id': 1, 'runId': run, 'method': method, 'params': params or {}}).encode() + b'\n')
                avail, reply, deadline = w.DWORD(), bytearray(), time.monotonic() + 8
                while time.monotonic() < deadline:
                    win.check(peek(msvcrt.get_osfhandle(stream.fileno()), None, 0, None, c.byref(avail), None))
                    if avail.value:
                        assert len(reply) + avail.value <= 65536
                        reply.extend(stream.read(avail.value))
                        if b'\n' in reply:
                            data = json.loads(reply)
                            assert 'result' in data, data
                            return data['result']
                    time.sleep(.01)
                raise TimeoutError(method)

        ready = win.wait(lambda: rpc('runs.status'), 'private desktop Player not ready')
        manifest_data = json.loads(manifest.read_text(encoding='utf-8'))
        assert ready['state'] == 'ready' and ready['kind'] == 'desktop' and ready['runId'] == run
        assert ready['loadedRevision'] == manifest_data['revision'], ready
        hwnds = win.owned_windows(desktop, proc.pid)
        scene = hwnds['Domiro.Player.Scene']
        assert win.is_visible(scene)
        flags = style(scene, -20)
        assert all(flags & flag for flag in (whale.LAYERED, whale.NOACTIVATE, whale.TRANSPARENT)), hex(flags)
        assert desktop_name() == original and original != name
        time.sleep(observe_seconds)
        assert rpc('runs.status')['state'] == 'ready'
        query_counter = win.bind(win.k, 'QueryPerformanceCounter', w.BOOL, c.POINTER(c.c_longlong))
        before_stop = c.c_longlong()
        win.check(query_counter(c.byref(before_stop)))
        assert rpc('runs.stop')['state'] == 'stopping'
        win.check(win.wait_process(proc.process, 10000) == 0)
        code = w.DWORD()
        win.check(win.exit_code(proc.process, c.byref(code)))
        assert code.value == 0 and not is_window(scene), code.value
        assert desktop_name() == original
        return {'runId': run, 'pid': proc.pid, 'sceneClass': 'Domiro.Player.Scene', 'sceneStyle': hex(flags),
                'ownedWindowClasses': sorted(hwnds), 'exitCode': code.value, 'surfaces': ready['surfaces'],
                'loadedRevision': ready['loadedRevision'], 'inputDesktopUnchanged': True,
                'pacing': trace_summary(trace, fps, before_stop.value)}
    finally:
        if proc.process:
            if win.wait_process(proc.process, 0) == 0x102:
                win.terminate(proc.process, 1)
                win.wait_process(proc.process, 3000)
            win.close_handle(proc.process)
        win.close_desktop(desktop)


def comparison(path, columns, rows):
    width, height = rows[0][1][0].size
    sheet = Image.new('RGB', (width * len(columns), (height + 28) * len(rows) * 2), (16, 16, 16))
    pen = ImageDraw.Draw(sheet)
    for row, (label, frames) in enumerate(rows):
        for bg_index, (bg, color) in enumerate(whale.COLORS.items()):
            y = (row * 2 + bg_index) * (height + 28)
            for col, (name, frame) in enumerate(zip(columns, frames)):
                x = col * width
                pen.text((x + 8, y + 7), f'{label} / {name} / {bg}', fill='white')
                sheet.paste(whale.composite(frame, color), (x, y + 28))
    sheet.save(path)


def pixel_point(x, y):
    scale = fixture.HEIGHT / fixture.ORTHO
    return round(fixture.SIZE / 2 + x * scale), round(fixture.HEIGHT / 2 - y * scale)


def brightness(pixel):
    return sum(pixel[:3]) / 3


def receiver_shadow(on, off):
    x0, y0 = pixel_point(-2.48, -.56)
    x1, y1 = pixel_point(2.48, -1.38)
    pairs = [(x, brightness(off.getpixel((x, y))) - brightness(on.getpixel((x, y))))
             for y in range(y0, y1) for x in range(x0, x1)]
    selected = [(x, delta) for x, delta in pairs if delta > 24]
    assert len(selected) > 200, (len(selected), max(p[1] for p in pairs))
    return {'darkenedPixels': len(selected), 'meanDelta': round(statistics.mean(d for _, d in selected), 2),
            'centroidX': round(statistics.mean(x for x, _ in selected), 2)}


def lantern_checks(frames):
    def px(name, x, y):
        return frames[name].getpixel(pixel_point(x, y))

    full = frames['full']
    assert full.size == (fixture.SIZE, fixture.HEIGHT)
    holes = {'open': px('full', -.80, .69), 'openMaskDisabled': px('no-mask', -.80, .69),
             'backed': px('full', -.8, .01), 'backedMaskDisabled': px('no-mask', -.8, .01),
             'body': px('full', -1.20, .69), 'clear': px('full', 2.4, 1.45)}
    assert holes['open'][3] == holes['clear'][3] == 0 and holes['openMaskDisabled'][3] == holes['body'][3] == 255, holes
    assert holes['backed'][3] == holes['backedMaskDisabled'][3] == 255 and holes['backed'] != holes['backedMaskDisabled'], holes
    seam, no_ink, panel, panel_no_ink = (px('full', 0, -1.16), px('no-ink', 0, -1.16),
                                       px('full', .22, -1.16), px('no-ink', .22, -1.16))
    assert seam[3] == no_ink[3] == 255 and brightness(no_ink) - brightness(seam) > 40, (seam, no_ink)
    assert panel == panel_no_ink and px('full', .0, -.65)[3] == 255, (panel, panel_no_ink)

    shadows = {'left': receiver_shadow(full, frames['no-shadow']),
               'right': receiver_shadow(frames['right'], frames['right-no-shadow'])}
    # The upper aperture projects down-left onto the opaque receiver; this
    # pixel is beyond the caster geometry itself, not merely seen through it.
    projected = {name: px(name, -1.63, -.16) for name in ('full', 'no-mask', 'no-shadow')}
    assert all(color[3] == 255 for color in projected.values()), projected
    assert abs(brightness(projected['full']) - brightness(projected['no-shadow'])) < 4, projected
    assert brightness(projected['full']) - brightness(projected['no-mask']) > 45, projected
    assert shadows['right']['centroidX'] - shadows['left']['centroidX'] > 85, shadows
    alpha = full.getchannel('A')
    assert alpha.tobytes() == frames['standard'].getchannel('A').tobytes(), 'AgX changed alpha'
    tone = {'agx': px('full', -1.20, .69), 'standard': px('standard', -1.20, .69)}
    assert max(abs(a - b) for a, b in zip(tone['agx'][:3], tone['standard'][:3])) >= 15, tone
    taps = {name: sum(frames[name].getchannel('A').histogram()[1:255]) for name in ('full', 'no-taa', 'single-sample')}
    assert taps['full'] > 0 and taps['no-taa'] > taps['single-sample'], taps
    d = ImageChops.difference(alpha, frames['no-taa'].getchannel('A'))
    assert d.getbbox() is not None, 'temporal export did not change any coverage'
    assert frames['full'].tobytes() == frames['repeat'].tobytes(), 'stationary export is not repeatable'
    return {'holesRgba': holes, 'seamRgba': {'withInk': seam, 'withoutInk': no_ink, 'adjacentUnchanged': panel},
            'receiverShadow': shadows, 'projectedHoleRgba': projected, 'toneRgba': tone, 'agxAlphaUnchanged': True,
            'fractionalAlphaPixels': taps, 'taaAlphaChangedPixels': sum(d.histogram()[1:]), 'repeatExportIdentical': True}


def sequence_checks(probe, manifests, root):
    phases = (0, 8, 9, 64, 96)
    report, frames = {}, {}
    for name in ('full', 'no-shadow'):
        folder = root / name
        command(folder / 'commands.log', probe, manifests[name], folder, timeout=120)
        report[name] = json.loads((folder / 'sequence.json').read_text(encoding='utf-8'))
        frames[name] = {}
        for i in phases:
            with Image.open(folder / f'sway-{i}.tga') as image:
                frames[name][i] = image.copy()
    assert report['full']['device'] == report['no-shadow']['device']
    poses = {p['index']: p for p in report['full']['poses']}
    full, off = frames['full'], frames['no-shadow']
    assert not poses[0]['settled'] and poses[8]['settled'] and not poses[64]['settled'] and poses[96]['settled'], poses
    def alpha_delta(a, b):
        diff = ImageChops.difference(full[a].getchannel('A'), full[b].getchannel('A'))
        bins = diff.histogram()
        return {'changedPixels': sum(bins[1:]), 'totalByteDelta': sum(i * n for i, n in enumerate(bins)),
                'maxByteDelta': diff.getextrema()[1]}

    settling, forced = alpha_delta(0, 8), alpha_delta(8, 9)
    assert settling['totalByteDelta'] > 0 and forced['totalByteDelta'] < settling['totalByteDelta'] / 2, (settling, forced)
    shadows = {i: receiver_shadow(full[i], off[i]) for i in (8, 64, 96)}
    centroids = [shadow['centroidX'] for shadow in shadows.values()]
    assert centroids[2] - centroids[1] > 25 and centroids[1] - centroids[0] > 25, shadows
    comparison(root / 'probe-shadow-motion.png', ('combined', 'shadows disabled'),
               [(f'clip {poses[i]["seconds"]:.3f} s', [full[i], off[i]]) for i in shadows])
    return {'scope': 'deterministic fixed-clock diagnostics against the exact released pose/resource data',
            'probeSha256': whale.sha(probe), 'renderer': report, 'receiverShadowByFrame': shadows,
            'settlingAlphaDelta': settling, 'forcedRedrawAfterSettleAlphaDelta': forced}


def lantern_suite(bin_dir, root, effects_probe):
    root.mkdir()
    reports, manifests, frames = {}, {}, {}
    for name, overrides in fixture.VARIANTS.items():
        source = root / f'authored-{name}'
        folder = root / name
        fixture.author(source, name)
        manifest, reports[name] = package(bin_dir, source, folder, {'textureFilter': 'nearest'} | fixture.FULL | overrides)
        assert reports[name]['capabilities']['materialMask'] == 1
        shutil.rmtree(source)
        assert not source.exists()
        manifests[name] = manifest
        if not name.startswith('static'):
            frames[name] = draw(manifest, folder)
    frames['repeat'] = draw(manifests['full'], root / 'full', 'repeat')
    comparison(root / 'comparison.png', ['full', 'no mask', 'no ink', 'no shadow', 'standard', 'no TAA'],
               [('lantern', [frames[k] for k in ('full', 'no-mask', 'no-ink', 'no-shadow', 'standard', 'no-taa')])])
    comparison(root / 'shadow-motion.png', ['left', 'left (no shadows)', 'right', 'right (no shadows)'],
               [('same clip endpoints', [frames[k] for k in ('full', 'no-shadow', 'right', 'right-no-shadow')])])
    visual = lantern_checks(frames)
    store(root / 'visual.json', visual)
    for name in ('full', 'static', 'static-no-taa'):
        report = live(manifests[name], root / name, 120, 3.6 if name == 'full' else 1.6)
        store(root / name / 'live.json', report)
        reports[name]['live'] = report
    a, b, moving = (reports[name]['live']['pacing'] for name in ('static', 'static-no-taa', 'full'))
    assert 2 <= a['visiblePacedSubmits'] <= 16 and b['visiblePacedSubmits'] == 0, (a, b)
    assert a['lastSceneSubmitBeforeStopRequestMs'] > 450 and moving['visiblePacedSubmits'] > a['visiblePacedSubmits'], (a, moving)
    if effects_probe:
        reports['full']['sequence'] = sequence_checks(effects_probe, manifests, root)
    return {'scope': {'motionA/B': 'packaged public exports of independent clip endpoint authoring; live cadence is separate',
                      'convergence': 'public deterministic export + cessation of paced submits on stationary live Player; not a DWM screenshot',
                      'desktop': 'real, visible-style layered HWND on never-switched private desktop; UpdateLayeredWindow return, no scanout'},
            'sourceDeleted': True, 'visual': visual, 'packages': reports}


def whale_suite(bin_dir, root, source, probe):
    root.mkdir()
    work = root / 'authored'
    shutil.copytree(source, work)
    report, manifests, frames, detached = {}, {}, {}, {}
    base = {'msaa': 4, 'textureFilter': 'linear-mipmap', 'targetFps': 60}
    for name, profile, quality in (('60', None, base), ('120', 'highRefresh', base | {'targetFps': 120}),
            ('cinematic', 'cinematic', base | {'temporalAA': True, 'directionalShadows': True, 'viewTransform': 'agx'})):
        manifests[name], report[name] = package(bin_dir, work, root / name, quality, profile)
    shutil.rmtree(work)
    assert not work.exists()
    for name, manifest in manifests.items():
        folder = root / name
        frame = frames[name] = draw(manifest, folder)
        assert frame.size == (384, 384)
        report[name]['publicFrameSha256'] = whale.sha(folder / 'frame.tga')
        report[name]['frameStats'] = whale.stats([frame])
        if probe:
            command(folder / 'commands.log', probe, manifest, folder, timeout=240)
            detached[name] = [whale.image(folder / f'turn-{i}.tga') for i in (0, 14, 29)]
            metrics = json.loads((folder / 'probe.json').read_text(encoding='utf-8'))
            report[name]['probeDevice'] = metrics['device']
            report[name]['probeSha256'] = whale.sha(probe)
            report[name]['publicAndProbeRestEqual'] = report[name]['publicFrameSha256'] == whale.sha(folder / 'rest-0.tga')
        report[name]['live'] = live(manifest, folder, report[name]['settings']['targetFps'], 2)
        assert report[name]['live']['pacing']['visiblePacedSubmits'] > 4
        store(folder / 'live.json', report[name]['live'])
    assert report['60']['publicFrameSha256'] == report['120']['publicFrameSha256'], 'targetFps unexpectedly changed offline pixels'
    assert report['60']['publicFrameSha256'] != report['cinematic']['publicFrameSha256'], 'cinematic emitted baseline pixels'
    comparison(root / 'comparison.png', list(frames), [('Player rest', list(frames.values()))])
    if probe:
        assert all(report[k]['probeDevice'] == report['60']['probeDevice'] for k in report)
        comparison(root / 'probe-motion-comparison.png', list(frames),
                   [(f'matched pose {i}', [detached[k][j] for k in frames]) for j, i in enumerate((0, 14, 29))])
    return {'scope': 'app beauty; matched backgrounds and pose, not isolation of individual render effects',
            'sourceDeleted': True, 'profiles': report}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bin', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--only', choices=('fixture', 'whale'))
    parser.add_argument('--whale-source', type=Path, default=SCRIPTS.parent / 'examples' / 'whale-girl')
    parser.add_argument('--whale-probe', type=Path)
    parser.add_argument('--effects-probe', type=Path)
    args = parser.parse_args()
    bin_dir, out = args.bin.resolve(), args.output.resolve()
    out.mkdir()
    report = {'cliSha256': whale.sha(bin_dir / 'domiro.exe'), 'installedPlayerSha256': whale.sha(bin_dir / 'domiro-player.exe')}
    if args.only != 'whale':
        report['fixture'] = lantern_suite(bin_dir, out / 'fixture', args.effects_probe.resolve() if args.effects_probe else None)
        store(out / 'report.json', report)
    if args.only != 'fixture':
        report['whale'] = whale_suite(bin_dir, out / 'whale', args.whale_source.resolve(), args.whale_probe.resolve() if args.whale_probe else None)
        store(out / 'report.json', report)
    print(out / 'report.json')


if __name__ == '__main__':
    main()
