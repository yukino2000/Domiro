import { join, resolve } from 'node:path';

const usage = 'usage: bun scripts/stage-v8.ts <cef-sdk-root> [install-prefix]';
const args = process.argv.slice(2);
if (args.length === 1 && args[0] === '--help') {
  console.log(`${usage}\nBuilds QuickJS and the stock CEF WebSurface helper for Windows x64 or Linux x64. Linux includes CEF assets; stage Windows assets separately.`);
  process.exit(0);
}
const [cefRoot, prefix] = args;
if (args.length > 2 || !cefRoot || prefix === '') throw Error(usage);

const child = Bun.spawnSync([
  process.execPath, join(import.meta.dir, 'build-native.ts'), 'web-host', '--cef-root', resolve(cefRoot),
  ...(prefix ? ['--install-prefix', resolve(prefix)] : []),
], { cwd: resolve(import.meta.dir, '..'), stdout: 'inherit', stderr: 'inherit' });
process.exitCode = child.exitCode ?? 1;
