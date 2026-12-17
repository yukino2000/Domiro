# SPDX-License-Identifier: MIT
"""Check a live model/material/popup clip using an owned Win32 window on private WGL.

Pass --cli for the exact candidate bundle. Pixel evidence comes from the
CPU-backed OpenGL presentation path, not from Vulkan or physical scanout.
"""
import ctypes as c
from ctypes import wintypes as w
import argparse, json, math, runpy, shutil, subprocess as sp, tempfile, uuid
from pathlib import Path

base = runpy.run_path(str(Path(__file__).with_name('windows-card-smoke.py')))
private_run,invoke,rectangle,dip,u,wait=(base[k] for k in ('private_run','invoke','rectangle','dip','u','wait'))
win=runpy.run_path(str(Path(__file__).with_name('windows-overlay-routing-smoke.py')))
print_window=win['bind'](u,'PrintWindow',w.BOOL,w.HWND,w.HDC,w.UINT)
u.GetClientRect.argtypes=[w.HWND,c.POINTER(w.RECT)]


def owned_pixels(hwnd,width,height,points):
    """Try the owned client DC then PrintWindow; never sample the user's desktop."""
    window_dc=win['get_dc'](hwnd)
    dc=win['compatible_dc'](window_dc);assert dc
    try:
        bits=c.c_void_p()
        info=win['BitmapInfo'](size=c.sizeof(win['BitmapInfo']),width=width,height=-height,planes=1,bits=32)
        dib=win['create_dib'](dc,c.byref(info),0,c.byref(bits),None,0);assert dib
        old=win['select_object'](dc,dib);assert old
        try:
            for method,capture in [
                ('windowDC',lambda:window_dc and win['bitblt'](dc,0,0,width,height,window_dc,0,0,0x00CC0020)),
                ('printWindow',lambda:print_window(hwnd,dc,3))
            ]:
                c.memset(bits,0,width*height*4)
                if not capture():continue
                win['flush_gdi']()
                image=c.string_at(bits,width*height*4)
                def pixel(x,y):
                    i=(y*width+x)*4
                    return tuple(image[i:i+3][::-1])
                rgb=[pixel(x,y) for x,y in points]
                if max(max(p)-min(p) for p in rgb)>90:return method,rgb,image
        finally:
            win['select_object'](dc,old);win['delete_object'](dib)
    finally:
        win['delete_dc'](dc)
        if window_dc:win['release_dc'](hwnd,window_dc)

