import { expect, test } from 'bun:test';
import fs from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { compileScenePackage, validatePlayerCapabilities } from './app-pack';
import { compileScopedCapabilities } from './behavior';
import { initProject } from './init';
import { nativeFrameFormat, readNativeFrameDescriptor } from './native-frame-release';
import { behaviorSourceFile, contentDigest } from './release-behavior';
import { runControl } from './run-control';
import { compileInputComponents, surfaceInputInventory, validSurfaceKey, type InputComponent } from './surface-input';
import { compileWebSurfaces, validateWebCanvasTargets } from './web-surfaces';

const windows = process.platform === 'win32';
const pointer = {type:'input.pointer',surface:'main'};
const key = (code: string) => ({type:'input.key',surface:'main',key:code});
const extent = {mode:'monitor'};
const display = (layer: string, id = 'main') => ({surfaces:[{id,viewport:'desktop',layer,extent}]});
const body = {id:'body',surface:'main',rect:[-4,6,140,72] as [number,number,number,number]};
const pointerBody = {...pointer,component:'body'};
const grant = {target:{component:'body',property:'rect'},access:'readWrite'};

function fixture(run: (root: string, configure: (patch: object) => void, scratch: string) => unknown) {
  const scratch = fs.realpathSync.native(fs.mkdtempSync(join(tmpdir(),'domiro-surface-input-')));
  const root = join(scratch,'source');
  try {
    const marker = initProject(root).source;
    const original = JSON.parse(fs.readFileSync(marker,'utf8'));
    fs.writeFileSync(join(root,'listen.js'),'() => () => {}');
    return run(root, patch => fs.writeFileSync(marker, JSON.stringify({...original,...patch})), scratch);
  } finally { fs.rmSync(scratch,{recursive:true,force:true}); }
}

function bindings(first: object[], second?: object[]) {
  return {modules:[{program:'one',module:'listen.js',capabilities:{frameworkEvents:first,properties:[grant]}},
    ...(second ? [{program:'two',module:'listen.js',capabilities:{frameworkEvents:second}}] : [])]};
}

const inventory = (layer?: string) => ({events:new Set(['input.pointer','input.key','input.future']),actions:new Set<string>(),
  surfaceInput:surfaceInputInventory(layer ? display(layer) : undefined, [body]).check});

test('input key codes are exact, including bounded canonical VK fallback', () => {
  for (const code of ['Any','ArrowLeft','KeyA','Digit0','Digit1','F1','F24','Numpad0','NumpadEnter','MetaLeft',
    'ControlRight','Space','Escape','VK1','VK37','VK254','IntlBackslash']) expect(validSurfaceKey(code)).toBe(true);
  for (const code of ['any','a','Arrowleft','VK0','VK001','VK255','F0','F01','F25','Numpad10','Enter\n','KeyA\n','*'])
    expect(validSurfaceKey(code)).toBe(false);
});

test('surface selectors do not permit public spoofing or unspecialized input routes', () => {
  const parse = (events: object[]) => compileScopedCapabilities({frameworkEvents:events},inventory(),'capabilities');
  expect(() => parse([{...pointer,type:'input.future'}])).toThrow(/unknown framework event type/);
  expect(() => compileScopedCapabilities({events:['input.future']},inventory(),'capabilities')).toThrow(/internal event types/);
  fixture((root,configure) => {
    configure({events:{public:[{type:'input.future',visibility:'public',scope:'current-user'}]}});
    expect(() => compileScenePackage(root)).toThrow(/framework event types cannot be public/);
    configure({messages:{inbound:[{type:'input.key',payloadSchema:{type:'object',additionalProperties:false}}]}});
    expect(() => compileScenePackage(root)).toThrow(/input\.\* is reserved/);
  });
  if (!windows) expect(() => parse([pointer])).toThrow(/Windows desktop Player/);
});

