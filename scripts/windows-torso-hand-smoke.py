# SPDX-License-Identifier: MIT
"""Build, remove sources, and measure T10 from the packed player's Win32 client pixels.

From repo root with a current dist and Python: python scripts/windows-torso-hand-smoke.py
No global pointer injection; all mouse messages target the subprocess's own regular HWND.
"""
import ctypes as C
from ctypes import wintypes as W
import json
import math
from pathlib import Path
import shutil
import subprocess as SP
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
CLI = ROOT / 'dist/domiro.exe'


def command(*args):
    return json.loads(SP.check_output([CLI, *map(str, args)], timeout=25))


def author(folder):
    folder.mkdir()

    import runpy
    write_asset = runpy.run_path(str(Path(__file__).with_name('fixture_mesh.py')))['write_asset']
    def put(name, doc):
        write_asset(folder / name, doc)

    # Independent markers, each fully weighted to a single real animated bone.
    # The short offset marker on each body exposes its visible orientation.
    definitions = [
        ('torso', 'torso', (0, 0), .15, [1, 0, 0]),
        ('hand', 'hand', (1.2, 0), .15, [0, 1, 0]),
        ('torso-axis', 'torso', (0, -.34), .07, [1, 1, 0]),
        ('hand-axis', 'hand', (1.2, -.34), .07, [0, 1, 1]),
        ('hair', 'tip', (.6, .48), .09, [0, 0, 1]),
    ]
    faces, vertices = [], []
    for face, joint, (x, y), half, color in definitions:
        leaf = face + '.material.json'
        put(leaf, {'format': 'domiro.material/1', 'baseColorFactor': [*color, 1]})
        corners = []
        for i, (sx, sy) in enumerate([(-1, -1), (1, -1), (1, 1), (-1, 1)]):
            v = f'{face}-{i}'
            vertices.append({'id': v, 'position': [x + sx * half, y + sy * half, 0], 'weights': {joint: 1}})
            corners.append({'vertex': v, 'uv': [(sx+1)/2, (sy+1)/2], 'normal': [0, 0, 1]})
        faces.append({'id': face, 'corners': corners, 'material': leaf})
    put('body.mesh', {'format': 'domiro.mesh/1', 'faces': faces, 'vertices': vertices})
    put('model.json', {'format': 'domiro.model/1', 'meshes': ['body.mesh']})
    put('scene.json', {'format': 'domiro.scene/1', 'instances': [
        {'id': who, 'model': 'model.json', 'transform': {'translation': [x, 0, 0]}}
        for who, x in [('A', -2.1), ('B', 2.1)]]})
    bones = [('torso', None, (0, 0)), ('hand', 'torso', (1.2, 0)),
             ('scalp', 'torso', (0, .48)), ('tip', 'scalp', (.6, 0))]
    put('rig.json', {'format': 'domiro.rig/1', 'id': 'character', 'joints': [
        {'id': name, 'parent': parent, 'rest': {'translation': [x, y, 0]}} for name, parent, (x, y) in bones]})
    def matrix(x, y):
        return [1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, 0, 0, 0, 0, 1]
    rest_model = {}
    for name, parent, (x, y) in bones:
        px, py = rest_model[parent] if parent is not None else (0, 0)
        rest_model[name] = (px + x, py + y)
    put('skin.json', {'format': 'domiro.skin/1', 'rig': 'character', 'mesh': 'body.mesh',
                      'modelFromRig': matrix(0, 0), 'inverseBind': {name: matrix(-x, -y) for name, (x, y) in rest_model.items()}})
    for name, points in [('idle', [(0, 0, 0), (.6, 0, .25), (1.2, 0, 0)]), ('jump', [(0, -1.25, .15), (1.2, -1.25, .15)])]:
        put(f'{name}.json', {'format': 'domiro.clip/1', 'rig': 'character', 'duration': 1.2,
                            'tracks': [{'joint': 'torso', 'translation': [{'time': t, 'value': [x, y, 0]} for t, x, y in points]}]})
    put('jump-action.json', {'format': 'domiro.action/1', 'id': 'jump',
                             'plan': {'lane': 'foreground', 'channels': [], 'root': {'op': 'emit', 'marker': 'jump'}}})
    # +X of each local anchor points along skeleton Z; bounded signed hinge around Z.
    frame = [0, -math.sqrt(.5), 0, math.sqrt(.5)]
    put('domiro.project.json', {
        'format': 'domiro.project/1', 'application': {'id': 'domiro.t10-grip', 'entryScene': 'scene.json'},
        'deformation': [{'instance': who, 'rig': 'rig.json', 'skins': [{'mesh': 'body.mesh', 'skin': 'skin.json'}],
                         'clips': {'idle': 'idle.json', 'jump': 'jump.json'},
                         'graph': {'initial': 'idle', 'parameters': {}, 'states': {'idle': {'clip': 'idle', 'loop': True}}, 'transitions': []}}
                        for who in ['A', 'B']],
        'actions': {'sources': ['jump-action.json']},
        'mcp': {'tools': [{'name': 'jump', 'description': 'Teleport the owned fixture', 'action': 'jump',
                           'inputSchema': {'type': 'object', 'properties': {}, 'additionalProperties': False}}]},
        'presentation': {'bindings': [{'action': 'jump', 'marker': 'jump', 'op': 'animation.play', 'instance': 'A', 'clip': 'jump'}]},
        'display': {'surfaces': [{'id': 'main', 'viewport': 'desktop', 'layer': 'regular',
                                  'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 640, 'height': 460}}]},
        'cameras': [{'id': 'stage', 'projection': 'orthographic', 'eye': [0, 0, 5], 'target': [0, 0, 0],
                     'up': [0, 1, 0], 'orthoHeight': 7}],
        'viewports': [{'id': 'desktop', 'camera': 'stage'}],
        'interaction': {
            'grabs': [{'instance': 'A', 'mesh': 'body.mesh', 'face': part, 'mode': 'rig', 'body': part, 'point': [0, 0, 0]}
                      for part in ['torso', 'hand']],
            'rigs': [{'instance': 'A', 'mesh': 'body.mesh', 'gravity': [0, -9.81, 0], 'dampingPerSecond': 9, 'returnSeconds': .55,
                      'bodies': [{'id': joint, 'joint': joint, 'mass': mass, 'inertia': [1, 1, 1]}
                                 for joint, mass in [('torso', 3), ('hand', 1)]],
                      'joints': [{'parent': 'torso', 'child': 'hand', 'parentAnchor': {'rotation': frame},
                                  'childAnchor': {'translation': [-1.2, 0, 0], 'rotation': frame},
                                  'limits': {'linear': [[0, 0]] * 3, 'swing': 0, 'twist': [-1.2, 1.2]}}]}],
        },
        'jointChains': [{'instance': 'A', 'mesh': 'body.mesh', 'joints': ['scalp', 'tip'], 'maxSwingRadians': .62}],
    })


def bind(lib, name, result, *args):
    fn = getattr(lib, name)
    fn.restype, fn.argtypes = result, args
    return fn


class BitmapInfo(C.Structure):
    _fields_ = [('size', W.DWORD), ('width', W.LONG), ('height', W.LONG), ('planes', W.WORD),
                ('bits', W.WORD), ('compression', W.DWORD), ('imagesize', W.DWORD), ('xppm', W.LONG),
                ('yppm', W.LONG), ('used', W.DWORD), ('important', W.DWORD), ('color', W.DWORD)]


class Client:
    """Capture only the owned client's paint surface; identify markers by their material color."""
    def __init__(self, pid):
        user, gdi = C.windll.user32, C.windll.gdi32
        user.SetProcessDPIAware()
        find = bind(user, 'FindWindowExW', W.HWND, W.HWND, W.HWND, W.LPCWSTR, W.LPCWSTR)
        owner = bind(user, 'GetWindowThreadProcessId', W.DWORD, W.HWND, C.POINTER(W.DWORD))
        self.visible = bind(user, 'IsWindowVisible', W.BOOL, W.HWND)
        self.send_timeout = bind(user, 'SendMessageTimeoutW', W.LPARAM, W.HWND, W.UINT, W.WPARAM, W.LPARAM,
                                 W.UINT, W.UINT, C.POINTER(C.c_size_t))
        self.show_async = bind(user, 'ShowWindowAsync', W.BOOL, W.HWND, C.c_int)
        self.get_dc = bind(user, 'GetDC', W.HDC, W.HWND)
        self.release_dc = bind(user, 'ReleaseDC', C.c_int, W.HWND, W.HDC)
        get_size = bind(user, 'GetClientRect', W.BOOL, W.HWND, C.POINTER(W.RECT))
        self.get_rect = bind(user, 'GetWindowRect', W.BOOL, W.HWND, C.POINTER(W.RECT))
        self.post = bind(user, 'PostMessageW', W.BOOL, W.HWND, W.UINT, W.WPARAM, W.LPARAM)
        self.copy = bind(gdi, 'BitBlt', W.BOOL, W.HDC, C.c_int, C.c_int, C.c_int, C.c_int,
                         W.HDC, C.c_int, C.c_int, W.DWORD)
        self.drop_dc = bind(gdi, 'DeleteDC', W.BOOL, W.HDC)
        self.select = bind(gdi, 'SelectObject', W.HANDLE, W.HDC, W.HANDLE)
        self.drop_bitmap = bind(gdi, 'DeleteObject', W.BOOL, W.HANDLE)
        create_dc = bind(gdi, 'CreateCompatibleDC', W.HDC, W.HDC)
        create_bitmap = bind(gdi, 'CreateDIBSection', W.HANDLE, W.HDC, C.POINTER(BitmapInfo), W.UINT,
                             C.POINTER(C.c_void_p), W.HANDLE, W.DWORD)

        def owned_window():
            h = None
            while h := find(None, h, 'Domiro.Player.Scene', None):
                actual = W.DWORD()
                owner(h, C.byref(actual))
                if actual.value == pid and self.visible(h):
                    return h
        self.hwnd = await_value(owned_window, 'owned regular player HWND')
        bounds = W.RECT()
        assert get_size(self.hwnd, C.byref(bounds))
        self.width, self.height = bounds.right, bounds.bottom
        self.scale = self.height / 7
        self.dc = create_dc(None)
        self.bits = C.c_void_p()
        info = BitmapInfo(40, self.width, -self.height, 1, 32)
        self.bmp = create_bitmap(self.dc, C.byref(info), 0, C.byref(self.bits), None, 0)
        assert self.dc and self.bmp
        self.old_bitmap = self.select(self.dc, self.bmp)

    def close(self):
        self.select(self.dc, self.old_bitmap)
        self.drop_bitmap(self.bmp)
        self.drop_dc(self.dc)
        self.post(self.hwnd, 0x0010, 0, 0)

    def rect(self):
        r = W.RECT()
        assert self.get_rect(self.hwnd, C.byref(r))
        return r.left, r.top, r.right, r.bottom

    def message(self, msg, pt=(0, 0), buttons=0):
        x, y = map(round, pt)
        result = C.c_size_t()
        assert self.send_timeout(self.hwnd, msg, buttons, (y & 65535) << 16 | (x & 65535),
                                 2, 2000, C.byref(result)), f'owned HWND failed message {msg:#x}'

    def pixel(self, x, y):
        return self.width / 2 + self.scale*x, self.height / 2 - self.scale*y

    def markers(self):
        # Decode only every other pixel; 0.07 world radius still gives >15 samples.
        dc = self.get_dc(self.hwnd)
        try:
            assert self.copy(self.dc, 0, 0, self.width, self.height, dc, 0, 0, 0x00CC0020)
        finally:
            self.release_dc(self.hwnd, dc)
        pixels = C.string_at(self.bits, self.width*self.height*4)
        groups = {}
        colors = {(True,False,False): 'torso', (False,True,False): 'hand', (False,False,True): 'hair',
                  (True,True,False): 'torso-axis', (False,True,True): 'hand-axis'}
        for y in range(0, self.height, 2):
            for x in range(0, self.width, 2):
                b, g, r = pixels[(y*self.width+x)*4:(y*self.width+x)*4+3]
                if max(b,g,r)-min(b,g,r) < 35:
                    continue
                key = colors.get((r > 45, g > 45, b > 45))
                if key is None:
                    continue
                key = ('A' if x < self.width//2 else 'B', key)
                s = groups.setdefault(key, [0,0,0])
                s[0] += x+.5
                s[1] += y+.5
                s[2] += 1
        return {k: (x/n,y/n) for k,(x,y,n) in groups.items() if n >= 8}


def await_value(read, why, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = read()
        if result:
            return result
        time.sleep(.015)
    raise AssertionError(why)


def difference(a, b):
    return tuple(x-y for x,y in zip(a,b))


def rounded(pt):
    return [round(n, 2) for n in pt]


def exercise(path):
    src, built = path/'source', path/'released'
    author(src)
    manifest = command('build', '--project', src, '--output', built)
    shutil.rmtree(src)
    packed = json.loads((built/'app.manifest.json').read_text(encoding='utf8'))
    assert len(packed['interaction']['grabs']) == 2 and len(packed['jointChains']) == 1
    SP.run([built/'domiro-player.exe', '--check-manifest', built/'app.manifest.json'], cwd=built, timeout=10, check=True)
    proc = SP.Popen([built/'domiro-player.exe', '--standalone', built/'app.manifest.json'], cwd=built)
    client = None
    summary = {}
    try:
        client = Client(proc.pid)
        bounds = client.rect()
        parts = ('torso', 'hand', 'torso-axis', 'hand-axis', 'hair')
        def sample():
            m = client.markers()
            return m if all((who,part) in m for who in ('A','B') for part in parts) else None
        def stable_animation():
            m = sample()
            if m:
                error = max(math.dist(difference(m['B',p],m['A',p]), (4.2*client.scale,0)) for p in ('torso','hand'))
                if error < 3:
                    return m
        first = await_value(stable_animation, 'both instances did not show the live baseline')
        target = client.pixel(-2.2, 1.30)
        for picked in ('torso','hand','torso'):
            before = await_value(stable_animation, 'previous capture failed to return to live animation')
            client.message(0x0201,before['A',picked],1)
            # Give the production fixed clock a visible pointer trajectory.
            trace = []
            for t in (.3,.6,1):
                start = before['A',picked]
                pt = tuple(a+(b-a)*t for a,b in zip(start,target))
                client.message(0x0200,pt,1)
                time.sleep(.07)
                current = await_value(sample, 'articulated markers clipped or overlapped')
                trace.append(rounded(current['A',picked]))
            last = None
            def hanging():
                nonlocal last
                last = sample()
                if last and abs(last['A',picked][1]-target[1]) < 4 and last['A','hand' if picked == 'torso' else 'torso'][1]-target[1] > 40:
                    return last
            try:
                held = await_value(hanging, f'{picked} did not hold pointer and let the other body hang')
            except AssertionError:
                print(json.dumps({'picked': picked, 'target': target, 'trace': trace,
                                  'last': {str(k): v for k, v in (last or client.markers()).items()}}), flush=True)
                raise
            torso, hand = held['A','torso'], held['A','hand']
            assert math.dist(held['A',picked],target) < 4, (picked,held,target)
            span = math.dist(torso,hand)/client.scale
            assert abs(span-1.2) < .045, (picked,span)
            a = difference(held['A','torso-axis'],torso)
            b = difference(held['A','hand-axis'],hand)
            twist = abs(math.atan2(a[0]*b[1]-a[1]*b[0],a[0]*b[0]+a[1]*b[1]))
            assert twist <= 1.32, (picked,twist)
            scalp = tuple(p-d*.48*client.scale/math.hypot(*a) for p,d in zip(torso,a))
            hair_reach = math.dist(held['A','hair'],scalp)/client.scale
            assert abs(hair_reach-.6) < .06, (picked,hair_reach)
            assert abs(held['B','torso'][0]-first['B','torso'][0]) < 2
            assert math.dist(difference(held['B','hand'],held['B','torso']), (1.2*client.scale,0)) < 3
            client.message(0x0202,target)
            early = await_value(sample, 'no released frame')
            assert math.dist(early['A',picked],held['A',picked]) < 30, 'release visibly snapped'
            client.message(0x0200,client.pixel(-1.3,-1.4),0)
            def returning_frame():
                m = sample()
                if m and early['A',picked][1]+15 < m['A',picked][1] < early['A',picked][1]+55:
                    return m
            middle = await_value(returning_frame, 'no visibly intermediate blend frame')
            returned = await_value(stable_animation, 'no handoff to current shared live animation')
            assert math.dist(returned['A',picked],early['A',picked]) > 35 and client.rect() == bounds
            key = picked if picked not in summary else 'repeat-torso'
            summary[key] = dict(trace=trace, target=rounded(target), torso=rounded(torso), hand=rounded(hand),
                                hair=rounded(held['A','hair']), span=round(span,3), twist=round(twist,3),
                                hairReach=round(hair_reach,3), releaseFirst=rounded(early['A',picked]),
                                releaseMiddle=rounded(middle['A',picked]), returnLive=rounded(returned['A',picked]))
        check_pause_and_jump(client, proc, manifest, sample, stable_animation, summary)
        print(json.dumps({'sourceDeleted': not src.exists(), 'client': [client.width,client.height],
                          'windowBoundsUnchanged': client.rect() == bounds, **summary}),flush=True)
    finally:
        if client:
            client.close()
        try: proc.wait(timeout=5)
        except SP.TimeoutExpired: proc.kill(); proc.wait()


def check_pause_and_jump(client, proc, manifest, sample, stable_animation, summary):
    # Pause the fixture process only; always resume before cleanup. This
    # induces a real monotonic-clock gap without touching the desktop shell.
    open_process = bind(C.windll.kernel32, 'OpenProcess', W.HANDLE, W.DWORD, W.BOOL, W.DWORD)
    close_handle = bind(C.windll.kernel32, 'CloseHandle', W.BOOL, W.HANDLE)
    suspend = bind(C.windll.ntdll, 'NtSuspendProcess', W.LONG, W.HANDLE)
    resume = bind(C.windll.ntdll, 'NtResumeProcess', W.LONG, W.HANDLE)
    handle = open_process(0x0800, False, proc.pid)
    assert handle
    try:
        assert suspend(handle) == 0
        try: time.sleep(.30)
        finally: assert resume(handle) == 0
    finally:
        close_handle(handle)
    resumed = await_value(stable_animation, 'resumed player did not render current animation')
    run = await_value(lambda: next((x['runId'] for x in command('runs','list')['runs']
                                     if x.get('loadedRevision') == manifest['revision']),None), 'standalone run not registered')
    command('actions','call','--run',run,'jump','--args','{}')
    jumped = await_value(lambda: (m if (m:=sample()) and abs(m['A','torso'][0]-client.pixel(-3.35,.15)[0]) < 3 else None),
                         'authored teleport did not publish')
    anchor = (jumped['A','torso'][0], jumped['A','torso'][1]-.48*client.scale)
    reach = math.dist(jumped['A','hair'],anchor)/client.scale
    peer_error = abs(jumped['B','torso'][0]-resumed['B','torso'][0])
    assert abs(reach-.6)<.045 and peer_error<2, (reach, peer_error, resumed, jumped)
    await_value(stable_animation, 'teleport clip failed to hand back to live graph')
    summary['pauseTeleport'] = {'pauseSeconds': .30, 'headAfterJump': rounded(jumped['A','torso']),
                                'tipAfterJump': rounded(jumped['A','hair']), 'headToTip': round(reach,3)}


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='domiro-t10-') as tmp:
        exercise(Path(tmp))