def exercise(root,cli,fragment=False):
    src,app=root/'source',root/'pack';src.mkdir()
    write_asset = runpy.run_path(str(Path(__file__).with_name('fixture_mesh.py')))['write_asset']
    def write(name, value): write_asset(src / name, value)
    for name,rgba,x in [('door',[0,1,0,1],0),('lamp',[1,0,0,1],-1)]:
        material={'format':'domiro.material/1','baseColorFactor':rgba,'alphaMode':'blend' if name=='lamp' else 'opaque'}
        if fragment:
            # Disabling the lights below makes the legacy direct-light expression black.
            # A blue base must instead become green from the authored graph.
            material['baseColorFactor']=[0,0,1,1]
            material['fragment']={'nodes':[{'id':'base','op':'baseColor'},{'id':'tint','op':'constant','value':rgba[:3]},
                {'id':'factor','op':'constant','value':[1,1,1]},{'id':'color','op':'mix','a':'base','b':'tint','t':'factor'}],'output':'color'}
        write(name+'.mat.json',material)
        corners=[(.1,-.12),(.9,-.12),(.9,.12),(.1,.12)] if name=='door' else [(-.2,-.2),(.2,-.2),(.2,.2),(-.2,.2)]
        write(name+'.mesh',{'format':'domiro.mesh/1','vertices':[{'id':str(i),'position':[a,b,0]} for i,(a,b) in enumerate(corners)],'faces':[{'id':'face','material':name+'.mat.json','corners':[{'vertex':str(i),'uv':[0,0]} for i in range(4)]}]})
        write(name+'.model.json',{'format':'domiro.model/1','meshes':[name+'.mesh']})
    write('stage.json',{'format':'domiro.scene/1','instances':[{'id':s,'model':s+'.model.json','transform':{'translation':[x,0,0]}} for s,x in [('door',0),('lamp',-1)]]})
    write('card.json',{'id':'card','title':'Property position','root':{'id':'body','type':'column','children':[{'type':'textInput','id':'draft','label':'Draft','style':{'height':24}}]}})
    def track(target,begin,end):return {'target':target,'keys':[{'time':0,'value':begin},{'time':.8,'value':end}]}
    bindings=[{'action':'show','marker':'go','op':'panel.show','panel':'card'}, {'action':'play','marker':'go','op':'property.play','clip':'opening'}]
    names=['show','play']
    for name in names:write(name+'.json',{'format':'domiro.action/1','id':name,'plan':{'lane':'foreground','channels':[],'root':{'op':'emit','marker':'go'}}})
    write('domiro.project.json',{
        'format':'domiro.project/1','application':{'id':'property.'+uuid.uuid4().hex,'entryScene':'stage.json'},
        'ui':{'panels':[{'id':'card','source':'card.json','size':[174,66],'borderless':True}]},
        'actions':{'sources':[n+'.json' for n in names]},
        'mcp':{'tools':[{'name':n,'action':n,'description':n,'inputSchema':{'type':'object','properties':{},'additionalProperties':False}} for n in names]},
        'cameras':[{'id':'view','projection':'orthographic','eye':[0,0,5],'target':[0,0,0],'up':[0,1,0],'orthoHeight':4}],
        'viewports':[{'id':'desktop','camera':'view'}],
        'presentation':{'bindings':bindings},
        'propertyClips':[{'id':'opening','duration':.8,'tracks':[
            track({'model':'door','property':'transform.rotation'},[0,0,0,1],[0,0,math.sqrt(.5),math.sqrt(.5)]),
            track({'material':'lamp.mat.json','property':'opacity'},1,0),
            track({'panel':'card','property':'transform.position'},[0,0],[128,32])
        ]}]
    })
    if fragment:
        stage=json.loads((src/'stage.json').read_bytes());stage['lights']=[];write('stage.json',stage)
    sp.run([cli,'build','--project',src,'--output',app],check=True,timeout=45)
    shutil.rmtree(src)
    if fragment:assert (app/'scene.render').read_text().splitlines()[0]=='DOMIRO_SCENE 4'
    with private_run(app,force_gl=True) as (rpc,owned,status):
        assert status['renderer']['backend']=='opengl' and not status['renderer']['software'],status
        hwnd=wait(lambda:owned().get('Domiro.Player.Scene'))
        assert invoke(rpc,'show')['state']=='succeeded'
        panel=wait(lambda:(p:=owned().get('Domiro.NativePanel')) and u.IsWindowVisible(p) and p)
        edit=wait(lambda:u.FindWindowExW(panel,None,'EDIT',None))
        draft=c.create_unicode_buffer('retained');u.SendMessageW(edit,12,0,c.addressof(draft))
        client=w.RECT();assert u.GetClientRect(hwnd,c.byref(client))
        width,height=client.right,client.bottom
        dx,dy,s=width/2,height/2,height/4
        points=[(round(dx+.6*s),round(dy)),(round(dx),round(dy-.6*s)),(round(dx-s),round(dy)),(8,8)]
        rest=rectangle(panel)
        wanted=(rest[0]+dip(panel,128),rest[1]+dip(panel,32),rest[2],rest[3])
        latest={}
        def observe(after):
            position=rectangle(panel)
            snap=owned_pixels(hwnd,width,height,points)
            latest.update(rectangle=position,pixels=snap[:2] if snap else None)
            if not snap or position!=(wanted if after else rest):return None
            method,(horizontal,vertical,lamp,bg),image=snap
            same=lambda a,b:max(abs(x-y) for x,y in zip(a,b))<=4
            green=lambda p:p[1]>110 and p[1]>max(p[0],p[2])+90
            red=lambda p:p[0]>110 and p[0]>max(p[1],p[2])+90
            ok=(same(horizontal,bg) and green(vertical) and same(lamp,bg)) if after else (green(horizontal) and same(vertical,bg) and red(lamp))
            if ok:
                # Top-origin TGA, discarding the unused HWND alpha byte.
                (root/('after.tga' if after else 'before.tga')).write_bytes(
                    bytes((0,0,2,0,0,0,0,0,0,0,0,0))+width.to_bytes(2,'little')+
                    height.to_bytes(2,'little')+bytes((24,32))+
                    bytes(component for i,component in enumerate(image) if i%4!=3))
                return {'capture':method,'rgb':[horizontal,vertical,lamp,bg],'panelPx':position}
        try:
            before=wait(lambda:observe(False));assert invoke(rpc,'play')['state']=='succeeded'
            after=wait(lambda:observe(True))
        except AssertionError as exc:raise AssertionError({'points':points,'latest':latest,'expectedEnd':wanted}) from exc
        assert owned()['Domiro.NativePanel']==panel and u.FindWindowExW(panel,None,'EDIT',None)==edit
        text=c.create_unicode_buffer(32);u.SendMessageW(edit,13,32,c.addressof(text));assert text.value=='retained'
        result={'fragment':fragment,'runId':status['runId'],'renderer':status['renderer'],
                'samplePoints':points,'before':before,'after':after,'sameDraft':text.value,
                'deletedSource':True,'inputDesktopUnchanged':True}
        (root/'property-pixels.json').write_text(json.dumps(result,indent=2),encoding='utf8')
        print(json.dumps(result),flush=True)

