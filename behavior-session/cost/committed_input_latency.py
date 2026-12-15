#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run inside the offline clean-behavior consumer; see committed-input.Dockerfile."""
import argparse
from contextlib import contextmanager
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess as sp
import sys
import tempfile
from time import get_clock_info, monotonic_ns, sleep

from panel_latency import NS, Run, Screen, distribution, need, process_counters, until

MARKER = 'DOMIRO_COMMITTED_XVFB'
TITLE = 'Committed input benchmark'
DRAFTS = ('firstnote', 'secondnote')
OUTPUTS = ('MMMMMMMMMMMMMMMM', 'iiiiiiiiiiiiiiii')
DT = .05


def encode(doc):
    return json.dumps(doc, separators=(',', ':')).encode('utf8')


def digest(data):
    return hashlib.sha256(data).hexdigest()


def fixture(directory, *, two_windows=False):
    directory.mkdir()
    def write(name, doc): (directory/name).write_bytes(encode(doc))
    panel = {'id':'entry','title':TITLE,'root':{'id':'body','type':'column',
        'style':{'padding':8,'gap':12},'children':[
            {'id':'heading','type':'text','label':'Commit a note with Enter','style':{'height':30}},
            {'id':'note','type':'textInput','label':'Draft','style':{'height':40}},
            {'id':'result','type':'text','label':'Ready','style':{'height':36}}
        ]}}
    if two_windows:
        panel['title']='Domiro Event Entry'
        write('result.panel.json',{'id':'result','title':'Domiro Event Result','root':{'id':'body','type':'column',
            'children':[{'id':'message','type':'text','label':'Recorded','style':{'height':40}}]}})
    write('entry.panel.json',panel)
    write('stage.scene.json',{'format':'domiro.scene/1','instances':[{'id':'triangle','model':'triangle.model.json'}]})
    write('triangle.model.json',{'format':'domiro.model/1','meshes':['triangle.mesh.json']})
    write('triangle.mesh.json',{'format':'domiro.mesh/1','vertices':[
        {'id':str(i),'position':p} for i,p in enumerate([[0,0,0],[1,0,0],[0,1,0]])],
        'faces':[{'id':'front','corners':[{'vertex':str(i),'uv':[0,0]} for i in range(3)]}]})
    empty = {'type':'object','properties':{},'additionalProperties':False}
    payload = {'type':'object','properties':{'text':{'type':'string'}},
               'required':['text'],'additionalProperties':False}
    tools = [{'name':name,'action':name,'description':name,'inputSchema':schema}
             for name,schema in [('open',empty),('ack',payload)]]
    for tool in tools:
        name=tool['action']
        children=[{'op':'emit','marker':'apply'}]
        if two_windows and name=='ack':children.append({'op':'emit','marker':'show'})
        write(name+'.action.json',{'format':'domiro.action/1','id':name,
              'plan':{'lane':'foreground','channels':[],'root':{'op':'sequence','children':children}}})
    program='commitNote'
    target={'panel':'entry','node':'note','property':'text'}
    values={'actual input':'actual input'} if two_windows else dict(zip(DRAFTS,OUTPUTS))
    source = ("(self, refs) => ({onEvent(scene,{type,data}) {"
              "if(type!=='entry.submit'||data.panel!=='entry'||data.node!=='note')return;"
              f"const target={json.dumps(target)},values={json.dumps(values)};"
              "const text=scene.property.get(target);"
              "if(Object.hasOwn(values,text)&&scene.event.publish('note.accepted',{text}))"
              "scene.callAction('ack',{text:values[text]});}})")
    (directory/'commit.js').write_text(source,encoding='utf8')
    project_id='note.behavior.smoke' if two_windows else 'b03.committed-input'
    panels=[{'id':'entry','source':'entry.panel.json'}]
    if two_windows:panels.append({'id':'result','source':'result.panel.json'})
    write('domiro.project.json',{'format':'domiro.project/1','application':{'id':project_id,'entryScene':'stage.scene.json'},
          'actions':{'sources':[t['action']+'.action.json' for t in tools]},'mcp':{'tools':tools},
          'ui':{'panels':panels},
          'events':{'public':[{'type':'note.accepted','description':'Program-accepted note','visibility':'public',
                     'scope':'current-user','publisher':{'program':program},'payloadSchema':payload}]},
          'presentation':{'bindings':[
              {'action':'open','marker':'apply','op':'panel.show','panel':'entry'},
              {'action':'ack','marker':'apply','op':'panel.update','panel':'entry',
               'mutation':'setText','target':'result','textArg':'text'},
              *([{'action':'ack','marker':'show','op':'panel.show','panel':'result'}] if two_windows else [])]},
          'behaviors':{'fixedStep':{'dt':DT,'steps':2},'modules':[{'program':program,'module':'commit.js','capabilities':{
              'actions':['ack'],'localEvents':[{'panel':'entry','node':'note','type':'entry.submit'}],
              'properties':[{'target':target,'access':'read'}]}}]}})


