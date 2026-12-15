import { supportsDesktopSurfaces } from './runtime-paths';

export const surfaceInputTypes = ['input.pointer', 'input.key'] as const;
export type SurfaceInputType = typeof surfaceInputTypes[number];

export const surfaceInputNamespace = (type: string) => type.startsWith('input.');
export const isSurfaceInputType = (type: string): type is SurfaceInputType =>
  surfaceInputTypes.some(name => type === name);

// Parity with js-host/input_keys.hpp, including raw VK aliases of W3C names.
const namedVk = new Map<number,string>([
  [0x08,'Backspace'],[0x09,'Tab'],[0x0d,'Enter'],[0x13,'Pause'],[0x14,'CapsLock'],
  [0x1b,'Escape'],[0x20,'Space'],[0x21,'PageUp'],[0x22,'PageDown'],[0x23,'End'],[0x24,'Home'],
  [0x25,'ArrowLeft'],[0x26,'ArrowUp'],[0x27,'ArrowRight'],[0x28,'ArrowDown'],
  [0x2c,'PrintScreen'],[0x2d,'Insert'],[0x2e,'Delete'],
  [0x5b,'MetaLeft'],[0x5c,'MetaRight'],[0x5d,'ContextMenu'],[0x5f,'Sleep'],
  [0x6a,'NumpadMultiply'],[0x6b,'NumpadAdd'],[0x6c,'NumpadComma'],
  [0x6d,'NumpadSubtract'],[0x6e,'NumpadDecimal'],[0x6f,'NumpadDivide'],
  [0x90,'NumLock'],[0x91,'ScrollLock'],
  [0xa0,'ShiftLeft'],[0xa1,'ShiftRight'],[0xa2,'ControlLeft'],[0xa3,'ControlRight'],
  [0xa4,'AltLeft'],[0xa5,'AltRight'],
  [0xa6,'BrowserBack'],[0xa7,'BrowserForward'],[0xa8,'BrowserRefresh'],[0xa9,'BrowserStop'],
  [0xaa,'BrowserSearch'],[0xab,'BrowserFavorites'],[0xac,'BrowserHome'],
  [0xad,'AudioVolumeMute'],[0xae,'AudioVolumeDown'],[0xaf,'AudioVolumeUp'],
  [0xb0,'MediaTrackNext'],[0xb1,'MediaTrackPrevious'],[0xb2,'MediaStop'],[0xb3,'MediaPlayPause'],
  [0xb4,'LaunchMail'],[0xb5,'MediaSelect'],[0xb6,'LaunchApp1'],[0xb7,'LaunchApp2'],
  [0xba,'Semicolon'],[0xbb,'Equal'],[0xbc,'Comma'],[0xbd,'Minus'],[0xbe,'Period'],
  [0xbf,'Slash'],[0xc0,'Backquote'],[0xdb,'BracketLeft'],[0xdc,'Backslash'],
  [0xdd,'BracketRight'],[0xde,'Quote'],[0xe2,'IntlBackslash'],
]);
export const surfaceNamedKeys = ['Any', 'NumpadEnter', ...namedVk.values()];
const keyNames = new Set(surfaceNamedKeys);
export const surfaceKeyFamilies = ['Key[A-Z]', 'Digit[0-9]', 'F([1-9]|1[0-9]|2[0-4])', 'Numpad[0-9]',
  'VK([1-9]|[1-9][0-9]|1[0-9]{2}|2[0-4][0-9]|25[0-4])'] as const;
const keyFamily = new RegExp(`^(?:${surfaceKeyFamilies.join('|')})$`);
export const validSurfaceKey = (value: unknown): value is string =>
  typeof value === 'string' && (keyNames.has(value) || (value.length <= 9 && keyFamily.test(value) && !/\s/.test(value)));

