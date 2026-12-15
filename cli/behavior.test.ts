import { expect, test } from 'bun:test';
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { initProject } from './init';
import { inspectScene } from './assets';
import { planAuthoredBehavior, type LocalBehaviorEvent } from './behavior';
import { lowerBehaviorTypeScript } from './behavior-typescript';

const windows = process.platform === 'win32';
const exe = windows ? '.exe' : '';
const library = windows ? '.dll' : '.so';
const dist = resolve(import.meta.dir, '../dist');
const jsCli = process.env.DOMIRO_TEST_ENGINE_CLI;
const hasJsHost = !!jsCli || fs.existsSync(join(dist, 'engines.json'));
const nativeFixture = process.env.DOMIRO_TEST_NATIVE_BEHAVIOR_LIBRARY;
const hasNativeHost = fs.existsSync(join(dist, `domiro-native-behavior${exe}`));
const script = `self => (scene, dt) => {
  const [[x, y, z]] = scene.readPositions([self]);
  scene.writePositions([[self, x + 4 * dt, y, z]]);
}`;
const typedScript = `function(self: unknown): (scene: {
  readPositions(ids: unknown[]): [number, number, number][];
  writePositions(rows: [unknown, number, number, number][]): void;
}, dt: number) => void {
  return (scene, dt) => {
    const [[x, y, z]] = scene.readPositions([self]);
    const speed: number = 4;
    scene.writePositions([[self, x + speed * dt, y, z]]);
  };
};`;

function fixture(cli: string | null | undefined = jsCli) {
  const dir = fs.realpathSync.native(fs.mkdtempSync(join(tmpdir(), 'domiro-behavior-test-')));
  const root = join(dir, 'project');
  const manifest = initProject(root).source;
  const original = JSON.parse(fs.readFileSync(manifest, 'utf8'));
  const output = join(dir, 'behavior-build');
  fs.writeFileSync(join(root, 'move.js'), script);
  function configure(modules: object[] = [{ model: 'desk-01', module: 'move.js' }]) {
    fs.writeFileSync(manifest, JSON.stringify({ ...original, behaviors: { modules, fixedStep: { dt: 0.25, steps: 2 } } }));
  }
  function run(action: 'preview' | 'build') {
    const args = [action, '--project', root, ...(action === 'build' ? ['--output', output] : [])];
    const child = spawnSync(cli ?? process.execPath, [...(cli ? [] : ['--no-env-file', resolve(import.meta.dir, 'domiro.ts')]), 'behavior', ...args], {
      cwd: dir, encoding: 'utf8', timeout: 45_000,
    });
    if (child.error || child.status === null) throw Error(`${action} did not exit normally: ${child.error ?? child.signal}; ${child.stderr}`);
    return { status: child.status, error: child.stderr.trim(), result: child.stdout ? JSON.parse(child.stdout) : undefined };
  }
  configure();
  return { dir, root, output, configure, run, cleanup: () => fs.rmSync(dir, { recursive: true, force: true }) };
}

test('authored behavior capabilities only preserve exact declared IDs and change the release identity', () => {
  const f = fixture();
  try {
    const scene = inspectScene(f.root);
    const inventory = { events: new Set(['form.submit', 'bad*']), actions: new Set(['animate']) };
    const module = { model: 'desk-01', module: 'move.js' };
    const modulePlan = (events: string[], actions: string[]) => planAuthoredBehavior(f.root, scene.projectId,
      { modules: [{ ...module, capabilities: { events, actions } }] }, scene, false, inventory);
    const plain = planAuthoredBehavior(f.root, scene.projectId, { modules: [module] }, scene, false, inventory);
    const approved = modulePlan(['form.submit'], ['animate']);
    expect(approved.input.behaviors[0]?.capabilities).toEqual({ events: ['form.submit'], actions: ['animate'] });
    expect(approved.input.releaseId).not.toBe(plain.input.releaseId);
    expect(() => modulePlan(['Form.Submit'], [])).toThrow('undeclared capability ID');
    expect(() => modulePlan(['form.submit', 'form.submit'], [])).toThrow('duplicate');
    expect(() => modulePlan(['bad*'], [])).toThrow('invalid');
    expect(() => modulePlan([], ['missing'])).toThrow('undeclared capability ID');
  } finally {
    f.cleanup();
  }
});

