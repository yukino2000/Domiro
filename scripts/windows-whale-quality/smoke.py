# SPDX-License-Identifier: MIT
"""Windows, Python + Pillow. Build this directory's CMake probe in a separate tree.
python smoke.py <matched-player.exe> <probe.exe> <packaged-app.manifest.json> <new-evidence-dir>
Never switches desktops, sends input, or changes the source package.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import time
import uuid

from PIL import Image, ImageChops, ImageDraw, ImageFilter

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('overlay', Path(__file__).resolve().parents[1] / 'windows-overlay-routing-smoke.py')
win = importlib.util.module_from_spec(spec)
spec.loader.exec_module(win)

MODES = {'nearest': {'msaa': 1, 'textureFilter': 'nearest'},
         'quality': {'msaa': 4, 'textureFilter': 'linear-mipmap'}}
COLORS = {'dark': (24, 28, 36), 'light': (240, 242, 247)}
CLASS = ('Domiro.Player.Scene', 'Domiro.Player.OverlayInput')
LAYERED, TRANSPARENT, NOACTIVATE = 0x80000, 0x20, 0x08000000


def stage(manifest, root, settings):
    payload = json.loads(manifest.read_text(encoding='utf-8'))
    assert payload['projectId'] == 'example.whale-girl' and not payload.keys() & {'behavior', 'nativeFrame'}
    root.mkdir()
    data = {'scene.tri', 'scene.render'} | {d['resource'] for d in payload['deformation']}
    for row in (manifest.parent / 'scene.render').read_text(encoding='utf-8').splitlines():
        if row.startswith('texture '):
            data.add(row.removeprefix('texture '))
    for name in sorted(data):
        assert Path(name).name == name
        shutil.copyfile(manifest.parent / name, root / name)
    payload['renderQuality'] = settings
    dest = root / 'app.manifest.json'
    dest.write_text(json.dumps(payload, ensure_ascii=False), encoding='utf-8')
    return dest


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def command(*args):
    result = subprocess.run(args, capture_output=True, text=True, timeout=75)
    assert result.returncode == 0, (args, result.stdout, result.stderr)
    return result.stdout


def native_run(desktop, name, player, manifest, folder):
    get_style = win.bind(win.u, 'GetWindowLongPtrW', c.c_ssize_t, w.HWND, c.c_int)
    print_window = win.bind(win.u, 'PrintWindow', w.BOOL, w.HWND, w.HDC, w.UINT)
    peek = win.bind(win.k, 'PeekNamedPipe', w.BOOL, w.HANDLE, c.c_void_p, w.DWORD,
                    c.POINTER(w.DWORD), c.POINTER(w.DWORD), c.POINTER(w.DWORD))
    get_times = win.bind(win.k, 'GetProcessTimes', w.BOOL, w.HANDLE,
                         *[c.POINTER(w.FILETIME)] * 4)
    run = str(uuid.uuid4())
    pipe = rf'\\.\pipe\domiro-{run}'
    cmd = c.create_unicode_buffer(subprocess.list2cmdline([
        str(player), '--manifest', str(manifest), '--run', run, '--endpoint', pipe]))
    startup = win.Startup(cb=c.sizeof(win.Startup), desktop='WinSta0\\' + name)
    process = win.ProcessInfo()
    win.check(win.create_process(None, cmd, None, None, False, 0, None, str(player.parent), c.byref(startup), c.byref(process)))
    win.close_handle(process.thread)
    try:
        def rpc(method, params=None):
            win.check(win.wait_process(process.process, 0) == 0x102)
            try:
                connection = open(pipe, 'r+b', buffering=0)
            except OSError as error:
                if method == 'runs.status' and (isinstance(error, FileNotFoundError) or error.winerror == 231):
                    return None
                raise
            with connection:
                connection.write(json.dumps({'id': 1, 'method': method, 'runId': run, 'params': params or {}}).encode() + b'\n')
                deadline = time.monotonic() + 5
                available = w.DWORD()
                data = bytearray()
                while time.monotonic() < deadline:
                    win.check(peek(win.msvcrt.get_osfhandle(connection.fileno()), None, 0, None, c.byref(available), None))
                    if available.value:
                        assert len(data) + available.value <= 65536
                        data.extend(connection.read(available.value))
                        if b'\n' in data:
                            reply = json.loads(data)
                            assert 'result' in reply, reply
                            return reply['result']
                    time.sleep(.01)
                raise TimeoutError(method)

        status = win.wait(lambda: rpc('runs.status'), 'unswitched desktop Run did not become ready')
        assert status['state'] == 'ready' and status['kind'] == 'desktop'
        hwnds = win.owned_windows(desktop, process.pid)
        style = {key: get_style(hwnds[key], -20) for key in CLASS}
        assert all(win.is_visible(hwnds[key]) and style[key] & LAYERED and style[key] & NOACTIVATE for key in CLASS)
        assert style[CLASS[0]] & TRANSPARENT and not style[CLASS[1]] & TRANSPARENT
        extent = status['surfaces'][0]
        width, height = extent['width'], extent['height']

        # Only try to read the two windows we own. Inactive-desktop WDDM may
        # return blank data; never call GetDC(NULL) or screenshot the user's desktop.
        def try_print(hwnd, file):
            dc = win.compatible_dc(None)
            win.check(dc)
            pixels = c.c_void_p()
            info = win.BitmapInfo(size=c.sizeof(win.BitmapInfo), width=width, height=-height, planes=1, bits=32)
            bitmap = win.create_dib(dc, c.byref(info), 0, c.byref(pixels), None, 0)
            old = None
            try:
                win.check(bitmap)
                old = win.select_object(dc, bitmap)
                win.check(old)
                ok = bool(print_window(hwnd, dc, 2))  # PW_RENDERFULLCONTENT
                win.flush_gdi()
                data = c.string_at(pixels.value, width * height * 4)
                captured = Image.frombytes('RGBA', (width, height), data, 'raw', 'BGRA')
                distinct = len(captured.convert('RGB').getcolors(width * height))
                alpha = captured.getchannel('A').histogram()
                if ok and distinct > 1:
                    # Raw bytes; PrintWindow is not a guaranteed compositing interface.
                    captured.save(file)
                return {'returnedSuccess': ok, 'distinctRgb': distinct,
                        'zeroAlphaPixels': alpha[0], 'fractionalAlphaPixels': sum(alpha[1:255])}
            finally:
                if old:
                    win.select_object(dc, old)
                if bitmap:
                    win.delete_object(bitmap)
                win.delete_dc(dc)

        def capture_layers(phase):
            return {key: try_print(hwnds[key], folder / f'print-{phase}-{i}.png') for i, key in enumerate(CLASS)}

        startup_capture = capture_layers('startup')
        portrait = rpc('actions.call', {'name': 'portrait', 'arguments': {}})
        win.wait(lambda: rpc('actions.status', {'executionId': portrait['executionId']})['state'] == 'succeeded',
                 'portrait action did not succeed')

        def cpu_ms():
            values = [w.FILETIME() for _ in range(4)]
            win.check(get_times(process.process, *(c.byref(t) for t in values)))
            return sum((t.dwHighDateTime << 32) | t.dwLowDateTime for t in values[2:]) / 10000

        a, wall = cpu_ms(), time.perf_counter()
        time.sleep(2.0)
        cpu, elapsed = cpu_ms() - a, time.perf_counter() - wall
        time.sleep(1.1)
        turn_capture = capture_layers('turn')
        assert (rpc('runs.status') or {}).get('state') == 'ready'
        assert rpc('runs.stop')['state'] == 'stopping'
        win.check(win.wait_process(process.process, 8000) == 0)
        exit_code = w.DWORD()
        win.check(win.exit_code(process.process, c.byref(exit_code)))
        assert exit_code.value == 0
        return {'extentPx': (width, height), 'styleByClass': {key: hex(style[key]) for key in CLASS},
                'printWindow': {'startup': startup_capture, 'turn': turn_capture},
                'portraitActionSucceeded': True, 'exitCode': exit_code.value,
                'offscreenLiveProcessCpuMs': round(cpu, 3), 'offscreenLiveIntervalSeconds': round(elapsed, 3)}
    finally:
        if win.wait_process(process.process, 0) != 0:
            win.terminate(process.process, 1)
            win.wait_process(process.process, 3000)
        win.close_handle(process.process)


def image(path):
    with Image.open(path) as data:
        assert data.mode == 'RGBA' and data.size == (384, 384)
        return data.copy()


def composite(layer, background):
    return Image.alpha_composite(Image.new('RGBA', layer.size, background + (255,)), layer).convert('RGB')


def p50p95(values):
    values = sorted(values)
    return {'median': round(statistics.median(values), 4), 'p95': round(statistics.quantiles(values, n=20, method='inclusive')[18], 4)}


def stats(frames):
    alpha = [frame.getchannel('A') for frame in frames]
    hard = [a.point(lambda n: 255 if n >= 128 else 0) for a in alpha]
    rim = [ImageChops.difference(a.filter(ImageFilter.MaxFilter(3)), a.filter(ImageFilter.MinFilter(3))) for a in hard]
    hist = [a.histogram() for a in alpha]
    report = {'fractionalAlphaPixels': p50p95([sum(h[1:255]) for h in hist]),
              'edgeFractionalPixels': p50p95([sum(a.histogram(mask=r)[1:255]) for a, r in zip(alpha, rim)]),
              'alphaIntegratedAreaPx': p50p95([sum(i * n for i, n in enumerate(h)) / 255 for h in hist]),
              'areaAboveHalfAlphaPx': p50p95([sum(h[128:]) for h in hist])}
    if len(frames) > 1:
        union = [ImageChops.lighter(a, b) for a, b in zip(rim, rim[1:])]
        pairs = [ImageChops.difference(a, b) for a, b in zip(alpha, alpha[1:])]
        hs = [d.histogram(mask=m) for d, m in zip(pairs, union)]
        report['adjacentEdgeAlphaDeltaMeanByte'] = p50p95([sum(i * n for i, n in enumerate(h)) / sum(h) for h in hs])
        report['adjacentEdgeStrongAlphaStepsPx'] = p50p95([sum(h[128:]) for h in hs])
        report['adjacentEdgeRgbDeltaMeanByte'] = {}
        for key, bg in COLORS.items():
            rgb = [composite(f, bg) for f in frames]
            rgb_diffs = [ImageChops.difference(a, b).split() for a, b in zip(rgb, rgb[1:])]
            channel_hist = [[d.histogram(mask=m) for d in ds] for ds, m in zip(rgb_diffs, union)]
            report['adjacentEdgeRgbDeltaMeanByte'][key] = p50p95([
                sum(i * n for h in hs for i, n in enumerate(h)) / sum(sum(h) for h in hs) for hs in channel_hist])
    return report


def contact_sheet(output, variants):
    width, header, height = 384, 28, 384
    sheet = Image.new('RGB', (width * 4, (height + header) * 4), (16, 16, 16))
    draw = ImageDraw.Draw(sheet)
    for row, (phase, idx) in enumerate((('rest', 0), ('turn', 0), ('turn', 14), ('turn', 29))):
        for col, (mode, key) in enumerate((m, b) for b in COLORS for m in MODES):
            x, y = col * width, row * (height + header)
            draw.text((x + 9, y + 7), f'{phase} {idx:02d} / {mode} / {key}', fill='white')
            sheet.paste(composite(variants[mode][phase][idx], COLORS[key]), (x, y + header))
    sheet.save(output / 'comparison.png')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('player', 'probe', 'package', 'output'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--reverse', action='store_true', help='run quality before baseline for a timing repeat')
    args = parser.parse_args()
    player, probe, package, output = (getattr(args, k).resolve() for k in ('player', 'probe', 'package', 'output'))
    output.mkdir()
    name = 'DomiroQuality-' + uuid.uuid4().hex
    desktop = win.create_desktop(name, None, None, 0, 0x01ff, None)
    win.check(desktop)
    scenarios = {}
    order = list(reversed(MODES)) if args.reverse else list(MODES)
    results = {'sourceRevision': json.loads(package.read_text(encoding='utf-8'))['revision'],
               'sourceManifestSha256': sha(package), 'playerSha256': sha(player),
               'runOrder': order,
               'scope': {'timing': 'steady-clock stage times; pose + player draw/readback + admission, excludes upload, test I/O and display pacing',
                         'backgrounds': 'straight BGRA render alpha-composited into sRGB byte RGB; not DWM screenshots',
                         'window': 'real overlays on never-switched private desktop, no physical input/click-through/drag measurement'}}
    try:
        for mode in order:
            settings = MODES[mode]
            folder = output / mode
            manifest = stage(package, folder, settings)
            assert json.loads(command(player, '--check-manifest', manifest))['renderQuality'] == 1
            stock = folder / 'player-rest.tga'
            command(player, '--render-manifest', manifest, '--backend', 'gpu', '--output', stock)
            command(probe, manifest, folder)
            assert sha(stock) == sha(folder / 'rest-0.tga'), f'{mode}: probe rest disagrees with stock Player'
            data = json.loads((folder / 'probe.json').read_text(encoding='utf-8'))
            scenarios[mode] = {phase: [image(folder / f'{phase}-{i}.tga') for i in range(count)]
                               for phase, count in (('rest', 1), ('turn', 30))}
            results[mode] = {'settings': settings, 'device': data['device'], 'restPlayerFrameSha256': sha(stock),
                             'visual': {phase: stats(frames) for phase, frames in scenarios[mode].items()},
                             'timingsMs': {phase: {key: p50p95([row[key] for row in data['rows'] if row['phase'] == phase])
                                                   for key in ('poseMs', 'drawMs', 'admissionMs', 'totalMs')}
                                           for phase in ('rest', 'turn')},
                             'poseClipSeconds': (data['turnFirstSeconds'], data['turnStepSeconds']),
                             'admittedPixels': {phase: p50p95([row['admittedPixels'] for row in data['rows'] if row['phase'] == phase])
                                                for phase in ('rest', 'turn')},
                             'live': native_run(desktop, name, player, manifest, folder)}
        assert results['nearest']['device'] == results['quality']['device']
        assert results['nearest']['restPlayerFrameSha256'] != results['quality']['restPlayerFrameSha256'], 'quality manifest did not change output'
        for phase in ('rest', 'turn'):
            before, after = (results[m]['visual'][phase] for m in MODES)
            assert after['edgeFractionalPixels']['median'] > before['edgeFractionalPixels']['median'], 'missing soft silhouette coverage'
            ratio = after['alphaIntegratedAreaPx']['median'] / before['alphaIntegratedAreaPx']['median']
            assert .97 < ratio < 1.03, 'integrated visible area unexpectedly changed'
        key = 'adjacentEdgeStrongAlphaStepsPx'
        assert results['quality']['visual']['turn'][key]['median'] < results['nearest']['visual']['turn'][key]['median'], \
            'slow-turn silhouette did not reduce large frame-to-frame alpha jumps'
        contact_sheet(output, scenarios)
        (output / 'report.json').write_text(json.dumps(results, indent=2) + '\n', encoding='utf-8')
        print(json.dumps(results, indent=2))
    finally:
        win.close_desktop(desktop)


if __name__ == '__main__':
    main()
