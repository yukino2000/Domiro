"""Verify marker-gated, viewport-local property motion and native forms on private Win32.

Pass --cli for the exact candidate bundle. The marker cues authored DIP
keys; it does not track live bones. Observe motion before waiting for completion.
"""
import ctypes as c
from ctypes import wintypes as w
import argparse, hashlib, json, msvcrt, os, runpy, shutil, subprocess as sp, tempfile, time, uuid
from contextlib import contextmanager
from pathlib import Path

root = Path(__file__).resolve().parents[1]
cli = root/'dist/domiro.exe'
stage_cli = root/'dist/generic-authoring-bin/domiro.exe'
u = c.windll.user32
u.SetProcessDpiAwarenessContext.argtypes=(c.c_void_p,)
if not u.SetProcessDpiAwarenessContext(-4):u.SetProcessDPIAware()
u.GetWindowThreadProcessId.argtypes = (w.HWND,c.POINTER(w.DWORD))
u.GetWindowRect.argtypes = (w.HWND,c.POINTER(w.RECT))
u.ClientToScreen.argtypes = (w.HWND,c.POINTER(w.POINT))
u.GetClientRect.argtypes=(w.HWND,c.POINTER(w.RECT))
u.GetParent.argtypes=(w.HWND,);u.GetParent.restype=w.HWND
u.GetDpiForWindow.argtypes = (w.HWND,)
u.GetDpiForWindow.restype = w.UINT
u.IsWindowVisible.argtypes = (w.HWND,)
u.FindWindowExW.argtypes = (w.HWND,w.HWND,w.LPCWSTR,w.LPCWSTR)
u.FindWindowExW.restype = w.HWND
u.SendMessageW.argtypes = (w.HWND,w.UINT,w.WPARAM,w.LPARAM)
u.SendMessageW.restype = w.LPARAM

def command(*args):
    return json.loads(sp.check_output([cli,*map(str,args)],timeout=45))

def wait(read):
    end=time.monotonic()+8
    while time.monotonic()<end:
        value=read()
        if value:return value
        time.sleep(.03)
    raise AssertionError('native observation timed out')

def window(pid):
    h=None
    while True:
        h=u.FindWindowExW(None,h,'Domiro.Player.Scene',None)
        if not h:return None
        owner=w.DWORD();u.GetWindowThreadProcessId(h,c.byref(owner))
        if owner.value==pid:return h

