"""Compare source-free passive chains under zero and downward acceleration (no pointer input)."""
import ctypes as c
from ctypes import wintypes as w
import json, runpy, shutil, subprocess as sp, tempfile
from pathlib import Path

card=runpy.run_path(str(Path(__file__).with_name('windows-card-smoke.py')))
u=card['u']; g=c.windll.gdi32
u.GetDC.argtypes=[w.HWND]; u.GetDC.restype=w.HDC
u.ReleaseDC.argtypes=[w.HWND,w.HDC]; g.GetPixel.argtypes=[w.HDC,c.c_int,c.c_int]; g.GetPixel.restype=w.COLORREF

def exercise(root, gravity):
    source=root/'source'; app=root/f'app{gravity}'; sp.run(['bun',card['root']/'scripts/card-project.ts',source,'result'],check=True)
    path=source/'domiro.project.json'; project=json.loads(path.read_text()); project['cameras'][0].update(eye=[0,0,5],target=[0,0,0],orthoHeight=6)
    project['jointChains']=[{'instance':'courier','mesh':'arm.mesh.json','joints':['shoulder','elbow','hand'],'gravity':[0,gravity,0]}]
    path.write_text(json.dumps(project)); card['command']('build','--project',source,'--output',app); shutil.rmtree(source)
    proc=sp.Popen([app/'domiro-player.exe','--standalone',app/'app.manifest.json']); hwnd=None
    try:
        hwnd=card['wait'](lambda:card['window'](proc.pid)); rect=w.RECT(); assert u.GetClientRect(hwnd,c.byref(rect)); width,height=rect.right,rect.bottom
        def sample():
            dc=u.GetDC(hwnd)
            try:
                bg=g.GetPixel(dc,2,2); assert bg!=0xffffffff
                # At rest: x=1, y=0 lies inside arm. Hanging: x near zero, y=-1.2 below anchor.
                rest=g.GetPixel(dc,width//2+height//6,height//2)!=bg
                y=height//2+height//5
                hanging=any(g.GetPixel(dc,x,y)!=bg for x in range(width//2-height//4,width//2+height//4,2))
                return (rest,hanging) if ((rest and not hanging) if gravity==0 else (not rest and hanging)) else None
            finally:u.ReleaseDC(hwnd,dc)
        result=card['wait'](sample); print({'gravity':gravity,'horizontalSample':result[0],'belowAnchorSample':result[1]},flush=True)
    finally:
        if hwnd:u.PostMessageW(hwnd,0x10,0,0)
        try:proc.wait(timeout=5)
        except sp.TimeoutExpired:proc.kill();proc.wait();raise

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='domiro-joint-chain-') as tmp:
        for acceleration in [0,-20]:exercise(Path(tmp),acceleration)
