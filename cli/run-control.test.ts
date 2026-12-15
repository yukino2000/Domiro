import { expect, test } from 'bun:test';
import { randomUUID } from 'node:crypto';
import { chmod, mkdir, mkdtemp, readFile, readdir, rm, symlink, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { RunRegistry, requestRun, runControl } from './run-control';

const runId = 'e3856834-2663-4f16-8b6c-61e758fd444f';
const underTest = ['--run', runId];

const invalid: [string[], RegExp][] = [
  [['run'], /built app directory/],
  [['run', '--desktop'], /built app directory/],
  [['run', 'app', '--desktop', '--desktop'], /built app directory/],
  [['run', 'app', '--desktop=false'], /built app directory/],
  [['runs', 'list', ...underTest], /runs list/],
  [['runs', 'status'], /requires --run/],
  [['runs', 'status', '--resources'], /requires --run/],
  [['runs', 'status', ...underTest, '--resources=false'], /Unknown option/],
  [['runs', 'status', ...underTest, '--resources', '--resources'], /Duplicate option/],
  [['runs', 'status', ...underTest, '--resources', 'false'], /Unexpected positional/],
  [['runs', 'list', '--resources'], /runs list/],
  [['runs', 'watch', ...underTest, '--resources'], /Unknown option/],
  [['runs', 'status', ...underTest, '--instance', 'pet'], /requires both --instance and --clip/],
  [['runs', 'status', ...underTest, '--clip', 'walk'], /requires both --instance and --clip/],
  [['runs', 'status', ...underTest, '--instance', 'pet', '--clip', 'walk', '--resources'], /cannot be combined/],
  [['runs', 'status', ...underTest, '--instance', 'pet', '--clip', ' '], /requires both --instance and --clip/],
  [['runs', 'watch', ...underTest, '--instance', 'pet', '--clip', 'walk'], /Unknown option/],
  [['runs', 'stop', '--run', '../neighbor'], /Invalid Run ID/],
  [['actions', 'call', ...underTest], /one tool name/],
  [['actions', 'call', 'pause', ...underTest, '--args', '{'], /valid JSON object/],
  [['actions', 'call', 'pause', ...underTest, '--args', '[]'], /valid JSON object/],
  [['actions', 'call', 'pause', ...underTest, '--no-wait'], /Unknown option/],
  [['actions', 'call', 'pause', ...underTest, '--wait', '--wait'], /Duplicate option/],
  [['actions', 'list', ...underTest, ...underTest], /Duplicate option/],
  [['actions', 'status', ...underTest], /requires --execution/],
  [['actions', 'cancel', ...underTest, '--execution', '--wait'], /requires a value/],
  [['events', 'list'], /requires --run/],
  [['events', 'list', ...underTest, '--ticket-file'], /requires a value/],
  [['runs', 'connect', ...underTest, '--ticket-file', 'one', '--ticket-file', 'two'], /Duplicate option/],
  [['events', 'list', ...underTest, '--ticket', 'invalid-bearer'], /Unknown option/],
  [['runs', 'watch', ...underTest, '--ticket-file', 'unused'], /Unknown option/],
  [['actions', 'list', ...underTest, '--ticket-file', 'unused'], /Unknown option/],
  [['events', 'list', ...underTest, '--type', 'reading.recorded.v1'], /Unknown option/],
  [['runs', 'watch', ...underTest, '--type', 'reading.recorded.v1'], /Unknown option/],
  [['runs', 'watch', ...underTest, '--after', '-1'], /non-negative safe integer/],
  [['runs', 'connect', ...underTest, '--after', '9007199254740992'], /non-negative safe integer/],
  [['runs', 'connect', ...underTest, '--read-only', '--attach'], /requires read-write access/],
  [['events', 'watch', ...underTest], /events <list\|grant\|revoke>/],
];
for (const [args, diagnostic] of invalid) {
  test(`rejects invalid invocation: ${args.join(' ')}`, async () => {
    await expect(runControl(args, {emit: () => {}})).rejects.toThrow(diagnostic);
  });
}

test('launch requires a built manifest at the exact app directory', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'domiro-app-'));
  try {
    const subdirectory = join(dir, 'child');
    const manifest = join(dir, 'app.manifest.json');
    await mkdir(subdirectory);
    await writeFile(manifest, JSON.stringify({ format: 'domiro.app/1', projectId: 'pr', tools: [] }));
    await expect(runControl(['run', subdirectory])).rejects.toThrow(join(subdirectory, 'app.manifest.json'));
    await expect(runControl(['run', subdirectory, '--desktop'])).rejects.toThrow(join(subdirectory, 'app.manifest.json'));
    await writeFile(manifest, JSON.stringify({ format: 'domiro.project/1', projectId: 'pr', tools: [] }));
    await expect(runControl(['run', dir])).rejects.toThrow('expected a domiro.app/1 manifest');
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});

