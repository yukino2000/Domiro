"""Native mouse messages target only this test player's HWND; never move the user's cursor."""
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import uuid


def main():
    root=Path(__file__).resolve().parents[1]; cli=root/'dist/domiro.exe'
    user=c.windll.user32; gdi=c.windll.gdi32; user.SetProcessDPIAware()
    user.GetDC.argtypes=[w.HWND]; user.GetDC.restype=w.HDC; user.ReleaseDC.argtypes=[w.HWND,w.HDC]
    gdi.GetPixel.argtypes=[w.HDC,c.c_int,c.c_int]; gdi.GetPixel.restype=w.COLORREF
    user.SendMessageW.argtypes=[w.HWND,w.UINT,w.WPARAM,w.LPARAM]; user.SendMessageW.restype=w.LPARAM
    def command(*args): return json.loads(subprocess.check_output([str(cli),*map(str,args)],timeout=25))
    with tempfile.TemporaryDirectory(prefix='domiro-grip-') as directory:
        project=Path(directory)/'source'; app=Path(directory)/'built'; command('init',project)
        marker=project/'domiro.project.json'; source=json.loads(marker.read_text(encoding='utf8'))
        source['application']['id']='grip-'+uuid.uuid4().hex
        source['events']={'public':[{
            'type':'grip.'+phase,'description':'Declared grip transition','visibility':'public','scope':'current-user',
            'publisher':{'grab':{'instance':'desk-01','phase':phase}},
            'payloadSchema':{'type':'object','properties':{},'additionalProperties':False},'payload':{}
        } for phase in ('pressed','released','cancelled')]}
        source['interaction']={'grabs':[{'instance':'desk-01','mesh':'meshes/desk.mesh.json','face':'front','mode':'static'}]}
        marker.write_text(json.dumps(source),encoding='utf8')
        revision=command('build','--project',project,'--output',app)['revision'];shutil.rmtree(project)
        proc=subprocess.Popen([str(app/'domiro-player.exe'),'--standalone',str(app/'app.manifest.json')]); hwnd=None
        try:
            def find():
                handles=[]
                @c.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
                def visitor(h,_):
                    pid=w.DWORD();user.GetWindowThreadProcessId(h,c.byref(pid)); name=c.create_unicode_buffer(80);user.GetClassNameW(h,name,80)
                    if pid.value==proc.pid and name.value=='Domiro.Player.Scene' and user.IsWindowVisible(h):handles.append(h)
                    return True
                user.EnumWindows(visitor,0);return next(iter(handles),None)
            deadline=time.monotonic()+8
            while time.monotonic()<deadline and not hwnd: hwnd=find();time.sleep(.04)
            assert hwnd and proc.poll() is None,'no registered visible surface'
            def rect():
                r=w.RECT();assert user.GetWindowRect(hwnd,c.byref(r));return r.left,r.top,r.right,r.bottom
            def scan():
                dc=user.GetDC(hwnd)
                try:return [gdi.GetPixel(dc,x,256) for x in range(512)]
                finally:user.ReleaseDC(hwnd,dc)
            before=scan();left=lambda row:next(x for x in range(1,500) if row[x]!=row[0]);initial=left(before); bounds=rect()
            def pointer(msg,x,y,keys):user.SendMessageW(hwnd,msg,keys,(y&65535)<<16|(x&65535))
            run=None;deadline=time.monotonic()+8
            while not run and time.monotonic()<deadline:
                run=next((r['runId'] for r in command('runs','list')['runs'] if r.get('loadedRevision')==revision),None)
                if not run:time.sleep(.03)
            assert run,'standalone Run did not register'
            # Rejected press on empty background is not a semantic transition.
            pointer(0x0201,2,2,1);pointer(0x0202,2,2,0)
            pointer(0x0201,256,256,1); pointer(0x0200,320,256,1);pointer(0x0202,320,256,0);user.UpdateWindow(hwnd)
            after=scan(); moved=left(after)-initial;assert abs(moved-64)<=2 and rect()==bounds,(moved,bounds,rect())
            pointer(0x0200,400,256,0);assert scan()==after,'release did not end drag'
            # Cancel a second accepted press, then deliver a late WM_LBUTTONUP.
            pointer(0x0201,320,256,1);pointer(0x001F,0,0,0);pointer(0x0202,320,256,0)
            with open(r'\\.\pipe\domiro-'+run,'r+b',buffering=0) as pipe:
                pipe.write(json.dumps({'id':1,'runId':run,'method':'runs.connect','params':{'after':0}}).encode()+b'\n')
                events=json.loads(pipe.readline())['result']['events']
            assert [(e['type'],e['payload']) for e in events]==[('grip.'+phase,{}) for phase in ('pressed','released','pressed','cancelled')],events
            print(json.dumps({'objectDisplacementPixels':moved,'windowBoundsUnchanged':True,'noMotionAfterRelease':True,'sourceDeleted':True,'gripTransitions':[e['type'] for e in events]}))
        finally:
            if hwnd: user.PostMessageW(hwnd,0x0010,0,0)
            try:proc.wait(timeout=4)
            except subprocess.TimeoutExpired:proc.kill();proc.wait()

if __name__=='__main__':main()
