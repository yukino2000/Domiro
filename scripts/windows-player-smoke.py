"""Exercise an actual Windows HWND, pose change and native panel in one selected Run."""
import ctypes as c
from ctypes import wintypes as w
import os, json, time, subprocess, tempfile, sys, shutil
from pathlib import Path


def run_smoke(root):
    user, gdi = c.windll.user32, c.windll.gdi32
    user.SetProcessDPIAware()
    user.GetDC.restype=w.HDC; user.FindWindowW.restype=w.HWND
    user.GetWindowThreadProcessId.argtypes=(w.HWND,c.POINTER(w.DWORD))
    user.GetDC.argtypes=(w.HWND,);user.ReleaseDC.argtypes=(w.HWND,w.HDC)
    gdi.GetPixel.argtypes=(w.HDC,c.c_int,c.c_int);gdi.GetPixel.restype=w.COLORREF
    kernel=c.windll.kernel32
    kernel.OpenProcess.argtypes=(w.DWORD,w.BOOL,w.DWORD);kernel.OpenProcess.restype=w.HANDLE
    kernel.WaitForSingleObject.argtypes=(w.HANDLE,w.DWORD);kernel.CloseHandle.argtypes=(w.HANDLE,)
    cli = str(root/'dist/domiro.exe')
    def cmd(*args):return json.loads(subprocess.check_output([cli,*map(str,args)],timeout=20))
    def action(name):
        records=[json.loads(line) for line in subprocess.check_output(
            [cli,'actions','call','--run',run,name,'--wait'],timeout=20).splitlines()]
        assert records[-1]['state']=='completed', records
    def wait(get):
        end=time.monotonic()+8
        while time.monotonic()<end:
            value=get()
            if value:return value
            time.sleep(.04)
        raise AssertionError('expected native window state was not reached')
    with tempfile.TemporaryDirectory(prefix='domiro-live-') as folder:
        path=Path(folder);src=path/'authored';out=path/'built'
        subprocess.run(['bun',str(root/'scripts/visual-project.ts'),str(src)],check=True);cmd('build','--project',src,'--output',out);shutil.rmtree(src)
        status=cmd('run',out,'--desktop'); run=status['runId']; assert status['kind']=='desktop'
        process=None
        try:
            # Resolve the process for THIS run, not merely any HWND with the same title.
            ps=f"(Get-CimInstance Win32_Process -Filter \"Name = 'domiro-player.exe'\" | Where-Object {{ $_.CommandLine -like '*{run}*' }}).ProcessId"
            pid=int(subprocess.check_output(['powershell','-NoProfile','-Command',ps],timeout=10).strip())
            process=kernel.OpenProcess(0x00100000,False,pid)  # SYNCHRONIZE only
            assert process, 'could not open the Run process for shutdown verification'
            callback=c.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
            def windows():
                result=[]
                @callback
                def visit(hwnd,_):
                    owner=w.DWORD();user.GetWindowThreadProcessId(hwnd,c.byref(owner))
                    if owner.value==pid:
                        title=c.create_unicode_buffer(256);user.GetWindowTextW(hwnd,title,256);result.append((hwnd,title.value,bool(user.IsWindowVisible(hwnd))))
                    return True
                user.EnumWindows(visit,0);return result
            hwnd=wait(lambda:next((h for h,title,visible in windows() if title=='Domiro' and visible),None))
            def pixels():
                dc=user.GetDC(hwnd)
                try:return tuple(gdi.GetPixel(dc,x,y) for y in range(16,500,12) for x in range(16,500,12))
                finally:user.ReleaseDC(hwnd,dc)
            before=pixels();assert len(set(before))>1
            action('present'); wait(lambda:pixels()!=before)
            panel=lambda:next((h for h,title,visible in windows() if 'Work note' in title and visible),None)
            action('open'); popup=wait(panel)
            action('close'); wait(lambda:not panel())
            action('open'); assert wait(panel)==popup
            print(json.dumps({'sampledGeometryChanged':True,'retainedPopup':True,'deletedSource':True,'run':run}))
        finally:
            try:
                cmd('runs','stop','--run',run)
                if process:assert kernel.WaitForSingleObject(process,8000)==0,'player did not finish shutdown'
            finally:
                if process:kernel.CloseHandle(process)

if __name__=='__main__':run_smoke(Path(__file__).resolve().parents[1])