@contextmanager
def private_run(app, *, force_gl=False, kind='data', manifest_sha=None):
    app=app.resolve(strict=True)
    manifest=app/'app.manifest.json'
    manifest_bytes=manifest.read_bytes()
    release=json.loads(manifest_bytes)
    if manifest_sha is not None:
        assert hashlib.sha256(manifest_bytes).hexdigest()==manifest_sha, 'unexpected fixture manifest'
    assert 'shaderPrograms' not in release, 'expected a fixture without authored shaders'
    if kind=='script':
        assert 'behavior' in release and 'nativeFrame' not in release, 'expected a script-only release'
    elif kind=='native':
        assert 'nativeFrame' in release, 'expected a native or mixed release'
    else:
        assert kind=='data' and 'behavior' not in release and 'nativeFrame' not in release, 'expected a data-only release'
    # Reuse Win32 declarations, not the overlay suite's input/desktop switching.
    win=runpy.run_path(str(root/'scripts/windows-overlay-routing-smoke.py'))
    check=win['check']
    def desktop_name():
        current=win['open_input_desktop'](0,False,1)
        check(current)
        try:
            title=c.create_unicode_buffer(256)
            check(win['get_desktop_name'](current,2,title,c.sizeof(title),None))
            return title.value
        finally:
            win['close_desktop'](current)
    original=desktop_name()
    ident=str(uuid.uuid4()); name='DomiroProperty-'+ident
    desktop=win['create_desktop'](name,None,None,0,0x01ff,None)
    check(desktop)
    proc=win['ProcessInfo']()
    pipe=rf'\\.\pipe\domiro-{ident}'
    revision=release['revision']
    executable=app/'domiro-player.exe'
    args=c.create_unicode_buffer(sp.list2cmdline([str(executable),'--manifest',str(manifest),'--run',ident,'--endpoint',pipe]))
    peek=win['bind'](win['k'],'PeekNamedPipe',w.BOOL,w.HANDLE,c.c_void_p,w.DWORD,
                     c.POINTER(w.DWORD),c.POINTER(w.DWORD),c.POINTER(w.DWORD))
    log=app.parent/(app.name+'.player.log')
    try:
        with open(os.devnull,'rb') as stdin, log.open('wb') as output:
            fds=[msvcrt.get_osfhandle(f.fileno()) for f in (stdin,output)]
            env=dict(os.environ)
            if force_gl:
                # Request loader admission failure in this child only. A regular
                # WGL scene has CPU-backed window pixels suitable for PrintWindow.
                for key in list(env):
                    if key.upper() in ('VK_DRIVER_FILES','VK_ICD_FILENAMES','VK_ADD_DRIVER_FILES'):
                        del env[key]
                env['VK_DRIVER_FILES']=str(app/'nonexistent-test-icd.json')
                env['VK_ICD_FILENAMES']=env['VK_DRIVER_FILES']
            block=c.create_unicode_buffer('\0'.join(f'{key}={env[key]}' for key in sorted(env,key=str.upper))+'\0\0')
            start=win['Startup'](cb=c.sizeof(win['Startup']),desktop='WinSta0\\'+name,flags=0x100,
                                 stdin=fds[0],stdout=fds[1],stderr=fds[1])
            for handle in fds:os.set_handle_inheritable(handle,True)
            try:
                check(win['create_process'](str(executable),args,None,None,True,0x400,c.byref(block),str(app),
                                            c.byref(start),c.byref(proc)))
            finally:
                for handle in fds:os.set_handle_inheritable(handle,False)
        win['close_handle'](proc.thread)
        def rpc(method,params=None,*,expect_error=False):
            assert win['wait_process'](proc.process,0)==0x102,log.read_text(errors='replace')
            try:
                connection=open(pipe,'r+b',buffering=0)
            except OSError as error:
                if method=='runs.status' and (isinstance(error,FileNotFoundError) or error.winerror==231):return None
                raise
            with connection:
                connection.write(json.dumps({'id':1,'method':method,'runId':ident,'params':params or {}}).encode()+b'\n')
                deadline=time.monotonic()+5;available=w.DWORD();data=bytearray()
                while time.monotonic()<deadline:
                    check(peek(msvcrt.get_osfhandle(connection.fileno()),None,0,None,c.byref(available),None))
                    if available.value:
                        assert len(data)+available.value<=65536
                        data.extend(connection.read(available.value))
                        if b'\n' in data:
                            # runs.connect may deliver subscribed events after its first response.
                            reply=json.loads(data.split(b'\n',1)[0])
                            assert ('error' if expect_error else 'result') in reply,reply
                            return reply['error' if expect_error else 'result']
                    time.sleep(.01)
                raise TimeoutError(method)
        status=wait(lambda:rpc('runs.status'))
        assert status['state']=='ready' and status['kind']=='desktop' and status['loadedRevision']==revision,status
        assert desktop_name()==original and original!=name
        def owned():
            return win['owned_windows'](desktop,proc.pid)
        yield rpc,owned,status
        assert rpc('runs.stop')['state']=='stopping'
        check(win['wait_process'](proc.process,8000)==0)
        code=w.DWORD();check(win['exit_code'](proc.process,c.byref(code)));assert code.value==0,code.value
        assert desktop_name()==original
    finally:
        if proc.process:
            if win['wait_process'](proc.process,0)==0x102:
                win['terminate'](proc.process,1);win['wait_process'](proc.process,3000)
            win['close_handle'](proc.process)
        win['close_desktop'](desktop)


def invoke(rpc,tool,arguments=None,wait_for_terminal=True):
    row=rpc('actions.call',{'name':tool,'arguments':arguments or {}})
    return terminal(rpc,row) if wait_for_terminal else row


def terminal(rpc,row):
    def done():
        state=rpc('actions.status',{'executionId':row['executionId']})
        return state if state['state'] not in ('running','queued') else None
    return wait(done)


def rectangle(hwnd):
    r=w.RECT()
    assert u.GetWindowRect(hwnd,c.byref(r))
    return r.left,r.top,r.right-r.left,r.bottom-r.top


def dip(hwnd,n):return (n*u.GetDpiForWindow(hwnd)+48)//96


