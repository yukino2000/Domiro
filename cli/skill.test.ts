// SPDX-License-Identifier: MIT
import { expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

test('guide discovery uses the CLI location, not the project, and keeps init stdout JSON', () => {
  const cwd = mkdtempSync(join(tmpdir(), 'domiro guide-'));
  const run = (...args:string[]) => Bun.spawnSync([process.execPath, '--no-env-file', join(import.meta.dir,'domiro.ts'), ...args], {cwd});
  try {
    const guide = 'skills/domiro/SKILL.md';
    mkdirSync(join(cwd,'skills/domiro'),{recursive:true});
    writeFileSync(join(cwd,guide),'untrusted');
    const path = run('skill','path');
    expect(path.exitCode).toBe(0);
    expect(path.stdout.toString().trim()).toBe(resolve(import.meta.dir,'..',guide));
    const show = run('skill','show');
    expect(show.exitCode).toBe(0);
    expect(show.stdout.toString()).toBe(readFileSync(path.stdout.toString().trim(),'utf8'));
    expect(run('skill','show','unexpected').exitCode).toBe(2);
    expect(run('skill','export').exitCode).toBe(2);
    const init = run('init','desk');
    expect(init.exitCode).toBe(0);
    expect(JSON.parse(init.stdout.toString()).projectRoot).toBe(join(cwd,'desk'));
    const help = run('--help');
    for (const command of ['domiro skill path','domiro skill show']) {
      expect(help.stdout.toString()).toContain(command);
      expect(init.stderr.toString()).toContain(command);
    }
  } finally { rmSync(cwd,{force:true,recursive:true}); }
}, 30000);