class Keyboard:
    def __init__(self, screen, path):
        x, xt = c.CDLL('libX11.so.6'), c.CDLL(path)
        p, w, i = c.c_void_p, c.c_ulong, c.c_int

        def bind(lib, name, ret, *args):
            method = getattr(lib, name)
            method.restype, method.argtypes = ret, args
            return method

        self.d = screen.display
        self.sync = bind(x, 'XSync', i, p, i)
        self.flush = bind(x, 'XFlush', i, p)
        self.focus = bind(x, 'XSetInputFocus', i, p, w, i, w)
        self.symbol = bind(x, 'XStringToKeysym', w, c.c_char_p)
        self.code = bind(x, 'XKeysymToKeycode', c.c_ubyte, p, w)
        self.fake = bind(xt, 'XTestFakeKeyEvent', i, p, c.c_uint, i, w)
        self.buttons = bind(xt, 'XTestFakeButtonEvent', i, p, c.c_uint, i, w)
        self.move = bind(xt, 'XTestFakeMotionEvent', i, p, i, i, i, w)
        query = bind(xt, 'XTestQueryExtension', i, p, *([c.POINTER(i)]*4))
        need(query(self.d, *(c.byref(i()) for _ in range(4))), 'private Xvfb lacks XTEST')
        self.keys = {key: self.code(self.d, self.symbol(key.encode('ascii')))
                     for key in {*''.join(DRAFTS), 'a', 'Control_L', 'Return'}}
        need(all(self.keys.values()), 'missing fixture keycodes')

    def select_entry(self, window, x, y):
        self.focus(self.d, window, 2, 0)
        self.move(self.d, 0, x, y, 0)
        self.buttons(self.d, 1, 1, 0)
        self.buttons(self.d, 1, 0, 0)
        self.sync(self.d, 0)
        sleep(.05)

    def key(self, name, down):
        need(self.fake(self.d, self.keys[name], down, 0), 'XTEST send failed')

    def fill(self, text):
        self.key('Control_L', 1)
        self.key('a', 1)
        self.key('a', 0)
        self.key('Control_L', 0)
        for key in text:
            self.key(key, 1)
            self.key(key, 0)
        self.sync(self.d, 0)
        sleep(.02)

    def submit(self):
        self.key('Return', 1)
        self.key('Return', 0)
        self.flush(self.d)


@contextmanager
def player(app, root):
    endpoint = root/'endpoint'
    endpoint.mkdir(mode=0o700, exist_ok=True)
    run = Run(app, endpoint, dict(os.environ))
    try:
        def ready():
            need(run.proc.poll() is None, run.log.read_text(errors='replace'))
            return True if run.endpoint.exists() else None
        until(ready, 'isolated Run did not bind')
        yield run
        run.rpc('runs.stop')
        need(run.proc.wait(timeout=6) == 0 and not run.endpoint.exists(), 'Run failed to stop and remove socket')
    finally:
        if run.proc.poll() is None:
            run.proc.kill()
            run.proc.wait(timeout=5)