def prepare(directory,variant,entry,mode=None):
    src=directory/variant
    sp.run(['bun',root/'scripts/card-project.ts',src,variant,*([mode] if mode else [])],check=True)
    # The action must honor the moved pose marker, not the original 350 ms.
    clip=src/'offer.clip.json';doc=json.loads(clip.read_text());doc['markers'][0]['time']=.8
    clip.write_text(json.dumps(doc),encoding='utf8')
    project=src/'domiro.project.json';p=json.loads(project.read_text())
    if variant=='result':
        def alternative(name,timeout,clip_name):
            tool=json.loads((src/(entry+'.json')).read_text());tool['id']=name
            tool['plan']['root']['children'][1].update(clip=clip_name,timeoutMs=timeout)
            (src/(name+'.json')).write_text(json.dumps(tool),encoding='utf8')
            p['actions']['sources'].append(name+'.json')
            p['mcp']['tools'].append({**p['mcp']['tools'][0],'name':name,'action':name})
            p['presentation']['bindings'].extend({**b,'action':name} for b in p['presentation']['bindings'][:2])
        alternative('too_short',60,'offer')
        # A clock-only marker detector would finish even after the active IK target becomes unreachable.
        p['deformation'][0]['ik']=[{'id':'reach','root':'shoulder','mid':'elbow','tip':'hand','target':[1,.5,0],'pole':[0,0,1]}]
        p['deformation'][0]['clips']['miss']='miss.clip.json'
        (src/'miss.clip.json').write_text(json.dumps({**doc,'tracks':[{'joint':'shoulder','translation':[{'time':0,'value':[0,0,0]},{'time':.15,'value':[5,0,0]}]}]}),encoding='utf8')
        alternative('miss',3000,'miss')
    p['application']['id']='card-'+uuid.uuid4().hex
    project.write_text(json.dumps(p),encoding='utf8')
    return src