test('local control event grants are exact, private, and part of the behavior release identity', () => {
  const f = fixture();
  try {
    const scene = inspectScene(f.root);
    const selected: LocalBehaviorEvent = { panel: 'editor', node: 'message', type: 'entry.submit' };
    const inventory = {
      events: new Set<string>(), actions: new Set<string>(),
      localEvent: (r: typeof selected) => r.panel === selected.panel && r.node === selected.node && r.type === selected.type,
    };
    const plan = (localEvents: unknown, events: string[] = []) => planAuthoredBehavior(f.root, scene.projectId, {
      modules: [{ model: 'desk-01', module: 'move.js', capabilities: { localEvents, events } }],
    }, scene, false, inventory);
    const approved = plan([selected]);
    expect(approved.input.behaviors[0]?.capabilities?.localEvents).toEqual([selected]);
    expect(approved.input.releaseId).not.toBe(plan([]).input.releaseId);
    expect(() => plan([selected], ['entry.submit'])).toThrow(/undeclared capability ID/);
    expect(() => plan([{ ...selected, node: 'other' }])).toThrow(/unsupported local control selector/);
    expect(() => plan([{ ...selected, type: 'button.press' }])).toThrow(/unsupported local control selector/);
    expect(() => plan([{ ...selected, rawText: true }])).toThrow(/unsupported/);
    expect(() => plan([selected, selected])).toThrow(/duplicate/);
  } finally {
    f.cleanup();
  }
});

test('framework grants bind exact subjects and cannot be widened into public subscriptions', () => {
  const f = fixture();
  try {
    const scene = inspectScene(f.root);
    const wave = { type: 'action.completed', action: 'wave' };
    const note = { type: 'message.note' };
    const web = { type: 'web.message', page: 'page:main' };
    const inventory = {
      events: new Set(['action.completed', web.type]), actions: new Set<string>(),
      webPages: new Set([web.page, 'page:other']),
      frameworkEvent: (row: { type: string; action?: string }) =>
        (row.type === wave.type && row.action === wave.action) || row.type === note.type,
    };
    const plan = (frameworkEvents: unknown, events?: string[]) => planAuthoredBehavior(f.root, scene.projectId,{
      modules: [{program:'main',module:'move.js',capabilities:{frameworkEvents,events}}],
    },scene,false,inventory);
    const results = plan([wave,note,web]);
    expect(results.input.behaviors[0]?.capabilities?.frameworkEvents).toEqual([wave,note,web]);
    expect(results.input.releaseId).not.toBe(plan([wave,note,{...web,page:'page:other'}]).input.releaseId);
    for (const invalid of [[{...wave,action:'other'}],[{...wave,action:'*'}],[wave,wave],[{...note,panel:'fake'}],
                           [{type:'message.undeclared'}],[{type:'animation.started',instance:'pet'}],
                           [{type:web.type}],[{...web,page:'*'}],[{...web,page:'Page:main'}],
                           [{...web,page:'missing'}],[{...web,action:'extra'}],[web,web]]) {
      expect(() => plan(invalid)).toThrow(/frameworkEvents/);
    }
    expect(() => plan([wave],['action.completed'])).toThrow(/capabilities\.events/);
    expect(() => plan([web],[web.type])).toThrow(/internal event types/);
  } finally {
    f.cleanup();
  }
});

test('readonly position authorization distinguishes readers from default writers and rejects malformed grants', () => {
  const f = fixture();
  try {
    const scene = inspectScene(f.root);
    const plan = (capabilities: unknown) => planAuthoredBehavior(f.root, scene.projectId, {
      modules: [{ model: 'desk-01', module: 'move.js', capabilities }],
    }, scene, false);
    const writer = plan({ events: [], actions: [] });
    const readonly = plan({ events: [], actions: [], positions: 'read' });
    expect(readonly.input.releaseId).not.toBe(writer.input.releaseId);
    expect(Object.hasOwn(writer.input.behaviors[0]!.capabilities!, 'positions')).toBe(false);
    expect(readonly.input.behaviors[0]!.capabilities!.positions).toBe('read');
    for (const positions of ['write', 'Read', '', true, null, undefined, ['read']]) {
      expect(() => plan({ events: [], actions: [], positions })).toThrow('capabilities.positions');
    }
    expect(() => plan({ events: [], actions: [], positions: 'read', other: true })).toThrow('unsupported field');
  } finally {
    f.cleanup();
  }
});


test('behavior cannot read parent or symlinked external source', () => {
  const f = fixture();
  try {
    f.configure([{ model: 'desk-01', module: '../outside.js' }]);
    expect(f.run('preview').error).toContain('project-relative file path');
    const outside = join(f.dir, 'outside');
    fs.mkdirSync(outside);
    fs.writeFileSync(join(outside, 'outside.js'), script);
    fs.symlinkSync(outside, join(f.root, 'linked'), windows ? 'junction' : 'dir');
    f.configure([{ model: 'desk-01', module: 'linked/outside.js' }]);
    expect(f.run('build').error).toContain('file inside the project root');
    expect(fs.existsSync(f.output)).toBe(false);
  } finally {
    f.cleanup();
  }
}, 60_000);

