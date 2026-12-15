// SPDX-License-Identifier: MIT
import { expect, test } from 'bun:test';
import * as fs from 'node:fs';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { eventGrantCommand, readEventTicket } from './event-grants';

const run = '00000000-0000-4000-8000-000000000001';
function grant(output: string, permission = 'weather.read', session = 'screen-1') {
  return ['grant', '--run', run, '--permission', permission, '--session', session, '--output', output];
}

test('grant rejects wildcard, escaped session, duplicate option, and non-Run ID before filesystem access', async () => {
  for (const args of [grant('unused', '*'), grant('unused', 'weather.read', '../screen'), grant('unused', 'weather.read\n'),
    grant('unused').map(flag => flag === '--session' ? '--permission' : flag),
    grant('unused').map(flag => flag === run ? 'not-a-uuid' : flag)]) {
    await expect(eventGrantCommand(args)).rejects.toThrow('Usage:');
  }
});

test.skipIf(process.platform !== 'linux')('reads only bounded private single-link tickets without following links', async () => {
  const temp = mkdtempSync(join(tmpdir(), 'domiro-event-ticket-'));
  try {
    const path = join(temp, 'ticket'), token = 'a'.repeat(64);
    fs.writeFileSync(path, `${token}\n`, { mode: 0o600 });
    expect(readEventTicket(path) === token).toBe(true);
    fs.writeFileSync(path, `${token}\n\n`);
    expect(() => readEventTicket(path)).toThrow('Cannot read private event ticket');
    fs.writeFileSync(path, token);
    fs.chmodSync(path, 0o644);
    expect(() => readEventTicket(path)).toThrow('Cannot read private event ticket');
    fs.chmodSync(path, 0o600);
    fs.symlinkSync(path, join(temp, 'symbolic'));
    expect(() => readEventTicket(join(temp, 'symbolic'))).toThrow('Cannot read private event ticket');
    fs.linkSync(path, join(temp, 'hard'));
    expect(() => readEventTicket(path)).toThrow('Cannot read private event ticket');
    fs.unlinkSync(join(temp, 'hard'));
    fs.symlinkSync(temp, join(temp, 'outside'));
    expect(() => readEventTicket(join(temp, 'outside', 'ticket'))).toThrow('Cannot read private event ticket');
    const child = Bun.spawnSync([process.execPath, '-e', `import {eventGrantCommand} from ${JSON.stringify(import.meta.dir + '/event-grants.ts')}; await eventGrantCommand(${JSON.stringify(grant(join(temp, 'new')))});`], {
      stdin: Buffer.from('grant event read\n'), stdout: 'pipe', stderr: 'pipe',
    });
    expect(child.exitCode).not.toBe(0);
    expect(child.stderr.toString()).toContain('requires an interactive terminal');
    expect(fs.existsSync(join(temp, 'new'))).toBe(false);
  } finally { fs.rmSync(temp, { recursive: true, force: true }); }
});
