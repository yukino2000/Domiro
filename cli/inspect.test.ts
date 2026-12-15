import { expect, test } from 'bun:test';
import { mkdtempSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

// Run the built CLI: project-local Bun configuration must not affect an inspection.
test('inspection isolates project roots and never runs a project preload', () => {
  const exe = resolve(import.meta.dir, '../dist', process.platform === 'win32' ? 'domiro.exe' : 'domiro');
  const root = mkdtempSync(join(tmpdir(), 'domiro-inspect-'));
  try {
    const a = join(root, 'A'); const b = join(root, 'B'); const sub = join(a, 'child');
    for (const dir of [a, b, sub]) mkdirSync(dir);
    const file = (dir: string) => join(dir, 'domiro.project.json');
    const data = (id: string) => JSON.stringify({ format: 'domiro.project/1', application: { id } });
    writeFileSync(file(a), data('a')); writeFileSync(file(b), data('b'));
    writeFileSync(join(a, 'bunfig.toml'), 'preload = ["./project.js"]\n');
    writeFileSync(join(a, 'project.js'), 'throw Error("project code was loaded");');
    const call = (cwd: string, ...args: string[]) => Bun.spawnSync([exe, 'config', 'list', ...args], {cwd});
    const local = call(a); expect(local.exitCode).toBe(0); expect(JSON.parse(local.stdout.toString()).projectId).toBe('a');
    const other = call(a, '--project', '../B'); expect(other.exitCode).toBe(0);
    expect(JSON.parse(other.stdout.toString())).toEqual({projectRoot: b, projectId: 'b', source: file(b), groups: {application: {id: 'b'}}});
    expect(readFileSync(file(b), 'utf8')).toBe(data('b'));
    expect(call(sub).exitCode).toBe(1); // Never look up the parent marker.
    for (const bad of ['{', '{}', data(''), data('b').replace('/1', '/2')]) {
      writeFileSync(file(b), bad); const result = call(a, '--project', b);
      expect(result.exitCode).toBe(1); expect(result.stderr.toString()).toContain(file(b));
    }
  } finally { rmSync(root, {recursive: true, force: true}); }
}, 30_000);