test('typed factories reject foreign modules, computed imports, and TypeScript namespaces before execution', () => {
  for (const source of [
    'import type { Handle } from "./external"; (self: Handle) => () => {}',
    'export default (self: unknown) => () => {}',
    '(self: import("./foreign").Handle) => () => {}',
    '() => import /* split */ ("./foreign.ts")',
    '() => requ\\u0069re("./foreign.ts")',
    '() => import("./foreign.ts")',
    '() => import(globalThis.name)',
    '() => import.meta.url',
    '() => require("./foreign.ts")',
    '() => { namespace Hidden { export const x = 1 } return () => Hidden.x }',
    '() => {}); throw Error("outside the expression"); void (0',
  ]) expect(() => lowerBehaviorTypeScript(source)).toThrow('standalone TypeScript factory expression');
});

test.skipIf(!hasJsHost)('annotated TypeScript matches JavaScript in behavior preview and replay build', () => {
  const f = fixture();
  try {
    const typedPath = join(f.root, 'move.ts');
    fs.writeFileSync(typedPath, typedScript);
    fs.writeFileSync(join(f.dir, 'tsconfig.json'), JSON.stringify({ extends: './not-a-real-tsconfig' }));
    f.configure([{ model: 'desk-01', module: 'move.ts' }]);
    const typed = f.run('preview');
    expect(typed.error).toBe('');
    const built = f.run('build');
    expect(built.error).toBe('');
    f.configure();
    const javascript = f.run('preview');
    expect(javascript.error).toBe('');
    expect(typed.result.js.snapshot).toEqual([{ id: 'desk-01', position: [2, 0, 0] }]);
    expect(typed.result.js.snapshot).toEqual(javascript.result.js.snapshot);
    expect(typed.result.js.effects).toEqual(javascript.result.js.effects);
    expect(built.result.js.snapshot).toEqual(typed.result.js.snapshot);
    expect(built.result.js.releaseId).toBe(typed.result.js.releaseId);
  } finally {
    f.cleanup();
  }
}, 60_000);

test.skipIf(!hasJsHost)('real behavior preview and replay build do not overwrite artifacts', () => {
  const f = fixture();
  try {
    const preview = f.run('preview');
    expect(preview.error).toBe('');
    expect(preview.result.js.snapshot).toEqual([{ id: 'desk-01', position: [2, 0, 0] }]);
    const built = f.run('build');
    expect(built.error).toBe('');
    expect(built.result.js.snapshot).toEqual(preview.result.js.snapshot);
    const replay = JSON.parse(fs.readFileSync(join(f.output, 'behavior.json'), 'utf8'));
    expect(replay.js.releaseId).toBe(preview.result.js.releaseId);
    expect(f.run('build').error).toContain('output already exists');
  } finally {
    f.cleanup();
  }
}, 60_000);

test.skipIf(!hasJsHost)('failed script initialization produces no build artifact', () => {
  const f = fixture();
  try {
    fs.writeFileSync(join(f.root, 'move.js'), '() => { throw Error("mount failure") }');
    const result = f.run('build');
    expect(result.status).toBe(1);
    expect(result.error).toContain('mount failure');
    expect(fs.existsSync(f.output)).toBe(false);
  } finally {
    f.cleanup();
  }
}, 60_000);

test.skipIf(!hasNativeHost || !nativeFixture)('real ABI 1 host runs an SDK module and builds a replay bundle', () => {
  const f = fixture();
  try {
    const module = `counter${library}`;
    fs.copyFileSync(nativeFixture!, join(f.root, module));
    f.configure([{ model: 'desk-01', module, initial: 11, deltas: [7, -8, 98] }]);
    const preview = f.run('preview');
    expect(preview.error).toBe('');
    expect(preview.result.native).toEqual([{ model: 'desk-01', values: [18, 10, 108] }]);
    const built = f.run('build');
    expect(built.error).toBe('');
    expect(built.result.native).toEqual([{ model: 'desk-01', values: [18, 10, 108] }]);
    expect(built.result.js).toBeNull();
    const replay = JSON.parse(fs.readFileSync(join(f.output, 'behavior.json'), 'utf8'));
    expect(replay.native).toEqual([{ model: 'desk-01', library: `native-0${library}`, initial: 11, deltas: [7, -8, 98] }]);
  } finally {
    f.cleanup();
  }
}, 60_000);

test.skipIf(!hasNativeHost)('native source cannot fall back to a local compiler in a source checkout', () => {
  const f = fixture(null);
  try {
    fs.writeFileSync(join(f.root, 'counter.c'), '#error Must not find an ambient compiler');
    f.configure([{ model: 'desk-01', sources: ['counter.c'], initial: 0, deltas: [] }]);
    expect(f.run('build').error).toContain('verified private C/C++ toolchain');
    expect(fs.existsSync(f.output)).toBe(false);
  } finally {
    f.cleanup();
  }
}, 60_000);