def exercise_motion_example(app, manifest_sha):
    """Native presses drive real clips in the packaged motion example."""
    with private_run(app,kind='script',manifest_sha=manifest_sha) as (rpc,owned,_):
        assert invoke(rpc,'arc')['state']=='succeeded'
        panel=wait(lambda:(p:=owned().get('Domiro.NativePanel')) and p)
        def control(cls,label=None):
            return wait(lambda:(h:=u.FindWindowExW(panel,None,cls,label)) and u.IsWindowVisible(h) and h)
        cursor=rpc('runs.watch')['cursor']
        def click(name,label):
            nonlocal cursor
            u.SendMessageW(control('BUTTON',label),0x00f5,0,0)
            def accepted():
                rows=rpc('runs.watch',{'after':cursor})
                assert 'gap' not in rows,rows
                return rows if any(e['type']=='execution.accepted' and e['name']==name for e in rows['events']) else None
            cursor=wait(accepted)['cursor']
        end_of_arc=rectangle(panel)
        edit=control('EDIT')
        draft=c.create_unicode_buffer('draft through two routes')
        u.SendMessageW(edit,12,0,c.addressof(draft))
        click('reset','Reset')
        stable=wait(lambda:(r:=rectangle(panel)) if r!=end_of_arc else None)
        click('zigzag','Zigzag')
        wait(lambda:rectangle(panel)!=stable)
        click('reset','Reset')
        wait(lambda:rectangle(panel)==stable)
        text=c.create_unicode_buffer(64)
        assert control('EDIT')==edit
        u.SendMessageW(edit,13,64,c.addressof(text))
        assert text.value==draft.value
        print(json.dumps({'motionExampleManifest':manifest_sha,'sameNativeEdit':True,
                          'nativePresses':['reset','zigzag','reset'],'observedPanelMotion':True}),flush=True)

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli',type=Path,default=base['stage_cli']);parser.add_argument('--fragment',action='store_true')
    parser.add_argument('--output',type=Path)
    parser.add_argument('--motion-example',type=Path,help='prebuilt examples/property-motion')
    parser.add_argument('--manifest-sha')
    args=parser.parse_args()
    if bool(args.motion_example)!=bool(args.manifest_sha):
        parser.error('--motion-example and --manifest-sha are required together')
    if args.motion_example:
        exercise_motion_example(args.motion_example,args.manifest_sha)
    elif args.output:
        args.output.mkdir()
        exercise(args.output.resolve(),args.cli.resolve(),args.fragment)
    else:
        with tempfile.TemporaryDirectory(prefix='domiro-property-') as tmp:
            exercise(Path(tmp),args.cli.resolve(),args.fragment)