export function canonicalSurfaceKey(code: string) {
  if (!code.startsWith('VK')) return code;
  const vk = Number(code.slice(2));
  if (vk >= 0x41 && vk <= 0x5a) return `Key${String.fromCharCode(vk)}`;
  if (vk >= 0x30 && vk <= 0x39) return `Digit${vk - 0x30}`;
  if (vk >= 0x60 && vk <= 0x69) return `Numpad${vk - 0x60}`;
  if (vk >= 0x70 && vk <= 0x87) return `F${vk - 0x70 + 1}`;
  return namedVk.get(vk) ?? code;
}

export const inputComponentIdPattern = '^[A-Za-z0-9._:-]{1,96}$';
export const inputComponentRectLimit = 65536;
const portableId = new RegExp(inputComponentIdPattern);
export const validInputComponentId = (value: unknown): value is string =>
  typeof value === 'string' && portableId.test(value) && !/\s/.test(value);

export type InputComponent = { id: string; surface: string; rect: [number,number,number,number]; canvasItem?: string; webSurface?: string };
export type SurfaceInputSelector = { type: 'input.pointer'; surface: string; component?: string } |
  { type: 'input.key'; surface: string; key: string };

function record(value: unknown): value is Record<string, unknown> {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

export function parseSurfaceInputSelector(value: Record<string, unknown>, type: SurfaceInputType, at: string): SurfaceInputSelector {
  if (process.platform !== 'win32') throw Error(`${at}: surface input requires the Windows desktop Player`);
  const allowed = type === 'input.key' ? ['type', 'surface', 'key'] : ['type', 'surface', 'component'];
  if (Object.keys(value).some(name => !allowed.includes(name))) throw Error(`${at}: unsupported surface input selector field`);
  const {surface, component, key} = value;
  if (!validInputComponentId(surface)) throw Error(`${at}.surface: expected an exact surface ID`);
  if (type === 'input.pointer') {
    if (Object.hasOwn(value,'component') && !validInputComponentId(component))
      throw Error(`${at}.component: expected an exact input component ID`);
    return {type,surface,...(typeof component === 'string' && {component})};
  }
  if (!validSurfaceKey(key)) throw Error(`${at}.key: expected a supported W3C code, VK1–VK254, or Any`);
  return {type,surface,key};
}

function surfaceLayers(display: unknown) {
  const layers = new Map<string, unknown>();
  if (display === undefined) layers.set('main', 'regular');
  else if (record(display) && Array.isArray(display.surfaces))
    for (const row of display.surfaces) if (record(row) && validInputComponentId(row.id)) layers.set(row.id,row.layer);
  return layers;
}

export function compileInputComponents(value: unknown, display: unknown, webSurfaces?: unknown): InputComponent[] | undefined {
  if (value === undefined) return;
  if (!supportsDesktopSurfaces) throw Error('inputComponents: requires a Windows or Linux x64 desktop Player');
  if (!Array.isArray(value) || value.length < 1 || value.length > 64) throw Error('inputComponents: expected 1–64 components');
  const layers = surfaceLayers(display);
  const primary = layers.keys().next().value;
  const ids = new Set<string>(), linked = new Set<string>(), linkedPages = new Set<string>();
  return value.map((raw,index) => {
    const at = `inputComponents[${index}]`;
    if (!record(raw) || Object.keys(raw).some(key => !['id','surface','rect','canvasItem','webSurface'].includes(key)))
      throw Error(`${at}: expected only id, surface, rect and optional canvasItem or webSurface`);
    const {id,surface,rect,canvasItem,webSurface} = raw;
    if (!validInputComponentId(id) || ids.has(id)) throw Error(`${at}.id: expected a unique portable input component ID`);
    ids.add(id);
    if (!validInputComponentId(surface) || !['regular','overlay','wallpaper'].includes(layers.get(surface) as string))
      throw Error(`${at}.surface: expected a declared regular, overlay or wallpaper surface`);
    if (!Array.isArray(rect) || rect.length !== 4 || Array.from(rect).some((value,i) => !Number.isInteger(value) ||
        value < (i < 2 ? -inputComponentRectLimit : 0) || value > inputComponentRectLimit))
      throw Error(`${at}.rect: expected [x,y,w,h] integers, x/y in ±65536 and w/h in 0–65536 px`);
    if (Object.hasOwn(raw,'canvasItem')) {
      if (Object.hasOwn(raw,'webSurface')) throw Error(`${at}: canvasItem and webSurface are mutually exclusive`);
      if (!validInputComponentId(canvasItem) || linked.has(canvasItem) || surface !== primary)
        throw Error(`${at}.canvasItem: expected a unique canvas item binding on the primary surface`);
      if (!rect[2] || !rect[3]) throw Error(`${at}.rect: canvas-bound components require positive initial dimensions`);
      linked.add(canvasItem);
    } else if (Object.hasOwn(raw,'webSurface')) {
      if (!validInputComponentId(webSurface) || linkedPages.has(webSurface) || surface !== primary ||
          !Array.isArray(webSurfaces) || !webSurfaces.some(page => record(page) && page.spatial === true &&
            page.id === webSurface && !Object.hasOwn(page,'canvasItem')))
        throw Error(`${at}.webSurface: expected a unique spatial web surface binding on the primary surface`);
      if (!rect[2] || !rect[3]) throw Error(`${at}.rect: web-bound components require positive initial dimensions`);
      linkedPages.add(webSurface);
    }
    return {id,surface,rect:rect as InputComponent['rect'],...(typeof canvasItem === 'string' && {canvasItem}),
      ...(typeof webSurface === 'string' && {webSurface})};
  });
}

export function surfaceInputInventory(display: unknown, components: readonly InputComponent[] = []) {
  const layers = surfaceLayers(display);
  const componentSurface = new Map(components.map(row => [row.id,row.surface]));
  const surfacesWithComponents = new Set(componentSurface.values());
  return { check(selector: SurfaceInputSelector, at: string) {
    const {surface} = selector;
    const layer = layers.get(surface);
    if (layer !== 'regular' && layer !== 'overlay' && layer !== 'wallpaper')
      throw Error(`${at}.surface: expected a declared regular, overlay or wallpaper surface`);
    if (selector.type === 'input.pointer') {
      if (selector.component !== undefined && componentSurface.get(selector.component) !== surface)
        throw Error(`${at}.component: expected a declared input component on the selected surface`);
      if (selector.component === undefined && layer !== 'regular')
        throw Error(`${at}.component: ${layer} pointer input requires a component`);
    } else if (layer !== 'regular' && !surfacesWithComponents.has(surface)) {
      throw Error(`${at}.surface: ${layer} keyboard input requires an input component on the selected surface`);
    }
  } };
}

// canvasItems in the manifest also covers panel-only mounts; only primary quads
// on a newly admitted layer need the inputComponents capability.
export function primaryCanvasNeedsInputComponents(display: unknown) {
  if (!record(display) || !Array.isArray(display.surfaces)) return false;
  const primary: unknown = display.surfaces[0];
  return record(primary) && (primary.layer !== 'regular' || primary.transparent === true);
}

export const sceneHasPrimaryCanvas = (scene: string) => /^canvas_(?:masked_)?quad(?:_maps)? /m.test(scene);

export function hasSurfaceInputCapabilities(capabilities: unknown): boolean {
  return record(capabilities) && Array.isArray(capabilities.frameworkEvents) &&
    capabilities.frameworkEvents.some(route => record(route) && typeof route.type === 'string' && surfaceInputNamespace(route.type));
}

export function packedBehaviorHasSurfaceInput(input: unknown): boolean {
  return record(input) && Array.isArray(input.behaviors) &&
    input.behaviors.some(binding => record(binding) && hasSurfaceInputCapabilities(binding.capabilities));
}