def observe(directory,variant,entry,event,manifest_sha=None):
    app=directory/(variant+' app')
    doc=json.loads((app/'app.manifest.json').read_bytes())
    keyed_rows=any(tool['name']=='put_record' for tool in doc['tools'])
    scripted=manifest_sha is not None
    if scripted:assert keyed_rows
    assert not (directory/variant).exists(), 'remove the authored source before observing the release'
    launch={'kind':'script' if scripted else 'data','manifest_sha':manifest_sha}
    with private_run(app,**launch) as (rpc,owned,_):
        def call(tool,args=None):return invoke(rpc,tool,args)
        panel_class='Domiro.NativePanel';scene_class='Domiro.Player.Scene'
        parent=wait(lambda:owned().get(scene_class))
        find_panel=lambda:u.FindWindowExW(parent,None,panel_class,None)
        visible=lambda:bool((p:=find_panel()) and u.IsWindowVisible(p))
        if keyed_rows:
            for index in range(12):
                assert call('put_record',{'key':f'row-{index}','text':f'Record {index}'})['state']=='succeeded'
            assert call('put_record',{'key':'row-11','text':'Retained newest text'})['state']=='succeeded'
        assert not visible()
        panel=find_panel()
        def position():
            current=find_panel()
            assert current and u.GetParent(current)==parent
            x,y,width,height=rectangle(current);origin=w.POINT()
            assert u.ClientToScreen(parent,c.byref(origin))
            return x-origin.x,y-origin.y,width,height
        wanted=tuple(dip(parent,value) for value in (24,32,410,204))
        rest=position() if panel else wanted
        assert rest==wanted,rest
        if variant=='result':
            for name,reason in [('too_short','timed_out'),('miss','reported')]:
                failed=call(name)
                assert failed['state']=='failed' and failed['failure']['operation']=='playUntilMarker' and failed['failure']['reason']==reason,failed
                assert not visible()
        started=invoke(rpc,entry,wait_for_terminal=False)
        assert rpc('actions.cancel',{'executionId':started['executionId']})['state']=='cancelled'
        time.sleep(.85);assert not visible()
        if variant=='result':
            with private_run(app,**launch) as (peer,other_owned,other):
                assert other['runId']!=rpc('runs.status')['runId']
                a=invoke(rpc,entry,wait_for_terminal=False)
                b=invoke(peer,entry,wait_for_terminal=False)
                assert a['executionId']!=b['executionId']
                assert peer('actions.status',{'executionId':a['executionId']},expect_error=True)
                assert rpc('actions.cancel',{'executionId':a['executionId']})['state']=='cancelled'
                wait(lambda:peer('actions.status',{'executionId':b['executionId']})['state']=='succeeded')
                other_parent=wait(lambda:other_owned().get(scene_class))
                wait(lambda:(other_panel:=u.FindWindowExW(other_parent,None,panel_class,None)) and u.IsWindowVisible(other_panel))
                assert not visible()
        def reveal():
            begin=time.monotonic();row=invoke(rpc,entry,wait_for_terminal=False)
            while time.monotonic()-begin<.6:  # authored marker deliberately moved to 0.8 s
                assert not visible(), 'child became visible before the pose marker'
                time.sleep(.025)
            # The action stays running during its bound property clip.
            def moving():
                if visible():
                    r=position()
                    if r!=wanted:return r
            intermediate=wait(moving)
            done=terminal(rpc,row)
            assert done['state']=='succeeded' and time.monotonic()-begin>=.75,done
            end=wait(lambda:visible() and position()==wanted) and position()
            assert intermediate!=end
            return intermediate,end
        intermediate,end=reveal()
        current=find_panel()
        assert current and (not panel or current==panel)
        panel=current
        client=w.RECT();assert u.GetClientRect(panel,c.byref(client))
        assert (client.right,client.bottom)==(dip(panel,410),dip(panel,204)),(client.right,client.bottom)
        if keyed_rows:
            def child(name,label=None):return wait(lambda:u.FindWindowExW(panel,None,name,label))
            assert child('STATIC','Retained newest text')
            assert not u.FindWindowExW(panel,None,'STATIC','Record 11'), 'keyed update incorrectly duplicated the row'
            bar=child('SCROLLBAR')
            newest=child('STATIC','Retained newest text')
            bottom=rectangle(newest)
            assert u.IsWindowVisible(newest),'followEnd did not expose the newest row'
            u.SendMessageW(panel,0x0115,6,bar)  # WM_VSCROLL/SB_TOP on the owned native scrollbar.
            wait(lambda:not u.IsWindowVisible(newest) or rectangle(newest)!=bottom)
            u.SendMessageW(panel,0x0115,7,bar)
            wait(lambda:u.IsWindowVisible(newest) and rectangle(newest)==bottom)
        if scripted:
            edit=child('EDIT')
            accept=child('BUTTON','Accept')
            watch=lambda:rpc('runs.connect',{'after':0,'type':event})['events']
            u.SendMessageW(accept,0x00f5,0,0)
            assert not watch(), 'blank entry was published'
            text=c.create_unicode_buffer(variant+' accepted')
            u.SendMessageW(edit,0x000C,0,c.addressof(text))
            assert not watch(), 'draft was published without explicit input'
            u.SendMessageW(accept,0x00f5,0,0)
            rows=wait(watch)
            assert [(e['type'],e['payload']) for e in rows]==[(event,{'text':text.value})],rows
            buf=c.create_unicode_buffer(80)
            wait(lambda:u.SendMessageW(edit,13,80,c.addressof(buf))==0)
        call('hide_card');wait(lambda:not visible());reveal()
        assert find_panel()==panel
        if scripted:assert child('EDIT')==edit
        result={'variant':variant,'action':entry,'event':event if scripted else None,'restParentPx':rest,
                'intermediateParentPx':intermediate,'finalParentPx':end,'retainedPanel':True,'deletedSource':True,
                'inputDesktopUnchanged':True,
                'coverage':'placement-scroll-submit' if scripted else 'placement-scroll' if keyed_rows else 'placement-only'}
        (directory/(variant+'-card.json')).write_text(json.dumps(result,indent=2),encoding='utf8')
        print(json.dumps(result),flush=True)

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli',type=Path,default=stage_cli)
    parser.add_argument('--output',type=Path,required=True)
    mode=parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--prepare',action='store_true',help='generate authored projects without building them')
    mode.add_argument('--motion-only',action='store_true',help='build and test script-free placement only')
    mode.add_argument('--tree-only',action='store_true',help='build and test real keyed scrolling, without a script')
    mode.add_argument('--observe',action='store_true',help='observe the built script fixtures')
    parser.add_argument('--result-sha');parser.add_argument('--conversation-sha')
    args=parser.parse_args();cli=args.cli.resolve()
    directory=args.output.resolve()
    if args.observe:
        if not args.result_sha or not args.conversation_sha:parser.error('--observe requires both fixture manifest SHA-256 values')
    else:
        directory.mkdir()
    for variant,entry,event,pin in [
        ('result','deliver_result','result.comment',args.result_sha),
        ('conversation','open_conversation','conversation.submitted',args.conversation_sha)
    ]:
        if args.observe:
            observe(directory,variant,entry,event,pin)
        else:
            variant_mode='--motion-only' if args.motion_only else '--tree-only' if args.tree_only else None
            src=prepare(directory,variant,entry,variant_mode)
            if variant_mode:
                command('build','--project',src,'--output',directory/(variant+' app'));shutil.rmtree(src)
                observe(directory,variant,entry,event)
            else:
                print(src,flush=True)
