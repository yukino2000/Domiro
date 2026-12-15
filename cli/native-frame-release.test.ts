import { expect, test } from 'bun:test';
import { validatePlayerCapabilities } from './app-pack';
import { compileScopedCapabilities, type ScopedBehaviorCapabilities } from './behavior';
import { type CompiledNativeFrame, nativeFrameBindingsRequired, nativeFrameFormat, nativeFrameHeadlessError, nativeFrameSdkSupported,
  readNativeFrameDescriptor, validateNativeFrameHostBindings } from './native-frame-release';

type Manifest = Parameters<typeof validatePlayerCapabilities>[1];
const bare: Manifest = {
  format:'domiro.app/1',projectId:'test.native',revision:'a'.repeat(64),scene:'scene.tri',pose:'rest',tools:[],
};
const module = { model: 'pet', library: `native-frame-0.${process.platform === 'win32' ? 'dll' : 'so'}`,
  sha256: 'a'.repeat(64), refs: [] };
function descriptor<T = never>(caps?: T): {
  format: typeof nativeFrameFormat; modules: (typeof module & { capabilities?: T })[];
} {
  return { format: nativeFrameFormat, modules: [{ ...module, ...(caps === undefined ? {} : {capabilities:caps}) }] };
}
const event = { type:'pet.signal', scope:'current-user', publisher:{ program:'pet', runtime:'native' },
  description:'Pet signal', payloadSchema:{type:'object'}, visibility:'public' } satisfies NonNullable<Manifest['events']>[number];
const inventory = {
  events:[event], panels:[{id:'controls'}], viewports:[{id:'main'}],
  deformation:[{instance:'pet',mesh:'pet.mesh.json'}], propertyClips:[{id:'walk'}], inboundMessages:[{type:'note'}],
  webSurfaces:[{id:'page:main'}],
};
const tools = [{name:'wait'}];

test('native authority validates exact subjects and reserves nonpublic subscriptions', () => {
  const local = {panel:'controls',node:'submit',type:'button.press'} as const;
  const shape: ScopedBehaviorCapabilities = { events:[event.type], localEvents:[local], uiText:[{panel:'controls',node:'root'}],
    projection:[{viewport:'main',world:true},{viewport:'main',instance:'pet',mesh:'pet.mesh.json',joint:'jaw'}],
    frameworkEvents:[{type:'action.completed',action:'wait'},{type:'message.note'},{type:'property.started',clip:'walk'},
      {type:'web.message',page:'page:main'}] };
  const parse = (caps: unknown, packed = inventory) => readNativeFrameDescriptor(descriptor(caps), tools, packed);
  expect(parse(shape).modules[0]?.capabilities).toEqual(shape);
  for (const invalid of [{}, {actions:[]}, {properties:[]}, {positions:'write'}, {events:null}, {events:['pet.*']},
    {events:[event.type,event.type]}, {localEvents:[local,local]}, {uiText:[{panel:'other',node:'root'}]},
    {projection:[{viewport:'missing',world:true}]}, {projection:[{viewport:'main',world:true,instance:'pet'}]},
    {projection:[{viewport:'main',instance:'pet',mesh:'foreign',joint:'jaw'}]}, {frameworkEvents:[{type:'message.undeclared'}]},
    {frameworkEvents:[{type:'property.started',clip:'missing'}]},
    {frameworkEvents:[{type:'web.message',page:'page:other'}]}]) {
    expect(() => parse(invalid)).toThrow(/capabilit/);
  }
  for (const type of ['button.press','message.note','action.completed','web.message']) {
    expect(() => parse({events:[type]}, {...inventory,events:[{...event,type}]})).toThrow(/internal event types/);
  }
  expect(() => parse({events:Array.from({length:16},(_,i)=>`business.${i}`),localEvents:[local]}, {
    ...inventory,events:Array.from({length:16},(_,i)=>({...event,type:`business.${i}`})),
  })).toThrow(/16 distinct/);
  expect(() => compileScopedCapabilities({localEvents:[local]}, {events:new Set(),actions:new Set(),localEvent:()=>false}, 'nativeFrame.capabilities'))
    .toThrow(/unsupported local control selector/);
});

test('sealed native publishers cannot borrow a JS identity or add static payload', () => {
  for (const malformed of [{...event,publisher:{program:'not-native',runtime:'native'}},
    {...event,publisher:{program:'pet',runtime:'js'}}, {...event,publisher:{...event.publisher,marker:'m'}}, {...event,payload:{}}]) {
    expect(() => readNativeFrameDescriptor(descriptor(), tools, {events:[malformed]})).toThrow(/native program publisher|publisher/);
  }
  expect(readNativeFrameDescriptor(descriptor(), tools, {events:[event]}).modules[0]).not.toHaveProperty('capabilities');
});

