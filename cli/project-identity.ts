import { realpathSync, statSync } from 'node:fs';
import { resolve } from 'node:path';

export function captureProjectDirectory(requested: string, operation: string) {
  const path = resolve(requested);
  const root = realpathSync.native(path);
  const origin = statSync(root, { bigint: true });
  if (!origin.isDirectory() || origin.ino <= 0n || origin.birthtimeNs <= 0n)
    throw Error(`cannot verify project directory identity during ${operation}`);
  return { root, recheck() {
    const currentRoot = realpathSync.native(path);
    const current = statSync(currentRoot, { bigint: true });
    if (currentRoot !== root || !current.isDirectory() || current.dev !== origin.dev ||
        current.ino !== origin.ino || current.birthtimeNs !== origin.birthtimeNs)
      throw Error(`project directory changed during ${operation}`);
  } };
}
