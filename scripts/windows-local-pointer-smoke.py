# SPDX-License-Identifier: MIT
"""Observe app-authored drag and slider on a private desktop, never the input desktop.

Run --prepare to write sources. Build with the matched CLI, remove the authored
source, then provide the fixture manifest SHA-256 to --observe.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import runpy


def prepare(source):
    source.mkdir()
    fixture = Path(__file__).resolve().parents[1] / 'examples/property-motion'
    for path in fixture.iterdir():
        if path.is_file() and path.suffix == '.json' and not path.name.endswith(('.panel.json', '.action.json', '.project.json')):
            (source / path.name).write_bytes(path.read_bytes())
    def write(name, value):
        (source / name).write_text(json.dumps(value), encoding='utf8')
    write('capture.panel.json', {'id':'capture','title':'Local Pointer Acceptance','root':{
        'type':'column','id':'root','style':{'padding':12,'gap':8},'children':[
            {'type':'row','id':'handle','pointer':True,'style':{'height':32,'backgroundColor':'#6DA1E1'},'children':[]},
            {'type':'textInput','id':'editor','label':'Draft','style':{'height':32}},
            {'type':'row','id':'track','pointer':True,'style':{'width':160,'height':28,'backgroundColor':'#858890'},'children':[
                {'type':'panel','id':'thumb','style':{'width':16,'height':28,'backgroundColor':'#527AE0'},'children':[]}]}]}})
    write('show.action.json', {'format':'domiro.action/1','id':'show','plan':{
        'lane':'foreground','channels':[],'root':{'op':'emit','marker':'show'}}})
    position = {'panel':'capture','property':'transform.position'}
    thumb = dict(position,node='thumb')
    write('domiro.project.json', {'format':'domiro.project/1',
        'application':{'id':'domiro.fixture.local-pointer','entryScene':'motion.scene.json'},
        'actions':{'sources':['show.action.json']},
        'mcp':{'tools':[{'name':'show','action':'show','description':'Open native input fixture.',
                        'inputSchema':{'type':'object','properties':{},'additionalProperties':False}}]},
        'ui':{'panels':[{'id':'capture','source':'capture.panel.json','size':[260,160],'borderless':True}]},
        'presentation':{'bindings':[{'action':'show','marker':'show','op':'panel.show','panel':'capture'}]},
        'behaviors':{'modules':[{'program':'pointerControls','module':'controls.js','capabilities':{
            'localEvents':[{'panel':'capture','node':node,'type':'pointer'} for node in ('handle','track')],
            'properties':[{'target':position,'access':'readWrite'},{'target':thumb,'access':'write'}]}}]}})
    (source/'controls.js').write_text('() => {let origin; return {onEvent(scene,{type,data}) {'
        'if(type!=="pointer"||data.panel!=="capture")return;'
        f'const position={json.dumps(position)}, thumb={json.dumps(thumb)};'
        'if(data.node==="handle"){'
        'if(data.phase==="press")origin=scene.property.get(position);'
        'if((data.phase==="move"||data.phase==="release")&&origin)'
        'scene.property.set(position,[origin[0]+data.dx,origin[1]+data.dy]);'
        'if(data.phase==="cancel"||data.phase==="release")origin=undefined;'
        '}else if(data.node==="track"&&(data.phase==="move"||data.phase==="release"))'
        'scene.property.set(thumb,[Math.max(0,Math.min(144,data.x)),0]);'
        '}}}',encoding='utf8')


def observe(app,pin):
    here = Path(__file__).resolve().parent
    base = runpy.run_path(str(here/'windows-card-smoke.py'))
    private_run,invoke,rectangle,dip,u,wait = (base[k] for k in ('private_run','invoke','rectangle','dip','u','wait'))
    owned_pixels = runpy.run_path(str(here/'windows-property-smoke.py'))['owned_pixels']
    manifest = json.loads((app/'app.manifest.json').read_bytes())
    assert not manifest.get('events'), 'fixture must not publish pointer samples'
    assert manifest['panels'][0]['localPointer'] is True
    with private_run(app,kind='script',manifest_sha=pin) as (rpc,owned,_):
        assert invoke(rpc,'show')['state']=='succeeded'
        panel = wait(lambda: (p:=owned().get('Domiro.NativePanel')) and u.IsWindowVisible(p) and p)
        left,top,width,height = rectangle(panel)
        def mouse(msg,x,y):
            coords = ((dip(panel,y)&0xffff)<<16)|(dip(panel,x)&0xffff)
            u.SendMessageW(panel,msg,0 if msg==0x202 else 1,coords)
        mouse(0x201,26,23)
        mouse(0x200,65,35)
        want = (left+dip(panel,39),top+dip(panel,12),width,height)
        wait(lambda: rectangle(panel)==want)
        mouse(0x202,26,23)
        mouse(0x201,37,103)
        mouse(0x200,340,105)
        points=[(dip(panel,x),dip(panel,105)) for x in (20,164)]
        def slider():
            frame=owned_pixels(panel,width,height,points)
            return frame and frame[1]==[(0x85,0x88,0x90),(0x52,0x7a,0xe0)]
        wait(slider)
        u.SendMessageW(panel,0x1f,0,0)  # WM_CANCELMODE
        mouse(0x200,18,105)
        mouse(0x202,18,105)
        wait(slider)
        assert rectangle(panel)==want
        print(json.dumps({'windowPx':want,'sliderPx':points[1],'surface':'private Win32'}))


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    modes=parser.add_mutually_exclusive_group(required=True)
    modes.add_argument('--prepare',type=Path)
    modes.add_argument('--observe',type=Path)
    parser.add_argument('--sha256')
    args=parser.parse_args()
    if args.prepare:
        prepare(args.prepare)
    else:
        if not args.sha256: parser.error('--observe requires --sha256 for this exact release')
        observe(args.observe,args.sha256)
