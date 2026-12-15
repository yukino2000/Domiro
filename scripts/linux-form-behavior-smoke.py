#!/usr/bin/env python3
"""A private GTK entry event drives a packaged app program and opens a second window."""
import argparse, json, os, socket, subprocess as sp, sys, tempfile, time, uuid
from pathlib import Path

repo=Path(__file__).resolve().parents[1]

def until(f):
    end=time.monotonic()+6
    while time.monotonic()<end:
        if value:=f():return value
        time.sleep(.035)
    raise AssertionError('native observation timed out')

def main():
    p=argparse.ArgumentParser(description=__doc__)
    modes=p.add_mutually_exclusive_group(required=True)
    modes.add_argument('--prepare',type=Path)
    modes.add_argument('--app',type=Path,help='paired build of the prepared fixture')
    p.add_argument('--isolated-account',action='store_true');a=p.parse_args()
    if a.prepare:
        sys.path.insert(0,str(repo/'behavior-session/cost'))
        from committed_input_latency import fixture
        fixture(a.prepare,two_windows=True)
        return
    import pwd
    assert a.isolated_account and pwd.getpwuid(os.getuid()).pw_name=='domiroframeqa'
    if os.environ.get('DOMIRO_NOTE_XVFB') != str(os.getpid()):
        env={k:v for k,v in os.environ.items() if k not in ('DISPLAY','XAUTHORITY','WAYLAND_DISPLAY')}
        env.update(GDK_BACKEND='x11',GDK_SCALE='1',NO_AT_BRIDGE='1')
        sp.run(['xvfb-run','-a','-s','-screen 0 1280x800x24 -nolisten tcp','sh','-c',
                'export DOMIRO_NOTE_XVFB=$$; exec "$@"','sh',sys.executable,*sys.argv],env=env,check=True)
        return
    assert os.environ.get('DISPLAY') and os.environ.get('XAUTHORITY') and not os.environ.get('WAYLAND_DISPLAY')
    app=a.app.resolve(strict=True);player=app/'domiro-player';path=app/'app.manifest.json'
    manifest=json.loads(path.read_bytes())
    assert manifest['projectId']=='note.behavior.smoke' and 'behavior' in manifest
    def x(*args):return sp.check_output(['xdotool',*map(str,args)],timeout=4)
    def shown(title):return sp.run(['xdotool','search','--onlyvisible','--name','^'+title+'$'],capture_output=True,timeout=2).stdout.splitlines()
    with tempfile.TemporaryDirectory(prefix='domiro-event-ui-') as tmp:
        endpoint=Path(tmp)/'run.sock';rid=str(uuid.uuid4())
        def rpc(method,params=None):
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(3);sock.connect(str(endpoint))
                sock.sendall((json.dumps({'id':1,'runId':rid,'method':method,'params':params or {}})+'\n').encode())
                return json.loads(sock.makefile().readline())['result']
        with sp.Popen([player,'--run',rid,'--endpoint',endpoint,'--manifest',path]) as proc:
            try:
                until(endpoint.exists);rpc('actions.call',{'name':'open','arguments':{}})
                wid=until(lambda:shown('Domiro Event Entry'))[-1].decode()
                x('windowfocus',wid);x('mousemove','--window',wid,140,65,'click',1);x('type','actual input')
                assert not shown('Domiro Event Result') and not rpc('runs.connect',{'after':0})['events']
                x('key','Return');until(lambda:shown('Domiro Event Result'))
                rows=rpc('runs.connect',{'after':0})['events']
                assert [(r['type'],r['payload']) for r in rows]==[('note.accepted',{'text':'actual input'})],rows
                diagnostics=rpc('runs.watch',{'after':0})['events']
                assert [r['name'] for r in diagnostics if r['type']=='execution.accepted']==['open','ack']
                assert 'actual input' not in json.dumps(diagnostics)
                rpc('runs.stop');assert proc.wait(timeout=5)==0
            finally:
                if proc.poll() is None:proc.kill();proc.wait()
        print('GTK Enter → packaged program → public note + declared ack action → second native GTK window; raw draft never published.')

if __name__=='__main__':main()
