# SPDX-License-Identifier: MIT
"""Exercise authored Win32 surface events against paired stock CLI and Player.

Usage: python -B scripts/windows-surface-input-smoke.py <paired-domiro.exe>
Creates and builds only its own fixture. Sends messages only to its own window on
an unswitched private desktop, with real local focus for the key messages. This
is not a physical keyboard/mouse, a desktop-wide hook, or an OS routing test.
"""
import argparse
from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
from pathlib import Path
from queue import Queue
import runpy
import shutil
import subprocess
import tempfile
import threading
import uuid


HERE = Path(__file__).resolve().parent
SCENE = 'Domiro.Player.Scene'
PTR = {'type': 'input.pointer', 'surface': 'main'}
ARROW = {'type': 'input.key', 'surface': 'main', 'key': 'ArrowLeft'}
ANY = dict(ARROW, key='Any')
MODIFIERS = dict.fromkeys(('ctrl', 'shift', 'alt', 'meta'), 'boolean')
POINTER_FIELDS = {'phase': 'string', 'surface': 'string', 'button': 'string', 'buttons': 'integer',
                  'x': 'number', 'y': 'number', 'width': 'integer', 'height': 'integer',
                  'wheelX': 'number', 'wheelY': 'number', **MODIFIERS}
KEY_FIELDS = {'phase': 'string', 'surface': 'string', 'key': 'string', 'code': 'integer', **MODIFIERS}
BODY_RECT = [128, 124, 104, 66]
LID_RECT = [170, 143, 55, 38]
BODY_POINT = (145, 136)
OVERLAP_POINT = (190, 155)
CAPTURE_POINT = (158, 139)
COMPONENT_FIELDS = {'component': 'string', 'phase': 'string', 'surface': 'string',
                    'x': 'number', 'y': 'number', 'width': 'integer', 'height': 'integer'}


def run(*argv, cwd=None):
    return subprocess.run(argv, cwd=cwd, capture_output=True, stdin=subprocess.DEVNULL, timeout=80,
                          encoding='utf-8', errors='replace')


def ok(*argv, cwd=None):
    result = run(*argv, cwd=cwd)
    assert result.returncode == 0, (argv, result.stdout, result.stderr)
    return result.stdout


def put(path, obj):
    path.write_text(json.dumps(obj), encoding='utf-8')


def publish(program, fields, native=False):
    return {'type': 'probe.' + program, 'description': 'Private synthetic fixture witness',
            'visibility': 'public', 'scope': 'current-user',
            'publisher': {'program': program, **({'runtime': 'native'} if native else {})},
            'payloadSchema': {'type': 'object', 'properties': {k: {'type': t} for k, t in fields.items()},
                              'required': list(fields), 'additionalProperties': False}}


