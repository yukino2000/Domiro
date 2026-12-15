import { dirname, isAbsolute, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const entryDir = dirname(fileURLToPath(import.meta.url));
const launcherPath = process.env.DOMIRO_LAUNCHER_PATH;
if (launcherPath !== undefined && !isAbsolute(launcherPath)) {
  throw Error('DOMIRO_LAUNCHER_PATH must be absolute');
}

// Both source execution and the co-located release bundle work without cwd or PATH lookups.
export const cliBinDir = launcherPath ? dirname(launcherPath)
  : import.meta.url.endsWith('.mjs') ? entryDir : join(entryDir, '..', 'dist');
export const installationDir = dirname(cliBinDir);
export const supportsDesktopSurfaces = process.arch === 'x64' &&
  (process.platform === 'win32' || process.platform === 'linux');
// A stock Linux CEF inventory can require streaming up to 2 GiB before launch.
export function runtimeTimeout(web: boolean, defaultMs: number) {
  return web && process.platform === 'linux' ? 60_000 : defaultMs;
}
export function nativeExecutable(name: string): string {
  return join(cliBinDir, name + (process.platform === 'win32' ? '.exe' : ''));
}
