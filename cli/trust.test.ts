import { expect, test } from 'bun:test';
import { resolve } from 'node:path';
import { currentUserProfile } from './trust';

test('profile resolution ignores process environment overrides', () => {
  const expected = currentUserProfile();
  const overridden = resolve(import.meta.dir, 'not-the-user-profile');
  const child = Bun.spawnSync([
    process.execPath, '--no-env-file', '--eval',
    `import { currentUserProfile } from ${JSON.stringify(new URL('./trust.ts', import.meta.url).href)};
    console.log(currentUserProfile());`,
  ], { env: { ...process.env, HOME: overridden, USERPROFILE: overridden, LOCALAPPDATA: overridden } });
  expect(child.stderr.toString()).toBe('');
  expect(child.exitCode).toBe(0);
  expect(child.stdout.toString().trim()).toBe(expected);
});