def calibrate(screen, run, box):
    templates = []
    before = screen.pixels(box)
    for text in OUTPUTS:
        run.call('ack', {'text': text})
        def changed():
            result = screen.pixels(box)
            return result if result != before else None
        before = until(changed, 'declared SetText did not change painted label')
        sleep(.05)
        need(before == screen.pixels(box), 'unstable calibration box')
        templates.append(before)
    x, y, w, h = box
    diff = [i for i in range(w*h) if templates[0][4*i:4*i+4] != templates[1][4*i:4*i+4]]
    need(len(diff) >= 30, 'expected distinguishable painted glyphs')
    left, right = min(i%w for i in diff), 1+max(i%w for i in diff)
    top, bottom = min(i//w for i in diff), 1+max(i//w for i in diff)
    need(bottom-top < 30, 'not a single painted label line')
    roi = (x+left, y+top, right-left, bottom-top)
    crops = [b''.join(img[4*(r*w+left):4*(r*w+right)] for r in range(top,bottom)) for img in templates]
    need(screen.pixels(roi) == crops[1], 'initial visible label mismatch')
    return roi, crops, len(diff)


def capture(screen, roi, expected, start, interval):
    prior = start
    n = 0
    while monotonic_ns() - start < 3*NS:
        began = monotonic_ns()
        img = screen.pixels(roi)
        seen = monotonic_ns()
        n += 1
        if img == expected:
            return {'firstMatchingPixelsNs': seen-start, 'observationBracketNs': seen-prior,
                    'finalReadbackNs': seen-began, 'captures': n}
        prior = began  # conservative bound includes the last negative round trip
        pause = began+interval-monotonic_ns()
        if pause > 0:
            sleep(pause/NS)
    raise RuntimeError('expected committed label glyphs did not paint')


def events(run, method, after=None):
    reply = run.rpc(method, {} if after is None else {'after': after})
    need('gap' not in reply, f'{method} observer lost history')
    return reply['cursor'], reply['events']


def phase(screen, run, keyboard, roi, templates, a, form):
    # Both phases begin with the second template painted, regardless of warmup count.
    run.call('ack', {'text': OUTPUTS[1]})
    until(lambda: True if screen.pixels(roi) == templates[1] else None, 'phase baseline not painted')
    cursor, _ = events(run, 'runs.connect')
    diag, _ = events(run, 'runs.watch')
    before = None
    samples, private = [], []
    start_tick = end_tick = None
    scope = 'GTK XTEST Return delivery' if form else 'local Unix actions.call send start, connected socket'
    for i in range(a.warmup+a.samples):
        index = i%2
        if i == a.warmup:
            status = run.rpc('runs.status')
            start_tick = status.get('behavior', {}).get('ticks')
            before = process_counters(run.proc.pid)
            private.append(before[1])
            phase_start = monotonic_ns()
        if form:
            keyboard.fill(DRAFTS[index])
            pending, rows = events(run, 'runs.connect', cursor)
            need(pending == cursor and not rows, 'draft appeared before submit')
        need(screen.pixels(roi) == templates[1-index], 'draft changed output or starting template mismatch')
        if form:
            start = monotonic_ns()
            keyboard.submit()
            sample = capture(screen, roi, templates[index], start, a.poll_us*1000)
            cursor, rows = events(run, 'runs.connect', cursor)
            need(len(rows) == 1 and rows[0]['type'] == 'note.accepted' and rows[0]['payload'] == {'text': DRAFTS[index]},
                 f'wrong committed projection: {rows}')
        else:
            packet = run.request('actions.call', {'name': 'ack', 'arguments': {'text': OUTPUTS[index]}})
            with run.connect() as connection:
                start = monotonic_ns()
                connection.sendall(packet)
                with connection.makefile('rb') as stream:
                    reply = stream.readline(128*1024)
                    accepted = monotonic_ns()
                need(run.result(reply)['executionId'], 'missing declared action acceptance')
                sample = capture(screen, roi, templates[index], start, a.poll_us*1000)
                sample['ipcAcceptanceNs'] = accepted-start
        diag, logs = events(run, 'runs.watch', diag)
        need([r['name'] for r in logs if r['type'] == 'execution.accepted'] == ['ack'],
             'expected exactly one declared action accepted for this sample')
        rendered = json.dumps(logs)
        need(not any(text in rendered for text in (*DRAFTS, *OUTPUTS)), 'diagnostic leaked text')
        if i >= a.warmup:
            samples.append(sample)
            private.append(process_counters(run.proc.pid)[1])
    status = run.rpc('runs.status')
    end_tick = status.get('behavior', {}).get('ticks')
    end_cpu, last_private = process_counters(run.proc.pid)
    wall = monotonic_ns()-phase_start
    clock_ticks = os.sysconf('SC_CLK_TCK')
    cpu_ticks = end_cpu-before[0]
    fixed = end_tick-start_tick if isinstance(end_tick, int) and isinstance(start_tick, int) else None
    return {'boundary': scope, 'samples': samples,
            'distributionNs': {k: distribution([s[k] for s in samples]) for k in samples[0] if k != 'captures'},
            'confirmedProjectedEvents': len(samples) if form else 0, 'confirmedAcceptedActions': len(samples),
            'fixtureJsCallActionInvocations': len(samples) if form else 0,
            'processCpu': {'osTicks': cpu_ticks, 'osTicksPerSecond': clock_ticks, 'windowNs': wall,
                           'playerCpuNsPerSample': cpu_ticks*NS/(clock_ticks*len(samples)), 'observedFixedTicks': fixed,
                           'playerCpuNsPerFixedTick': cpu_ticks*NS/(clock_ticks*fixed) if fixed else None},
            'sampledPeakPrivateBytes': max(*private, last_private), 'privateSampleCount': len(private)+1}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--samples', type=int, default=120)
    p.add_argument('--warmup', type=int, default=20)
    p.add_argument('--poll-us', type=int, default=500)
    mode=p.add_mutually_exclusive_group(required=True)
    mode.add_argument('--prepare',type=Path,help='generate author source without building')
    mode.add_argument('--app',type=Path,help='built benchmark app in this disposable consumer')
    a = p.parse_args()
    if a.prepare:
        fixture(a.prepare)
        return
    import pwd
    need(Path('/.dockerenv').is_file() and os.getuid() == 2101 and pwd.getpwuid(2101).pw_name == 'domirodelivered',
         'use the disposable non-root clean consumer image')
    need({f.name for f in Path('/sys/class/net').iterdir()} == {'lo'}, 'explicitly run with --network none')
    need(100 <= a.samples <= 200 and 6 <= a.warmup <= 30 and 100 <= a.poll_us <= 5000, 'invalid sample bounds')
    if os.environ.get(MARKER) != str(os.getpid()):
        env = {k: v for k, v in os.environ.items() if k not in (MARKER,'DISPLAY','XAUTHORITY','WAYLAND_DISPLAY')}
        env.update(GDK_BACKEND='x11', GDK_SCALE='1', GDK_DPI_SCALE='1', NO_AT_BRIDGE='1', PYTHONDONTWRITEBYTECODE='1')
        sp.run(['xvfb-run','-a','-s','-screen 0 1280x800x24 -nolisten tcp','sh','-c',
                f'export {MARKER}=$$; exec "$@"','sh',sys.executable,*sys.argv],env=env,check=True,timeout=120)
        return
    need(os.environ.get('DISPLAY') and os.environ.get('XAUTHORITY') and not os.environ.get('WAYLAND_DISPLAY'),
         'private Xvfb environment missing')
    app=a.app.resolve(strict=True)
    manifest=app/'app.manifest.json'
    manifest_sha=digest(manifest.read_bytes())
    release=json.loads(manifest.read_bytes())
    need(release['projectId']=='b03.committed-input','not the benchmark release')
    source_sha=release['behavior']['sha256']
    exe=app/'domiro-player'
    sp.run([exe,'--check-manifest',manifest],check=True,capture_output=True,timeout=6)
    with tempfile.TemporaryDirectory(prefix='domiro-commit-cost-') as tmp:
        root=Path(tmp)
        screen=Screen()
        try:
            with player(app,root) as run:
                run.call('open')
                window=until(lambda:screen.window(TITLE),'benchmark panel not rendered')
                bounds=screen.bounds(window)
                x,y,w,h=bounds
                need(w>=400 and h>=150,'unexpected work-note layout size')
                roi,templates,diff=calibrate(screen,run,(x+8,y+98,w-16,58))
                keyboard=Keyboard(screen,'/opt/acceptance/libXtst.so.6')
                keyboard.select_entry(window,x+140,y+65)
                baseline=phase(screen,run,keyboard,roi,templates,a,False)
                committed=phase(screen,run,keyboard,roi,templates,a,True)
                need(screen.window(TITLE)==window and screen.bounds(window)==bounds,'measured window moved or was recreated')
        finally:
            screen.close(screen.display)
        print(json.dumps({'format':'domiro.behavior.committed-input-latency/1','platform':platform.platform(),
                          'display':'private Xvfb GTK X11, offline disposable account','manifestSha256':manifest_sha,
                          'sourceDocumentSha256':source_sha,'validation':'static package integrity check before direct execution',
                          'clock':{'implementation':get_clock_info('monotonic').implementation,
                                   'resolutionNs':get_clock_info('monotonic').resolution*NS},
                          'warmupPerPhase':a.warmup,'capturePollTargetUs':a.poll_us,'configuredFixedStepSeconds':DT,
                          'roi':{'rootRect':roi,'changedPixels':diff},'direct':baseline,'committed':committed,
                          'limits':['same Run, no application or renderer instrumentation; direct first, committed second',
                                    'root readback cadence included, no photon timing or physical input',
                                    'direct mode reads acceptance before pixels; form projection/diagnostic RPC only outside timed window',
                                    'CPU is whole player process across phase including draft preparation and verification IPC; not JS-only',
                                    'sampled resident private bytes, not continuous peak; /proc/PID/smaps_rollup Private_Clean+Private_Dirty+Private_Hugetlb',
                                    'JS callAction count inferred from sole verified fixture call and matching accepted actions, not full boundary telemetry',
                                    'no JS per-item vs batch scene traffic in this form workload; separate B03 fixed-step cost harness']},separators=(',',':')))


if __name__ == '__main__':
    main()
