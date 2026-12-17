# SPDX-License-Identifier: MIT
"""Read two colored client pixels from a rigid unskinned mesh following a published hand pose."""
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import runpy
import shutil
import subprocess as sp
import tempfile
import uuid

card = runpy.run_path(str(Path(__file__).with_name('windows-card-smoke.py')))
u = card['u']
u.GetClientRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
u.GetDC.argtypes = [w.HWND]; u.GetDC.restype = w.HDC
u.ReleaseDC.argtypes = [w.HWND, w.HDC]
g = c.windll.gdi32
g.GetPixel.argtypes = [w.HDC, c.c_int, c.c_int]; g.GetPixel.restype = w.COLORREF


def exercise(root):
    src, app = root/'source', root/'app'
    sp.run(['bun', card['root']/'scripts/card-project.ts', src, 'result', '--motion-only'], check=True)
    def read(name): return json.loads((src/name).read_text('utf8'))
    write_asset = runpy.run_path(str(Path(__file__).with_name('fixture_mesh.py')))['write_asset']
    def write(name, obj): write_asset(src / name, obj)
    scene = read('arm.scene.json')
    scene['instances'].append({'id':'lamp','model':'lamp.model.json','transform':{'translation':[7,3,0],'scale':[3,2,1]}})
    write('arm.scene.json', scene)
    write('lamp.model.json', {'format':'domiro.model/1','meshes':['lamp.mesh']})
    write('lamp.material.json', {'format':'domiro.material/1','baseColorFactor':[0,1,0,1]})
    write('lamp.mesh', {'format':'domiro.mesh/1', 'vertices':[{'id':str(i),'position':[x,y,.01]} for i,(x,y) in enumerate([(-.12,-.12),(.12,-.12),(.12,.12),(-.12,.12)])], 'faces':[{'id':'lamp','material':'lamp.material.json','corners':[{'vertex':str(i),'uv':[0,0]} for i in range(4)]}]})
    p = read('domiro.project.json'); p['application']['id'] = 'socket.'+uuid.uuid4().hex
    p['attachments'] = [{'instance':'lamp','mesh':'lamp.mesh','source':{'instance':'courier','mesh':'arm.mesh','joint':'hand'},'jointFromModel':[1,0,0,.3,0,1,0,0,0,0,1,0]}]
    p['cameras'][0]['orthoHeight'] = 4
    p['presentation']['bindings'] = [{'action':'turn','marker':'go','op':'animation.play','instance':'courier','clip':'turn'}]
    p.pop('ui'); p.pop('propertyClips')
    p['actions'] = {'sources':['turn.json']}; p['mcp']['tools'] = [{'name':'turn','action':'turn','description':'Rotate the forearm.','inputSchema':{'type':'object','properties':{},'additionalProperties':False}}]
    p['deformation'][0]['clips'] = {'turn':'offer.clip.json'}
    write('turn.json',{'format':'domiro.action/1','id':'turn','plan':{'lane':'foreground','channels':[],'root':{'op':'emit','marker':'go'}}})
    import math
    write('offer.clip.json', {'format':'domiro.clip/1','rig':'arm','duration':.5,'tracks':[{'joint':'elbow','rotation':[{'time':0,'value':[0,0,0,1]},{'time':.5,'value':[0,0,math.sqrt(.5),math.sqrt(.5)]}]}]})
    write('domiro.project.json', p)
    card['command']('build','--project',src,'--output',app); shutil.rmtree(src)
    manifest = json.loads((app/'app.manifest.json').read_bytes())
    proc = sp.Popen([app/'domiro-player.exe','--standalone',app/'app.manifest.json'])
    hwnd = None
    try:
        hwnd = card['wait'](lambda:card['window'](proc.pid))
        rid = card['wait'](lambda: next((r['runId'] for r in card['command']('runs','list')['runs'] if r.get('loadedRevision') == manifest['revision']), None))
        rect = w.RECT(); assert u.GetClientRect(hwnd, c.byref(rect))
        scale = rect.bottom/4
        points = [(round(rect.right/2+1.3*scale),rect.bottom//2),(rect.right//2,round(rect.bottom/2-1.3*scale))]
        def matches(expected):
            dc = u.GetDC(hwnd)
            try: rgb = [int(g.GetPixel(dc,*point)) for point in points]
            finally: u.ReleaseDC(hwnd,dc)
            assert 0xffffffff not in rgb
            mask = [((pixel>>8)&255)>100 and (pixel&255)<45 and (pixel>>16)<45 for pixel in rgb]
            return rgb if mask == expected else None
        before = card['wait'](lambda:matches([True, False]))
        card['command']('actions','call','turn','--run',rid)
        after = card['wait'](lambda:matches([False, True]))
        print({'handJointOffset':.3,'restAndTurnPixels':points,'beforeCOLORREF':before,'afterCOLORREF':after},flush=True)
    finally:
        if hwnd: u.PostMessageW(hwnd,0x10,0,0)
        try: proc.wait(timeout=5)
        except sp.TimeoutExpired: proc.kill(); proc.wait(); raise


if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='domiro-socket-') as root: exercise(Path(root))