def prepare(cli, root):
    source, app = root/'source', root/'app'
    ok(cli, 'init', source)
    config = source/'domiro.project.json'
    project = json.loads(config.read_bytes())
    project['application']['id'] = 'fixture.surface-input.' + uuid.uuid4().hex
    project['cameras'] = [{'id': 'view', 'projection': 'orthographic', 'eye': [0, 0, 5], 'target': [0, 0, 0],
                           'up': [0, 1, 0], 'orthoHeight': 3}]
    project['viewports'] = [{'id': 'view', 'camera': 'view'}]
    project['display'] = {'surfaces': [{'id': 'main', 'layer': 'regular', 'viewport': 'view', 'transparent': False,
                                       'extent': {'mode': 'fixed', 'unit': 'dip', 'width': 320, 'height': 220}}]}
    project['inputComponents'] = [
        {'id': 'body', 'surface': 'main', 'rect': BODY_RECT},
        {'id': 'lid', 'surface': 'main', 'rect': LID_RECT},
    ]
    bindings = []
    events = []
    for name, routes, fields, typ in (
        ('exact', [ARROW], KEY_FIELDS, 'input.key'),
        ('any', [ARROW, ANY], KEY_FIELDS, 'input.key'),  # Same occurrence must not receive ArrowLeft twice.
        ('other', [dict(ARROW, key='KeyB')], KEY_FIELDS, 'input.key'),
        ('pointer', [PTR], POINTER_FIELDS, 'input.pointer'),
    ):
        file = f'{name}.js'
        # Forward only selected, bounded synthetic fixtures, never unrelated/default events.
        field_expr = ','.join(f'{key}:data.{key}' for key in fields)
        script_lines = ''
        if name == 'pointer':
            script_lines = ('if (type === "input.pointer" && "component" in data) {'
                            'scene.event.publish("probe.raw-leak", {component:data.component}); return; }')
        (source/file).write_text(f'''() => ({{onEvent(scene, {{type,data}}) {{
          {script_lines}
          if (type === {json.dumps(typ)}) scene.event.publish("probe.{name}", {{{field_expr}}});
        }}}})\n''', encoding='ascii')
        bindings.append({'program': name, 'module': file, 'capabilities': {'frameworkEvents': routes}})
        events.append(publish(name, fields))
    leak = publish('pointer', {'component': 'string'})
    leak['type'] = 'probe.raw-leak'
    events.append(leak)
    for name in ('body', 'lid'):
        file = f'{name}.js'
        field_expr = ','.join(f'{key}:data.{key}' for key in COMPONENT_FIELDS)
        (source/file).write_text(f'''() => ({{onEvent(scene, {{type,data}}) {{
          if (type === "input.pointer" && ["enter","leave","resize"].includes(data.phase))
            scene.event.publish("probe.{name}", {{{field_expr}}});
        }}}})\n''', encoding='ascii')
        bindings.append({'program': name, 'module': file, 'capabilities': {
            'frameworkEvents': [dict(PTR, component=name)],
        }})
        events.append(publish(name, COMPONENT_FIELDS))
    body_target = {'component': 'body', 'property': 'rect'}
    (source/'rect.js').write_text(f'''() => {{
      let n = 0;
      const rects = [[240, 174, 50, 40], {json.dumps(BODY_RECT)},
                     [128, 124, 0, 66], {json.dumps(BODY_RECT)}];
      return {{onEvent(scene, {{type,data}}) {{
        if (type !== "input.key" || data.phase !== "down" || n >= rects.length) return;
        const accepted = scene.property.set({json.dumps(body_target)}, rects[n]);
        scene.event.publish("probe.rect", {{step: ++n, accepted}});
      }}}};
    }}\n''', encoding='ascii')
    bindings.append({'program': 'rect', 'module': 'rect.js', 'capabilities': {
        'frameworkEvents': [dict(ARROW, key='KeyC')],
        'properties': [{'target': body_target, 'access': 'write'}],
    }})
    events.append(publish('rect', {'step': 'integer', 'accepted': 'boolean'}))
    project['behaviors'] = {'modules': bindings}
    project['events'] = {'public': events}

    def build(out):
        put(config, project)
        return run(cli, 'build', '--project', source, '--output', out)

    exact = bindings[0]['capabilities']['frameworkEvents']
    for index, (selector, diagnostics) in enumerate((
        (dict(ARROW, region='noRegion'), ('selector', 'field')),
        (dict(ARROW, key='NotAKey'), ('key', 'W3C')),
        (dict(ARROW, surface='missing'), ('surface', 'declared')),
        (dict(PTR, key='KeyA'), ('selector', 'field')),
        (dict(PTR, component='missing'), ('component',)),
        (dict(ARROW, component='body'), ('selector', 'field')),
    )):
        exact[0] = selector
        out = root/f'rejected-{index}'
        denied = build(out)
        assert denied.returncode != 0 and not out.exists() and all(
            part.lower() in denied.stderr.lower() for part in diagnostics), (selector, denied.stdout, denied.stderr)
    exact[0] = ARROW
    for offset, rect in enumerate(([0, 0, -1, 1], [0.5, 0, 1, 1]), 1):
        project['inputComponents'][0]['rect'] = rect
        out = root/f'rejected-{index + offset}'
        denied = build(out)
        assert denied.returncode != 0 and not out.exists() and 'inputComponents[0].rect' in denied.stderr, denied.stderr
    project['inputComponents'][0]['rect'] = BODY_RECT
    built = build(app)
    assert built.returncode == 0, (built.stdout, built.stderr)
    shutil.rmtree(source)
    return app, index + offset + 1


