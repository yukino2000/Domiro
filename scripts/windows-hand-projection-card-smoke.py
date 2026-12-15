# SPDX-License-Identifier: MIT
"""Run a source-free hand-projection card release on a never-switched desktop.

Build hand-projection-card-project.ts using a matched CLI; supply its manifest
digest to identify the fixture. Native messages target only owned fixture
Edit/Button HWNDs; no global input, desktop switches or installation.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
import math
from pathlib import Path
import runpy
import time


win = runpy.run_path(str(Path(__file__).with_name('windows-card-smoke.py')))
private_run, wait, invoke, terminal = (win[key] for key in ('private_run', 'wait', 'invoke', 'terminal'))
u, dip, rectangle = (win[key] for key in ('u', 'dip', 'rectangle'))


def observe(app, digest):
    with private_run(app, kind='script', manifest_sha=digest) as (rpc, owned, status):
        parent = wait(lambda: owned().get('Domiro.Player.Scene'))
        find_panel = lambda: u.FindWindowExW(parent, None, 'Domiro.NativePanel', None)
        visible = lambda: bool((p := find_panel()) and u.IsWindowVisible(p))

        def events(kind):
            return [row['payload'] for row in rpc('runs.connect', {'after': 0, 'type': kind})['events']]

        def position():
            p = find_panel()
            assert p and u.GetParent(p) == parent
            left, top, width, height = rectangle(p)
            origin = w.POINT()
            assert u.ClientToScreen(parent, c.byref(origin))
            return left-origin.x, top-origin.y, width, height

        panel_size = w.RECT()
        assert u.GetClientRect(parent, c.byref(panel_size))
        client = (panel_size.right, panel_size.bottom)
        assert client == tuple(dip(parent, n) for n in (640, 460)), client
        rest = tuple(dip(parent, n) for n in (36, 308, 240, 124))
        assert not visible() and not events('dispatch.anchor')
        chat = {'heading': 'Conversation', 'body': 'Courier: I will check the fixture'}
        result = {'heading': 'Task result', 'body': 'Fixture checked: 2 positions'}

        aborted = invoke(rpc, 'open_chat', chat, wait_for_terminal=False)
        assert rpc('actions.cancel', {'executionId': aborted['executionId']})['state'] == 'cancelled'
        time.sleep(.8)
        assert not visible() and not events('dispatch.anchor'), 'cancelled pose leaked an anchor'

        def play(tool, content, mode, sign, camera_x, count):
            entered = time.monotonic()
            row = invoke(rpc, tool, content, wait_for_terminal=False)
            while time.monotonic() - entered < .5:
                assert len(events('dispatch.anchor')) == count, 'card anchored before the real clip marker'
                if count == 0:
                    assert not visible(), 'panel shown before the real clip marker'
                else:
                    assert position() == rest, 'retained panel moved before the real clip marker'
                time.sleep(.025)
            done = terminal(rpc, row)
            assert done['state'] == 'succeeded' and time.monotonic() - entered >= .61, done
            def next_anchor():
                rows = events('dispatch.anchor')
                return rows if len(rows) > count else None

            rows = wait(next_anchor)
            assert len(rows) == count+1, rows
            anchor = rows[-1]
            # Independent world→DIP oracle. The elbow at world x=1 rotates ±45°;
            # wrist x=1 in elbow space, plus hand-local projection offset x=.15.
            unit = 460/4
            expected_x = 320 + (1 + 1.15/math.sqrt(2) - camera_x)*unit
            expected_y = 230 - sign*(1.15/math.sqrt(2))*unit
            assert anchor['mode'] == mode and 0 < anchor['depth'] < 1, anchor
            assert abs(anchor['x']-expected_x) < .12 and abs(anchor['y']-expected_y) < .12, (anchor, expected_x, expected_y)
            expected = (dip(parent, math.floor(expected_x+12+.5)),
                        dip(parent, math.floor(expected_y-62+.5)), *rest[2:])

            def at_anchor():
                box = position()
                return box if visible() and all(abs(a-b) <= 1 for a,b in zip(box, expected)) else None

            start = wait(at_anchor)
            assert start != rest and visible()
            p = find_panel()
            title = wait(lambda: u.FindWindowExW(p, None, 'STATIC', content['heading']))
            body = wait(lambda: u.FindWindowExW(p, None, 'STATIC', content['body']))

            def in_flight():
                box = position()
                return box if all(min(a,b)+1 < x < max(a,b)-1 for a,b,x in zip(start[:2],rest[:2],box[:2])) else None

            middle = wait(in_flight)
            wait(lambda: position() == rest)
            return p, title, body, {'anchorDip': anchor, 'startPx': start, 'midPx': middle, 'restPx': rest}

        panel, heading, body, first = play('open_chat', chat, 'conversation', 1, 2, 0)
        edit = wait(lambda: u.FindWindowExW(panel, None, 'EDIT', None))
        accept = wait(lambda: u.FindWindowExW(panel, None, 'BUTTON', 'Accept'))
        # BM_CLICK / WM_SETTEXT on test-owned standard controls: native handlers, not system input routing.
        u.SendMessageW(accept, 0x00f5, 0, 0)
        assert not events('dispatch.accepted')
        draft = 'Reviewed on the same retained control'
        buf = c.create_unicode_buffer(draft)
        u.SendMessageW(edit, 0x000c, 0, c.addressof(buf))
        assert invoke(rpc, 'reframe')['state'] == 'succeeded'
        camera_only = play('open_chat', chat, 'conversation', 1, 3, 1)
        assert camera_only[:3] == (panel, heading, body)
        assert abs(first['anchorDip']['x']-camera_only[3]['anchorDip']['x']-115) < .12
        assert first['anchorDip']['y'] == camera_only[3]['anchorDip']['y']
        swapped = play('show_result', result, 'result', -1, 3, 2)
        assert swapped[:3] == (panel, heading, body) and find_panel() == panel
        assert u.FindWindowExW(panel, None, 'EDIT', None) == edit
        assert u.FindWindowExW(panel, None, 'BUTTON', 'Accept') == accept
        buffer = c.create_unicode_buffer(128)
        assert u.SendMessageW(edit, 0x000d, len(buffer), c.addressof(buffer)) == len(draft) and buffer.value == draft
        assert not events('dispatch.accepted'), 'a retained edit was published when not submitted'
        u.SendMessageW(accept, 0x00f5, 0, 0)
        assert wait(lambda: events('dispatch.accepted')) == [{'text': draft}]
        wait(lambda: u.SendMessageW(edit, 0x000d, len(buffer), c.addressof(buffer)) == 0)
        summary = {'revision': status['loadedRevision'], 'playerSha256': hashlib.sha256((app/'domiro-player.exe').read_bytes()).hexdigest(),
                   'manifestSha256': digest, 'cancelledBeforeMarker': True, 'retainedNativeControls': True,
                   'inputDesktopUnchanged': True, 'front': first, 'cameraOnly': camera_only[3], 'handOnly': swapped[3],
                   'submitted': draft, 'scope': 'native child geometry and direct test-owned HWND messages; no OS input routing or scanout'}
    print(json.dumps(summary, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('app', type=Path)
    parser.add_argument('manifest_sha')
    args = parser.parse_args()
    observe(args.app, args.manifest_sha)