test('SDK and Player refuse scope or publisher opt-ins on pre-capability versions', () => {
  for (const sdkAbi of [undefined,2,3,'4']) expect(() => nativeFrameSdkSupported({sdkAbi}, false, true, 'frame.dll')).toThrow(/ABI 4/);
  nativeFrameSdkSupported({sdkAbi:2}, false, false, 'frame.dll');
  nativeFrameSdkSupported({sdkAbi:3}, true, false, 'frame.dll');
  nativeFrameSdkSupported({sdkAbi:4}, true, true, 'frame.dll');
  const report = {format:'domiro.player-check/1',directExecution:1,nativeFrame:1,programPublisher:1};
  const check = (frame: CompiledNativeFrame['descriptor'], events?: Manifest['events'], flags = {}) =>
    validatePlayerCapabilities(JSON.stringify({...report,...flags}), {...bare,nativeFrame:frame,events}, 'player');
  const projection = descriptor({projection:[{viewport:'main',world:true as const}]});
  expect(() => check(projection)).toThrow(/native frame capabilities/);
  expect(() => check(projection, undefined, {nativeFrameCapabilities:true})).toThrow(/native frame capabilities/);
  expect(() => check(descriptor(), [event], {nativeFrameCapabilities:1})).toThrow(/native frame events/);
  check(descriptor(), [event], {nativeFrameCapabilities:1,nativeFrameEvents:1});
});

test('headless grants permit Host events but refuse desktop services', () => {
  const error = (caps?: unknown) => nativeFrameHeadlessError(readNativeFrameDescriptor(descriptor(caps),tools,inventory));
  expect(error({events:[event.type], localEvents:[], frameworkEvents:[{type:'action.completed',action:'wait'},
    {type:'connection.changed'},{type:'message.note'}]})).toBeUndefined();
  for (const scoped of [{projection:[{viewport:'main',world:true}]},{uiText:[{panel:'controls',node:'root'}]},
    {localEvents:[{panel:'controls',node:'submit',type:'button.press'}]}, {frameworkEvents:[{type:'panel.shown',panel:'controls'}]},
    {frameworkEvents:[{type:'property.completed',clip:'walk'}]}, {frameworkEvents:[{type:'animation.completed',instance:'pet',clip:'rest'}]},
    {frameworkEvents:[{type:'web.message',page:'page:main'}]}])
    expect(error(scoped)).toMatch(/desktop Player/);
});

test('signed native controller is not a scene model and cannot request its handles', () => {
  const row = {...module, model:'compose', controller:true as const};
  const parse = (patch = {}, behaviorModels: unknown = [], entries?: unknown[]) =>
    readNativeFrameDescriptor({format:nativeFrameFormat,modules:entries ?? [{...row,...patch}]},tools,{behaviorModels});
  expect(parse().modules[0]).toEqual(row);
  expect(() => parse({controller:false})).toThrow(/identity/);
  expect(() => parse({controller:1})).toThrow(/identity/);
  expect(() => parse({model:'non/ascii-id'})).toThrow(/identity/);
  expect(() => parse({}, [{id:'compose'}])).toThrow(/identity/);
  expect(() => parse({controller:undefined})).toThrow(/identity/);
  expect(() => parse({refs:[{alias:'pet',model:'pet',writable:false}]}, [{id:'pet'}])).toThrow(/cannot hold model references/);
  expect(() => parse({capabilities:{positions:'read'}})).toThrow(/only a model binding/);
  expect(() => parse({},false)).toThrow(/model inventory/);
  expect(() => parse({},[],[row,{...row,library:row.library.replace('-0.','-1.')}])).toThrow(/duplicate/);
});

test('read-only self preserves independently writable refs and gates both consumers', () => {
  const readonly: CompiledNativeFrame['descriptor'] = {format:nativeFrameFormat,modules:[{...module,capabilities:{positions:'read'},
    refs:[{alias:'other',model:'other',writable:true}]}]};
  const parsed = readNativeFrameDescriptor(readonly,tools,{behaviorModels:[{id:'pet'},{id:'other'}]});
  expect(parsed).toEqual(readonly);
  expect(() => readNativeFrameDescriptor(readonly,tools,{behaviorModels:[{id:'other'}]})).toThrow(/identity/);
  const controller = readNativeFrameDescriptor({format:nativeFrameFormat,modules:[{...module,controller:true}]},
    tools,{behaviorModels:[]});
  for (const frame of [parsed,controller]) {
    expect(nativeFrameBindingsRequired({nativeFrame:frame})).toBe(true);
    const manifest = {...bare,nativeFrame:frame};
    for (const nativeFrameBindings of [undefined,true,2,'1']) {
      expect(() => validatePlayerCapabilities(JSON.stringify({format:'domiro.player-check/1',directExecution:1,nativeFrame:1,nativeFrameBindings}),
        manifest,'Player')).toThrow(/native frame bindings/);
      expect(() => validateNativeFrameHostBindings({protocol:'domiro.run/1',nativeFrameBindings}, 'Host')).toThrow(/native frame bindings/);
    }
    expect(validatePlayerCapabilities(JSON.stringify({format:'domiro.player-check/1',directExecution:1,nativeFrame:1,nativeFrameBindings:1}),
      manifest,'Player')).toEqual({includesPanelRuntime:false});
  }
});