def attach_native_control(app):
    """Compile one test-only ABI 4 DLL and add it to this disposable package."""
    source = app.parent/'input-probe.c'
    dll = app/'native-frame-0.dll'
    source.write_text(r'''
#include "domiro_frame_behavior.h"
#include <stddef.h>
#include <string.h>
#define TEXT(s) {s, sizeof(s)-1}
static DomiroFrameResult DOMIRO_FRAME_CALL open_probe(const DomiroFrameCreate *binding, void **state) {
    (void)binding;
    *state = NULL;
    return DOMIRO_FRAME_OK;
}
static void DOMIRO_FRAME_CALL close_probe(void *state) {(void)state;}
static DomiroFrameResult DOMIRO_FRAME_CALL step(void *state, const DomiroFrameStep *f) {
    (void)state;
    for (uint32_t i = 0; i < f->event_count; ++i) {
        DomiroFrameEvent out = f->events[i];
        const DomiroFrameText key = TEXT("input.key");
        const DomiroFrameText pointer = TEXT("input.pointer");
        const DomiroFrameText key_report = TEXT("probe.native-key");
        const DomiroFrameText pointer_report = TEXT("probe.native-pointer");
        if (out.type.size == key.size && !memcmp(out.type.data,key.data,key.size)) out.type = key_report;
        else if (out.type.size == pointer.size && !memcmp(out.type.data,pointer.data,pointer.size)) out.type = pointer_report;
        else return DOMIRO_FRAME_CALLBACK_FAILED;
        if (f->publish_event(f->write_context,&out) != DOMIRO_FRAME_OK) return DOMIRO_FRAME_CALLBACK_FAILED;
    }
    return DOMIRO_FRAME_OK;
}
DOMIRO_FRAME_EXPORT const DomiroFrameModuleApi *DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION,sizeof(DomiroFrameModuleApi),
                                           open_probe,step,close_probe};
    return abi == api.abi_version ? &api : NULL;
}
''', encoding='ascii')
    cl = shutil.which('cl.exe')
    assert cl, '--native requires the x64 Visual Studio Developer Command Prompt'
    ok(cl, '/nologo', '/LD', '/std:c11', '/W4', '/WX', '/O2', '/DDOMIRO_FRAME_BUILD_MODULE',
       '/I' + str(HERE.parent/'native-behavior/include'), '/Fo' + str(source.with_suffix('.obj')),
       '/Fe' + str(dll), str(source), cwd=app.parent)
    source.unlink()
    manifest = app/'app.manifest.json'
    packed = json.loads(manifest.read_bytes())
    packed['nativeFrame'] = {'format': 'domiro.app.native-frame/1', 'modules': [{
        'model': 'native', 'controller': True, 'library': dll.name,
        'sha256': hashlib.sha256(dll.read_bytes()).hexdigest(), 'refs': [],
        'capabilities': {'frameworkEvents': [PTR, ARROW]},
    }]}
    for name, fields in [('native-key', KEY_FIELDS), ('native-pointer', POINTER_FIELDS)]:
        definition = publish('native', fields, native=True)
        definition['type'] = 'probe.' + name
        packed['events'].append(definition)
    put(manifest, packed)
    check = json.loads(ok(app/'domiro-player.exe', '--check-manifest', manifest))
    assert check['nativeFrameCapabilities'] == 1, check
    return hashlib.sha256(manifest.read_bytes()).hexdigest()