test.skipIf(!windows)('only closed exact selectors are allowed, with VK duplicate detection', () => {
  const parse = (events: object[]) => compileScopedCapabilities({frameworkEvents:events},inventory(),'capabilities');
  expect(parse([pointer,key('ArrowLeft'),key('Any')]).frameworkEvents).toEqual([pointer,key('ArrowLeft'),key('Any')]);
  expect(() => parse([key('ArrowLeft'),key('VK37')])).toThrow(/duplicate surface input selector/);
  expect(() => parse([key('Numpad4'),key('VK100')])).toThrow(/duplicate surface input selector/);
  expect(() => parse([{...pointer,key:'Any'}])).toThrow(/unsupported surface input selector field/);
  expect(() => parse([{...pointer,phase:'down'}])).toThrow(/unsupported surface input selector field/);
  expect(() => parse([{...key('Enter'),surface:'missing'}])).toThrow(/declared regular, overlay or wallpaper surface/);
  expect(() => parse([{type:'input.key',surface:'main'}])).toThrow(/supported W3C code/);
  expect(() => parse([{...pointer,region:'retired'}])).toThrow(/unsupported surface input selector field/);
  expect(() => parse([{...key('Any'),component:'body'}])).toThrow(/unsupported surface input selector field/);
  expect(parse([pointer,pointerBody]).frameworkEvents).toEqual([pointer,pointerBody]);
  expect(() => parse([pointerBody,pointerBody])).toThrow(/duplicate surface input selector/);
  for (const layer of ['overlay','wallpaper']) {
    const exact = (routes: object[]) => compileScopedCapabilities({frameworkEvents:routes},inventory(layer),'capabilities');
    expect(exact([pointerBody,key('Any')]).frameworkEvents).toEqual([pointerBody,key('Any')]);
    expect(() => exact([pointer])).toThrow(/pointer input requires a component/);
    expect(() => exact([{...pointerBody,component:'other'}])).toThrow(/declared input component on the selected surface/);
    const without = {...inventory(layer),surfaceInput:surfaceInputInventory(display(layer)).check};
    expect(() => compileScopedCapabilities({frameworkEvents:[key('Any')]},without,'capabilities')).toThrow(/keyboard input requires an input component/);
  }
});

test('component inventory enforces integer bounds, declaration order and unique primary canvas links', () => {
  const lower = (rows: unknown) => compileInputComponents(rows,undefined);
  const disabled: InputComponent = {id:'zero',surface:'main',rect:[65536,-65536,65536,0]};
  expect(lower([disabled,body])).toEqual([disabled,body]);
  expect(() => lower([])).toThrow(/expected 1–64/);
  expect(() => lower(Array.from({length:65},(_,i) => ({...body,id:`component-${i}`})))).toThrow(/expected 1–64/);
  expect(() => lower([body,{...body}])).toThrow(/unique portable/);
  expect(() => lower([{...body,surface:'unknown'}])).toThrow(/declared regular, overlay or wallpaper surface/);
  for (const rect of [[65537,0,1,1],[0,-65537,1,1],[0,0,65537,1],[0,0,-1,1],[0.5,0,1,1],[0,0,1,1,1]])
    expect(() => lower([{...body,rect}])).toThrow(/expected \[x,y,w,h\] integers/);
  expect(() => lower([{...disabled,canvasItem:'sprite'}])).toThrow(/positive initial dimensions/);
  expect(() => lower([{...body,canvasItem:'sprite'},{...body,id:'other',canvasItem:'sprite'}])).toThrow(/unique canvas item binding/);
  const two = {surfaces:[...display('wallpaper').surfaces,...display('regular','other').surfaces]};
  expect(() => compileInputComponents([{...body,surface:'other',canvasItem:'sprite'}],two)).toThrow(/primary surface/);
  fixture(root => {
    fs.mkdirSync(join(root,'pages'));
    fs.writeFileSync(join(root,'pages','index.html'),'<p>Local page</p>');
    const page = {entry:'pages/index.html',width:140,height:72};
    const localDamage = {shaderGlobal:'state',equals:[0,0,0,1] as [number,number,number,number]};
    const {surfaces,files} = compileWebSurfaces(root,[
      {...page,id:'hud',canvasItem:'sprite'}, {...page,id:'screen',spatial:true,network:'offline',localDamage},
      {...page,id:'other',spatial:true,network:'browser'},
    ],new Map([['state',{type:'vec4' as const,value:localDamage.equals}]]));
    expect([...files.keys()]).toEqual(['web/0/index.html']);
    expect(surfaces?.map(row => row.network)).toEqual(['browser','offline','browser']);
    expect(surfaces?.[1]?.localDamage).toEqual(localDamage);
    for (const network of [null,false,0,'','Browser','offline ',['browser'],{}])
      expect(() => compileWebSurfaces(root,[{...page,id:'hud',canvasItem:'sprite',network}],new Map()))
        .toThrow(/webSurfaces\[0\]\.network/);
    validateWebCanvasTargets(surfaces,new Map([['sprite',{webBindable:true,w:140,h:72}]]));
    const links = [{...body,canvasItem:'sprite'}, {...body,id:'screen-input',webSurface:'screen'}];
    expect(compileInputComponents(links,undefined,surfaces)).toEqual(links);
    expect(() => compileInputComponents([{...body,webSurface:'hud'}],undefined,surfaces)).toThrow(/spatial web surface/);
  });
});

