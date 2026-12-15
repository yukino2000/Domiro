#!/usr/bin/env python3
"""Verify packaged C callbacks change actual X11 pixels. Only a disposable user and Xvfb."""
import argparse, ctypes as c, hashlib, json, os, pwd, runpy, shutil, subprocess as sp, sys, tempfile, time, uuid
from pathlib import Path


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('player','fixture'): p.add_argument(key,type=Path)
    p.add_argument('--isolated-account',action='store_true',required=True)
    a=p.parse_args(); assert os.getuid()!=0 and pwd.getpwuid(os.getuid()).pw_name=='domiroframeqa', 'use dedicated domiroframeqa user'
    if os.environ.get('DOMIRO_MOTION_XVFB') != str(os.getpid()):
        env={k:v for k,v in os.environ.items() if k not in ('DISPLAY','XAUTHORITY','WAYLAND_DISPLAY')}
        env.update(XDG_SESSION_TYPE='x11',GDK_BACKEND='x11',NO_AT_BRIDGE='1')
        sp.run(['xvfb-run','-a','-s','-screen 0 1024x768x24 -nolisten tcp','sh','-c',
                'export DOMIRO_MOTION_XVFB=$$; exec "$@"','sh',sys.executable,*sys.argv],env=env,check=True)
        return
    assert os.environ.get('XAUTHORITY') and not os.environ.get('WAYLAND_DISPLAY')
    helpers=runpy.run_path(str(Path(__file__).with_name('linux-player-smoke.py')))
    with tempfile.TemporaryDirectory(prefix='frame-display-') as tmp:
        root=Path(tmp); mod=root/'native-frame-0.so';shutil.copyfile(a.fixture,mod)
        # At ortho height 120, each motion tick translates a 16-DIP triangle ~2.67 px.
        (root/'scene.tri').write_text('DOMIRO_TRIANGLES 1\n-45 -5 0 -35 -5 0 -40 5 0\n')
        m={'format':'domiro.app/1','scene':'scene.tri','projectId':'native-visible-probe','tools':[],
           'cameras':[{'id':'fixed','projection':'orthographic','orthoHeight':120}], 'viewports':[{'id':'desktop','camera':'fixed'}],
           'behaviorModels':[{'id':'self','translation':[0,0,0],'triangleOffset':0,'triangleCount':1},{'id':'target','translation':[0,0,0],'triangleOffset':1,'triangleCount':0}],
           'nativeFrame':{'format':'domiro.app.native-frame/1','modules':[{'model':'self','refs':[{'alias':'w','model':'target','writable':True}],'library':mod.name,'sha256':hashlib.sha256(mod.read_bytes()).hexdigest()}]}}
        manifest=root/'app.manifest.json';manifest.write_text(json.dumps(m))
        args=[str(a.player),'--manifest',str(manifest),'--run',str(uuid.uuid4()),'--endpoint',str(root/'run.sock')]
        checked=sp.run([a.player,'--check-manifest',manifest],capture_output=True,check=True,text=True);assert json.loads(checked.stdout)['nativeFrame']==1
        intact=mod.read_bytes()
        mod.write_bytes(intact+b'\0')
        denied=sp.run(args,capture_output=True,text=True,timeout=6)
        assert denied.returncode==1 and 'native frame module digest mismatch' in denied.stderr and not (root/'run.sock').exists(),denied.stderr
        mod.write_bytes(intact)
        x=helpers['X11'](); proc=None
        try:
            proc=sp.Popen(args,stderr=sp.PIPE)
            end=time.monotonic()+8; samples=[]
            while time.monotonic()<end and proc.poll() is None:
                if not (root/'run.sock').exists():time.sleep(.03);continue
                hwnd,_,_,w,h=x.info(); img=x.image(x.dpy,hwnd,0,h//2,w,1,c.c_ulong(-1).value,2);assert img
                try:xs=[i for i in range(w) if x.pixel(img,i,0)&0xffffff]
                finally:x.destroy_image(img)
                if xs:samples.append((xs[0]+xs[-1])/2)
                if len(samples)>=2 and samples[-1]-samples[0]>=24:break
                time.sleep(.035)
            assert len(samples)>=2 and samples[-1]-samples[0]>=24,(samples,proc.poll())
            report={'directNativeDesktop':True,'firstCenterX':samples[0],'lastCenterX':samples[-1],'tamperedModuleDenied':True}
        finally:
            if proc is not None and proc.poll() is None:proc.terminate();proc.wait(timeout=5)
            x.close(x.dpy)
        print(json.dumps(report))

if __name__=='__main__': main()