@contextmanager
def focus_on_owned_window(win, hwnd, assert_owned):
    """A helper queue joins only the exact Player queue on its private desktop."""
    check, u, k, bind = (win[x] for x in ('check', 'u', 'k', 'bind'))
    tid = win['window_thread'](hwnd, None)
    assert_owned()
    set_thread_desktop = bind(u, 'SetThreadDesktop', w.BOOL, w.HANDLE)
    thread_desktop = bind(u, 'GetThreadDesktop', w.HANDLE, w.DWORD)
    current_tid = bind(k, 'GetCurrentThreadId', w.DWORD)
    set_active = bind(u, 'SetActiveWindow', w.HWND, w.HWND)
    set_focus = bind(u, 'SetFocus', w.HWND, w.HWND)
    peek_message = bind(u, 'PeekMessageW', w.BOOL, c.POINTER(w.MSG), w.HWND, w.UINT, w.UINT, w.UINT)
    attach = bind(u, 'AttachThreadInput', w.BOOL, w.DWORD, w.DWORD, w.BOOL)
    enum_desktop_proc = c.WINFUNCTYPE(w.BOOL, w.LPWSTR, w.LPARAM)
    enum_desktops = bind(u, 'EnumDesktopsW', w.BOOL, w.HANDLE, enum_desktop_proc, w.LPARAM)
    window_station = bind(u, 'GetProcessWindowStation', w.HANDLE)

    def own_desktop():
        # GetThreadDesktop rejects a thread in another process. Locate only
        # the private desktop holding this already PID-checked HWND.
        found = []

        @win['ENUM']
        def see_window(candidate, _):
            if candidate == hwnd:
                found.append(candidate)
                return False
            return True

        matched = []

        @enum_desktop_proc
        def see_desktop(name, _):
            if not name.startswith('DomiroProperty-'):
                return True
            handle = win['open_desktop'](name, 0, False, 0xc3)  # read/write/enumerate/create; no SWITCHDESKTOP.
            if handle:
                win['enum_windows'](handle, see_window, 0)
                if found:
                    matched.append(handle)
                    return False
                win['close_desktop'](handle)
            return True

        enum_desktops(window_station(), see_desktop, 0)
        assert len(matched) == 1, 'cannot identify exact private desktop for the Player HWND'
        return matched[0]
    finished, requests, result = threading.Event(), Queue(), Queue()

    def gui_focus():
        info = win['GuiInfo'](size=c.sizeof(win['GuiInfo']))
        check(win['get_info'](tid, c.byref(info)))
        return info.focus

    def thread():
        attached = False
        desk = None
        old_desktop = None
        try:
            assert_owned()
            old_desktop = thread_desktop(current_tid())
            check(old_desktop)
            desk = own_desktop()
            check(set_thread_desktop(desk))
            peek_message(c.byref(w.MSG()), None, 0, 0, 0)  # Create a queue on this desktop.
            check(attach(current_tid(), tid, True))
            attached = True
            assert_owned()
            set_active(hwnd)
            set_focus(hwnd)
            assert gui_focus() == hwnd, 'could not give Player actual HWND focus on the private desktop'
            result.put(None)
            while (request := requests.get(timeout=30)) is not None:
                assert_owned()
                if request is False:
                    set_focus(None)
                    assert gui_focus() != hwnd, 'Player did not actually lose focus'
                    break
                assert gui_focus() == hwnd, 'refuse any key message without actual local HWND focus'
                request()
                result.put(None)
        except BaseException as exc:
            result.put(exc)
        finally:
            if attached:
                attach(current_tid(), tid, False)
            if desk:
                if old_desktop:
                    set_thread_desktop(old_desktop)
                win['close_desktop'](desk)
            finished.set()

    worker = threading.Thread(target=thread, daemon=True)
    worker.start()

    def send_focused(operation):
        requests.put(operation)
        error = result.get(timeout=8)
        if error is not None:
            raise error

    def lose_focus():
        requests.put(False)
        assert finished.wait(8), 'focus helper timed out'
        if not result.empty():
            raise result.get()

    try:
        start = result.get(timeout=8)
        if start is not None:
            raise start
        yield send_focused, lose_focus
    finally:
        if not finished.is_set():
            requests.put(None)
        worker.join(timeout=9)
        assert not worker.is_alive(), 'focus helper did not finish'