test('component support and transparent canvas require versioned numeric Player attestation', () => {
  const bare: Parameters<typeof validatePlayerCapabilities>[1] = {
    format:'domiro.app/1',projectId:'test.input',revision:'a'.repeat(64),scene:'scene.tri',pose:'rest',tools:[],
  };
  const report = {format:'domiro.player-check/1'};
  for (const inputComponents of [undefined,true,'1',2]) {
    expect(() => validatePlayerCapabilities(JSON.stringify({...report,inputComponents}),{...bare,inputComponents:[body]},'Player'))
      .toThrow(/packaged input components or transparent canvas/);
    expect(() => validatePlayerCapabilities(JSON.stringify({...report,inputComponents}),bare,'Player',false,false,false,false,true))
      .toThrow(/packaged input components or transparent canvas/);
  }
  expect(validatePlayerCapabilities(JSON.stringify({...report,inputComponents:1}),{...bare,inputComponents:[body]},'Player'))
    .toEqual({includesPanelRuntime:false});
});

const inputCli = process.env.DOMIRO_TEST_INPUT_CLI;
test.skipIf(!windows || !inputCli)('real CLI packages wallpaper/overlay hit components and component-bound canvas', () => {
  fixture((root,configure,scratch) => {
    const exe = resolve(inputCli!);
    const output = join(scratch,'release');
    const run = (...args: string[]) => Bun.spawnSync([exe,...args], {cwd:scratch,timeout:30_000});
    const lower = () => {
      fs.rmSync(output,{recursive:true,force:true});
      const result = run('build','--project',root,'--output',output);
      if (result.exitCode !== 0) throw Error(result.stderr.toString());
      return JSON.parse(fs.readFileSync(join(output,'app.manifest.json'),'utf8'));
    };
    fs.writeFileSync(join(root,'sprite.gdshader'),'shader_type canvas_item; void fragment() { COLOR=vec4(1.0,0.0,0.0,1.0); }');
    const item = {id:'sprite',rect:[20,30,140,72],shader:'sprite.gdshader'};
    const inputComponents = [{...body,canvasItem:'sprite'},{...body,id:'top'}];
    for (const layer of ['wallpaper','overlay']) {
      const placement = display(layer);
      const visible = {...placement,surfaces:[{...placement.surfaces[0],transparent:true}]};
      const base = {display:visible,inputComponents,canvasItems:[item]};
      configure({...base,behaviors:bindings([pointerBody,{...pointer,component:'top'}],[key('ArrowLeft')])});
      const manifest = lower();
      expect(manifest.inputComponents).toEqual(inputComponents);
      expect(manifest.scriptProperties).toEqual([{program:'one',runtime:'js',target:{kind:'component.rect',id:'body'},access:'readWrite'}]);
      expect(JSON.parse(fs.readFileSync(join(output,behaviorSourceFile),'utf8')).behaviors.map((row:{capabilities:{frameworkEvents:object[]}}) =>
        row.capabilities.frameworkEvents)).toEqual([[pointerBody,{...pointer,component:'top'}],[key('ArrowLeft')]]);
      const headless = run('run',output);
      expect(headless.exitCode).not.toBe(0);
      expect(headless.stderr.toString()).toMatch(/surface input requires the Windows desktop Player/);
    }
    const base = {display:display('wallpaper'),inputComponents,canvasItems:[item]};
    configure({...base,canvasItems:[{...item,rect:[20,30,139,72]}]});
    expect(lower).toThrow(/initial component width and height must equal/);
    for (const patch of [{transform:[1,0,0,2,0,0]},{clip:[0,0,1,1]}]) {
      configure({...base,canvasItems:[{...item,...patch}]});
      expect(lower).toThrow(/requires an identity 2x2 affine and no extra clip/);
    }
    configure({...base,canvasItems:[{...item,id:'unknown'}]});
    expect(lower).toThrow(/expected a declared primary canvas item/);
    configure({...base,display:display('overlay')});
    expect(lower).toThrow(/canvasItems require a regular, wallpaper or transparent overlay/);
    configure({...base,inputComponents:undefined});
    expect(lower().inputComponents).toBeUndefined(); // Wallpaper primary canvas need not opt in to input.
  });
},90_000);

