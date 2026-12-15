// SPDX-License-Identifier: MIT
// Usage: bun scripts/joint-chain-acceptance.ts <domiro-grip-check executable>
import { cpSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { compileScenePackage } from '../cli/app-pack';

const harness = Bun.argv[2];
if (!harness || Bun.argv.length !== 3) throw new Error('expected the domiro-grip-check executable');
const examples = resolve(import.meta.dir, '../examples');
const work = mkdtempSync(join(tmpdir(), 'domiro-joint-chain-'));
try {
  const packages = ['ribbon-chain', 'whale-girl'].map(name => {
    const source = join(work, `${name}-source`), output = join(work, name);
    cpSync(join(examples, name), source, { recursive: true });
    for (const [file, bytes] of compileScenePackage(source).files) {
      const path = join(output, file);
      mkdirSync(dirname(path), { recursive: true });
      writeFileSync(path, bytes);
    }
    rmSync(source, { recursive: true });
    return output;
  });
  const result = Bun.spawnSync([resolve(harness), ...packages], { cwd: work, stdout: 'inherit', stderr: 'inherit' });
  if (result.exitCode !== 0) throw new Error(`authored joint chain acceptance failed: ${result.exitCode}`);
} finally {
  rmSync(work, { recursive: true, force: true });
}