def observe(app, author_denials, native_pin=None):
    base = runpy.run_path(str(HERE/'windows-card-smoke.py'))
    win = runpy.run_path(str(HERE/'windows-overlay-routing-smoke.py'))
    check, u = win['check'], win['u']
    get_client = win['bind'](u, 'GetClientRect', w.BOOL, w.HWND, c.POINTER(w.RECT))
    to_screen = win['bind'](u, 'ClientToScreen', w.BOOL, w.HWND, c.POINTER(w.POINT))
    resize_native = win['bind'](u, 'SetWindowPos', w.BOOL, w.HWND, w.HWND, c.c_int, c.c_int,
                                c.c_int, c.c_int, w.UINT)
    before = win['open_input_desktop'](0, False, 1)
    check(before)
    try:
        def desktop_name(handle):
            name = c.create_unicode_buffer(256)
            check(win['get_desktop_name'](handle, 2, name, c.sizeof(name), None))
            return name.value
        original = desktop_name(before)
    finally:
        win['close_desktop'](before)
    with base['private_run'](app, kind='native' if native_pin else 'script', manifest_sha=native_pin) as (rpc, owned, _):
        hwnd = base['wait'](lambda: (h := owned().get(SCENE)) and u.IsWindowVisible(h) and h)
        rect = w.RECT()
        check(get_client(hwnd, c.byref(rect)))
        size = rect.right, rect.bottom
        assert size[0] >= 160 and size[1] >= 114, size

        def assert_owned():
            assert owned().get(SCENE) == hwnd, 'test window changed; refuse to send'
            active = win['open_input_desktop'](0, False, 1)
            check(active)
            try:
                assert desktop_name(active) == original, 'input desktop changed; refuse to send'
            finally:
                win['close_desktop'](active)

        def send(msg, wp=0, lp=0):
            assert_owned()
            check(win['send_message_timeout'](hwnd, msg, wp, lp, 2, 2000, c.byref(c.c_size_t())))

        def events(name):
            # A filtered batch can have no rows yet still advance over
            # publications from the other fixture observers.
            rows, cursor = [], 0
            for _ in range(16):
                page = rpc('runs.connect', {'type': 'probe.'+name, 'after': cursor})
                assert 'gap' not in page and page['cursor'] >= cursor, page
                rows.extend(row['payload'] for row in page['events'])
                if page['cursor'] == cursor:
                    return rows
                cursor = page['cursor']
            raise AssertionError('unexpected public replay volume for the private fixture')

        def await_pointer(phase, **fields):
            try:
                return base['wait'](lambda: [
                    row for row in events('pointer') if row['phase'] == phase and
                    all(row[k] == v for k, v in fields.items())
                ])
            except AssertionError as exc:
                variants = ('pointer', 'native-pointer') if native_pin else ('pointer',)
                raise AssertionError((phase, fields, {name: events(name) for name in variants})) from exc

        await_pointer('resize', width=size[0], height=size[1])

        def pos(x, y):
            return (x & 0xffff) | ((y & 0xffff) << 16)

        def mouse(msg, x, y, flags=0):
            send(msg, flags, pos(x, y))

        def wheel(msg, raw, x, y, buttons=0):
            screen = w.POINT(x, y)
            check(to_screen(hwnd, c.byref(screen)))
            mouse(msg, screen.x, screen.y, buttons | ((raw & 0xffff) << 16))

        def key(send_focused, vk, scan, *, extended=False, phase='down'):
            flags = (int(extended) << 24) | (scan << 16) | 1
            if phase in ('repeat', 'up'):
                flags |= 1 << 30
            if phase == 'up':
                flags |= 1 << 31
            send_focused(lambda: send(0x0101 if phase == 'up' else 0x0100, vk, flags))

        with focus_on_owned_window(win, hwnd, assert_owned) as (send_focused, lose_focus):
            mouse(0x0200, 34, 45)  # WM_MOUSEMOVE
            await_pointer('move', x=34, y=45)
            mouse(0x0201, 34, 45, 1)  # left down; MK_LBUTTON
            mouse(0x0204, 34, 45, 3)  # right down while left held
            await_pointer('down', button='right', buttons=3)
            mouse(0x0200, 87, 64, 3)
            wheel(0x020a, 60, 88, 66, 3)  # WM_MOUSEWHEEL
            wheel(0x020e, -240, 89, 68, 3)  # WM_MOUSEHWHEEL
            await_pointer('wheel', wheelX=-2)
            mouse(0x0205, 87, 64, 1)
            mouse(0x0202, 87, 64)
            # Drain each group before sending a new gesture; fixed ticks have
            # bounded callback/publication budgets, especially in mixed Runs.
            await_pointer('up', button='left')
            mouse(0x0201, 52, 73, 1)
            mouse(0x0202, 52, 73)
            await_pointer('click', x=52, y=73)
            mouse(0x0203, 53, 74, 1)  # WM_LBUTTONDBLCLK; OS timing detection is not exercised.
            mouse(0x0202, 53, 74)
            send(0x02a3)  # WM_MOUSELEAVE on the same target.
            def settled_pointer():
                rows = events('pointer')
                # TrackMouseEvent can emit leave early on an inactive desktop.
                return rows if any((r['phase'], r['x'], r['y']) == ('click', 53, 74) for r in rows) else None

            try:
                pointer = base['wait'](settled_pointer)
            except AssertionError as exc:
                observations = {'pointer': events('pointer')}
                if native_pin:
                    observations['native-pointer'] = events('native-pointer')
                raise AssertionError({name: [(r['phase'], r['x'], r['y']) for r in rows]
                                      for name, rows in observations.items()}) from exc
            assert all(row['surface'] == 'main' and (row['width'], row['height']) == size for row in pointer), pointer

            def has(phase, xy=None, **fields):
                assert any(row['phase'] == phase and (xy is None or (row['x'], row['y']) == xy) and
                           all(row[k] == v for k, v in fields.items()) for row in pointer), (phase, xy, fields, pointer)

            has('resize')
            has('enter', (34, 45))
            has('move', (34, 45))
            has('down', (34, 45), button='left', buttons=1)
            has('down', (34, 45), button='right', buttons=3)
            has('drag', (87, 64), buttons=3)
            has('wheel', (88, 66), wheelX=0, wheelY=.5)
            has('wheel', (89, 68), wheelX=-2, wheelY=0)
            has('up', (87, 64), button='right', buttons=1)
            has('up', (87, 64), button='left', buttons=0)
            has('click', (52, 73), button='left')
            has('doubleClick', (53, 74), button='left')
            has('leave')

            key(send_focused, 0x25, 0x4b, extended=True)
            key(send_focused, 0x25, 0x4b, extended=True, phase='repeat')
            key(send_focused, 0x25, 0x4b, extended=True, phase='up')
            base['wait'](lambda: any(row['phase'] == 'up' for row in events('exact')))
            key(send_focused, 0x41, 0x1e)
            key(send_focused, 0x25, 0x4b, extended=True)
            mouse(0x0201, 103, 90, 1)  # Hold a pointer button across the same focus loss.
            lose_focus()  # Win32 emits WM_KILLFOCUS; never send keys after that.
            base['wait'](lambda: sum(row['phase'] == 'cancel' for row in events('any')) >= 2)
            observed = {name: events(name) for name in ('exact', 'any', 'other')}
            for rows in observed.values():
                assert all(row['surface'] == 'main' and
                           row['code'] == {'ArrowLeft': 0x25, 'KeyA': 0x41}[row['key']]
                           for row in rows), rows
            actual = {name: [(row['key'], row['phase']) for row in rows] for name, rows in observed.items()}
            assert actual['exact'] == [('ArrowLeft', s) for s in ('down', 'repeat', 'up', 'down', 'cancel')], actual
            assert actual['any'][:5] == [('ArrowLeft', 'down'), ('ArrowLeft', 'repeat'), ('ArrowLeft', 'up'),
                                        ('KeyA', 'down'), ('ArrowLeft', 'down')], actual
            assert sorted(actual['any'][5:]) == [('ArrowLeft', 'cancel'), ('KeyA', 'cancel')], actual
            assert not actual['other'], actual
            base['wait'](lambda: any(row['phase'] == 'cancel' and row['button'] == 'left' and
                                     row['buttons'] == 0 and (row['x'], row['y']) == (103, 90)
                                     for row in events('pointer')))
        # Cause a real private HWND resize rather than fabricating WM_SIZE dimensions.
        outer = w.RECT()
        assert_owned()
        check(win['window_rect'](hwnd, c.byref(outer)))
        check(resize_native(hwnd, None, 0, 0, outer.right - outer.left + 24, outer.bottom - outer.top + 16,
                            0x16))  # SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE.
        new_size = size[0] + 24, size[1] + 16
        base['wait'](lambda: any(row['phase'] == 'resize' and (row['width'], row['height']) == new_size
                                 for row in events('pointer')))
        pointer = events('pointer')
        if native_pin:
            base['wait'](lambda: events('native-key') == observed['exact'] and events('native-pointer') == pointer)

        def hover(name, phase, point=None, *, after=0):
            return base['wait'](lambda: [
                r for r in events(name)[after:] if r['phase'] == phase and
                (point is None or (r['x'], r['y']) == point) and (r['width'], r['height']) == new_size
            ])

        hover('body', 'resize')
        hover('lid', 'resize')
        # New focus scope; the earlier raw keyboard and ABI parity assertions
        # intentionally ended before the component-specific trigger keys.
        with focus_on_owned_window(win, hwnd, assert_owned) as (send_focused, _):
            mouse(0x0200, *BODY_POINT)
            hover('body', 'enter', BODY_POINT)
            mouse(0x0200, *OVERLAP_POINT)
            hover('lid', 'enter', OVERLAP_POINT)
            # Hold capture on the body to retain the synthetic pointer position
            # on the inactive desktop while authored state changes.
            mouse(0x0201, *CAPTURE_POINT, 1)
            await_pointer('down', x=CAPTURE_POINT[0], y=CAPTURE_POINT[1], button='left', buttons=1)
            hover('body', 'enter', CAPTURE_POINT)

            def assert_captured():
                info = win['GuiInfo'](size=c.sizeof(win['GuiInfo']))
                check(win['get_info'](win['window_thread'](hwnd, None), c.byref(info)))
                assert info.capture == hwnd, 'component press did not capture on private Player HWND'

            send_focused(assert_captured)
            expected = ('leave', 'enter', 'leave', 'enter')
            body_start = len(events('body'))
            for step, phase in enumerate(expected, 1):
                # No move between capture and the four KeyC updates. KeyC only
                # calls the explicitly granted component.rect property.
                key(send_focused, 0x43, 0x2e)
                key(send_focused, 0x43, 0x2e, phase='up')
                base['wait'](lambda: len(events('rect')) >= step)
                assert events('rect')[step - 1] == {'step': step, 'accepted': True}, events('rect')
                hover('body', phase, CAPTURE_POINT, after=body_start + step - 1)
            stationary = events('body')[body_start:]
            assert [(r['phase'], r['x'], r['y']) for r in stationary] == [
                (phase, *CAPTURE_POINT) for phase in expected
            ], stationary
            mouse(0x0202, *CAPTURE_POINT)
            await_pointer('up', x=CAPTURE_POINT[0], y=CAPTURE_POINT[1], button='left', buttons=0)
        body, lid = events('body'), events('lid')
        for name, rows in [('body', body), ('lid', lid)]:
            assert all(r['component'] == name and r['surface'] == 'main' for r in rows), (name, rows)
        assert not any(r['phase'] == 'enter' and (r['x'], r['y']) == OVERLAP_POINT for r in body), body
        assert not any(r['phase'] == 'enter' and (r['x'], r['y']) == BODY_POINT for r in lid), lid
        assert not events('raw-leak'), 'unscoped raw pointer subscriber saw a component packet'
        assert_owned()
        print(json.dumps({'physicalClientPx': size, 'pointerPhases': sorted({r['phase'] for r in pointer}),
                          'keyboard': actual, 'native': bool(native_pin),
                          'componentHover': {'top': 'lid', 'resizedClientPx': new_size,
                                             'stationary': list(expected)},
                          'inputDesktopUnchanged': True, 'authorDenials': author_denials}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cli', type=Path)
    parser.add_argument('--native', action='store_true', help='also observe a test-only MSVC ABI 4 module in the disposable release')
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix='domiro-surface-input-') as directory:
        root = Path(directory)
        app, author_denials = prepare(cli, root)
        try:
            observe(app, author_denials, attach_native_control(app) if args.native else None)
        except Exception:
            log = root/'app.player.log'
            if log.exists():
                print(log.read_text(errors='replace'))
            raise


if __name__ == '__main__':
    main()