test.skipIf(!windows)('sealed native selectors resolve components on their displayed surface', () => {
  const route = pointerBody;
  const manifest = {display:display('wallpaper'),inputComponents:[body]};
  const descriptor = {format:nativeFrameFormat, modules:[{model:'one',library:'native-frame-0.dll',sha256:'1'.repeat(64),refs:[],
    capabilities:{frameworkEvents:[route]}}]};
  expect(readNativeFrameDescriptor(descriptor,[],manifest).modules[0]?.capabilities?.frameworkEvents).toEqual([route]);
  expect(() => readNativeFrameDescriptor(descriptor,[],{...manifest,inputComponents:undefined})).toThrow(/declared input component on the selected surface/);
  expect(() => readNativeFrameDescriptor(descriptor,[],{...manifest,display:display('wallpaper','different')})).toThrow(/declared regular, overlay or wallpaper surface/);
});

test('preflight refuses captured JS desktop input before headless host lookup', async () => {
  const root = fs.mkdtempSync(join(tmpdir(),'domiro-headless-input-'));
  try {
    const source = JSON.stringify({behaviors:[{capabilities:{frameworkEvents:[pointer]}}]});
    fs.writeFileSync(join(root,behaviorSourceFile),source);
    fs.writeFileSync(join(root,'app.manifest.json'),JSON.stringify({format:'domiro.app/1',projectId:'input-proof',tools:[],
      behavior:{source:behaviorSourceFile,sha256:contentDigest(source)}}));
    await expect(runControl(['run',root])).rejects.toThrow(/surface input requires the Windows desktop Player/);
    fs.writeFileSync(join(root,'app.manifest.json'),JSON.stringify({format:'domiro.app/1',projectId:'input-proof',tools:[],inputComponents:[body]}));
    await expect(runControl(['run',root])).rejects.toThrow(/input components.*--desktop/);
    fs.writeFileSync(join(root,'app.manifest.json'),JSON.stringify({format:'domiro.app/1',projectId:'web-proof',tools:[],
      webSurfaces:[{id:'screen',spatial:true}]}));
    await expect(runControl(['run',root])).rejects.toThrow(/web surfaces.*--desktop/);
  } finally { fs.rmSync(root,{recursive:true,force:true}); }
});
