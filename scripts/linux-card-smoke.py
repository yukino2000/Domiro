"""Marker-gated viewport-local cards, native GTK scrolling and program submissions on private Xvfb."""
import argparse, json, os, runpy, socket, subprocess as sp, tempfile, time, uuid
from pathlib import Path
import sys


def issue_ticket(cli, rid, session, path):
    # The disposable QA operator reviews and types confirmation independently.
    # Ticket bytes stay in this process and are never passed in argv.
    import hashlib
    grant=[str(cli),'events','grant','--run',rid,'--permission','card.read','--session',session,'--output',str(path)]
    sp.run(grant,check=True,timeout=120)
    token=path.read_text('ascii').rstrip('\n')
    return token, hashlib.sha256(token.encode('ascii')).hexdigest()[:32]


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cli',type=Path,help='paired Domiro CLI (for scoped ticket operations)')
    parser.add_argument('--result-app',type=Path,required=True,help='already authorized, built result card')
    parser.add_argument('--conversation-app',type=Path,required=True,help='already authorized, built conversation card')
    parser.add_argument('--isolated',action='store_true',required=True)
    parser.add_argument('--scoped-disposable-account',action='store_true',help='exercise ticket grant/revoke in a disposable Linux container user only')
    args=parser.parse_args()
    if args.scoped_disposable_account and not Path('/.dockerenv').exists():
        raise SystemExit('scoped grant scenario requires a disposable container account')
    # Always create a private server before sending test input.
    if os.geteuid()==0:raise SystemExit('run as a non-root user')
    if os.environ.get('DOMIRO_CARD_CHILD')!=str(os.getpid()):
        env={k:v for k,v in os.environ.items() if k not in ('DISPLAY','WAYLAND_DISPLAY','XAUTHORITY')}
        env.update(GDK_BACKEND='x11',GDK_SCALE='1',GTK_THEME='Adwaita',GTK_IM_MODULE='gtk-im-context-simple',NO_AT_BRIDGE='1')
        sp.run(['xvfb-run','-a','-s','-screen 0 1280x800x24 -nolisten tcp','sh','-c',
                'export DOMIRO_CARD_CHILD=$$; exec "$@"','sh',sys.executable,*sys.argv],env=env,check=True)
        return
    repo=Path(__file__).resolve().parents[1]
    Screen=runpy.run_path(str(repo/'behavior-session/cost/panel_latency.py'))['Screen']
    def x(*values):return sp.check_output(['xdotool',*map(str,values)],timeout=4)
    def until(f):
        end=time.monotonic()+6
        while time.monotonic()<end:
            if v:=f():return v
            time.sleep(.04)
        raise AssertionError('GTK acceptance timed out')
    with tempfile.TemporaryDirectory(prefix='dc-') as temp:
        for variant,action,event,app in [('result','deliver_result','result.comment',args.result_app),
                                         ('conversation','open_conversation','conversation.submitted',args.conversation_app)]:
            app=app.resolve(strict=True);manifest=app/'app.manifest.json'
            release=json.loads(manifest.read_bytes())
            assert 'behavior' in release and 'nativeFrame' not in release
            own,=[row for row in release['events'] if row['type']==event]
            assert own['publisher']=={'program':'cardInput'},own
            expected={'permission':'card.read','session':variant} if args.scoped_disposable_account else 'current-user'
            assert own['scope']==expected,(own,expected)
            rid=str(uuid.uuid4());sock=Path(temp)/(variant+'.sock')
            proc=sp.Popen([app/'domiro-player','--manifest',manifest,'--run',rid,'--endpoint',sock])
            def rpc(method,params=None):
                with socket.socket(socket.AF_UNIX) as conn:
                    conn.settimeout(3);conn.connect(str(sock));conn.sendall((json.dumps({'runId':rid,'id':1,'method':method,'params':params or {}})+'\n').encode());return json.loads(conn.makefile().readline())['result']
            def call(name,arguments=None):return rpc('actions.call',{'name':name,'arguments':arguments or {}})
            def reveal():
                execution=call(action)['executionId']
                def status():
                    value=rpc('actions.status',{'executionId':execution})
                    if value['state'] in ('failed','cancelled'):raise AssertionError(value)
                    return value['state']=='succeeded'
                until(status)
            def scene_window():
                hits=sp.run(['xdotool','search','--all','--onlyvisible','--pid',str(proc.pid),'--name','^Domiro$'],
                            capture_output=True,text=True,timeout=4)
                if hits.returncode==1:return None
                hits.check_returncode()
                wid,=hits.stdout.split()
                return wid
            tickets={};ids=[]
            def watch(after,session=None):
                params={'after':after}
                if session is not None:params['ticket']=tickets[session]
                return rpc('runs.connect',params)['events']
            screen=None
            try:
                until(sock.exists);assert rpc('runs.status')['kind']=='desktop'
                if args.scoped_disposable_account:
                    for session in [variant,'other']:
                        ticket,id_=issue_ticket(args.cli,rid,session,Path(temp)/(variant+'-'+session+'.ticket'))
                        ids.append(id_);tickets[session]=ticket
                wid=until(scene_window)
                screen=Screen()
                x0,y0,_,_=screen.bounds(int(wid))
                # The edit's left interior at its authored rest allocation. It
                # cannot be lit by the card while the +110 DIP entrance begins.
                def pixels():return screen.pixels((x0+38,y0+210,8,14))
                hidden=pixels()
                for index in range(12):
                    call('put_record',{'key':f'row-{index}','text':f'Record {index}'})
                call('put_record',{'key':'row-11','text':'Retained newest text'})
                assert pixels()==hidden
                reveal()
                until(lambda:pixels()!=hidden)  # Native placement, not an action ACK.
                # Capture records only (not the scene, editor or caret). A
                # real wheel scroll must change the painted native viewport.
                records=(x0+35,y0+73,370,104)
                x('mousemove','--window',wid,170,120)
                bottom=screen.pixels(records)
                x('click','--repeat',10,4)
                until(lambda:screen.pixels(records)!=bottom)
                x('click','--repeat',10,5)
                until(lambda:screen.pixels(records)==bottom)
                x('windowfocus',wid)
                x('mousemove','--window',wid,88,220,'click',1)
                reader=variant if tickets else None
                x('key','Return')  # Empty program submission is refused.
                x('key','ctrl+shift+u','4','e','2','d','Return')  # Confirm 中 in GTK IME, not the program.
                assert not watch(0,reader), 'IME confirmation or invalid submission leaked a public event'
                x('type',' '+variant);x('key','Return')
                rows=until(lambda:watch(0,reader));assert [(e['type'],e['payload']) for e in rows]==[(event,{'text':'中 '+variant})]
                first=rows[0]
                if tickets:
                    assert not watch(0) and [(e['type'],e['payload']) for e in watch(0,'other')]==[('other.ready',{'state':'ready'})]
                call('hide_card');until(lambda:pixels()==hidden);reveal();until(lambda:pixels()!=hidden)
                assert scene_window()==wid
                x('mousemove','--window',wid,88,220,'click',1);x('key','ctrl+a');x('type','reopened')
                x('mousemove','--window',wid,387,220,'click',1)
                rows=until(lambda:watch(first['seq'],reader));assert [(e['type'],e['payload']) for e in rows]==[(event,{'text':'reopened'})]
                second=rows[0]
                assert first['eventId']!=second['eventId']
                assert [e['eventId'] for e in watch(0,reader)]==[first['eventId'],second['eventId']]
                if tickets:
                    assert not watch(0) and all(e['type']=='other.ready' for e in watch(0,'other'))
                rpc('runs.stop');assert proc.wait(timeout=5)==0;print(variant,event,'IME confirm private; keyboard and mouse commits replayed by ID',flush=True)
            finally:
                if screen:screen.close(screen.display)
                if proc.poll() is None:proc.kill();proc.wait()
                for id_ in ids:sp.run([args.cli,'events','revoke','--run',rid,'--grant-id',id_],check=True,stdout=sp.DEVNULL)

if __name__=='__main__':main()