test('pre-aborted watch does not look up a Run or deliver output', async () => {
  const signal = AbortSignal.abort();
  await expect(runControl(['runs', 'connect', '--run', randomUUID(), '--ticket-file', 'unreadable-on-purpose'], {
    signal,
    emit: () => { throw Error('unexpected frame after cancellation'); },
  })).resolves.toBeUndefined();
});

test('invalid scoped ticket bytes are not echoed and never reach Run lookup', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'domiro-event-client-'));
  try {
    const filename = join(dir, 'ticket');
    const invalid = 'ticket contents must never appear in an error';
    await writeFile(filename, invalid, { mode: 0o600 });
    const args = ['events', 'list', '--run', randomUUID(), '--ticket-file', filename];
    try {
      await runControl(args);
      throw Error('unexpected accepted ticket');
    } catch (error) {
      expect(String(error)).toMatch(/ticket file/i);
      expect(String(error)).not.toContain(invalid);
      expect(String(error)).not.toContain(filename);
    }
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});

test('discovery ignores stale/wrong-identity entries; registry deletion is confined to an exact ID', async () => {
  const dir = await mkdtemp(process.platform === 'linux' ? '/tmp/domiro-test-' : join(tmpdir(), 'domiro-test-'));
  try {
    const aDir = join(dir, 'a');
    const a = await RunRegistry.open(aDir);
    const b = await RunRegistry.open(join(dir, 'b'));
    const aId = randomUUID();
    const bId = randomUUID();
    const path = join(aDir, `${aId}.json`);
    const record = { runId: aId, projectId: 'owner' };
    await a.publish(record);
    expect(await readdir(aDir)).toEqual([`${aId}.json`]);
    expect(await b.read(aId)).toBeUndefined();
    await writeFile(path, JSON.stringify({ ...record, endpoint: 'must-not-be-used', pid: process.pid }));
    expect(await a.read(aId)).toEqual(record);
    expect(a.endpoint(aId)).toBe(process.platform === 'win32' ? `\\\\.\\pipe\\domiro-${aId}` : join(aDir, `${aId}.sock`));
    // Valid journal, no IPC listener: neither the record nor its claimed PID make the Run live.
    expect(await a.discover()).toEqual({ runs: [] });
    await writeFile(path, JSON.stringify({ ...record, runId: bId }));
    expect(await a.read(aId)).toBeUndefined();
    await b.publish({ runId: bId, projectId: 'neighbor' });
    await expect(a.remove(`../b/${bId}`)).rejects.toThrow('Invalid Run ID');
    await expect(requestRun(`../b/${bId}`, 'runs.status')).rejects.toThrow('Invalid Run ID');
    await a.remove(aId);
    expect(await readdir(aDir)).toEqual([]);
    expect(await b.read(bId)).toEqual({ runId: bId, projectId: 'neighbor' });
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});

test.skipIf(process.platform !== 'linux')('Linux registry rejects public or linked directories, and record deletion does not follow links', async () => {
  const base = await mkdtemp('/tmp/domiro-test-');
  try {
    const insecure = join(base, 'insecure');
    await mkdir(insecure);
    await chmod(insecure, 0o755);
    await expect(RunRegistry.open(insecure)).rejects.toThrow('Unsafe Run registry');
    const privatePath = join(base, 'private');
    const registry = await RunRegistry.open(privatePath);
    const link = join(base, 'link');
    await symlink(privatePath, link);
    await expect(RunRegistry.open(link)).rejects.toThrow('Unsafe Run registry');
    const other = join(base, 'other.json');
    const value = JSON.stringify({ runId, projectId: 'other' });
    await writeFile(other, value);
    await symlink(other, join(privatePath, `${runId}.json`));
    expect(await registry.read(runId)).toBeUndefined();
    await registry.remove(runId);
    expect(await readFile(other, 'utf8')).toBe(value);
  } finally {
    await rm(base, { recursive: true, force: true });
  }
});
