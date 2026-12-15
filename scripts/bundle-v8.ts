// Release-author tool; Bun builds one ESM file, but is not linked or distributed.
import { readFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

const [destination, ...rest] = process.argv.slice(2);
if (!destination || rest.length) {
  throw Error('usage: bun scripts/bundle-v8.ts <output-directory>');
}
const root = resolve(import.meta.dir, '..');
const result = await Bun.build({
  entrypoints: [join(root, 'cli/domiro.ts')], target: 'node', format: 'esm', splitting: false,
  minify: true,
  define: { __DOMIRO_BEHAVIOR_TYPES__: JSON.stringify(readFileSync(join(root, 'packaging/behavior.d.ts'), 'utf8')) },
});
if (!result.success || result.outputs.length !== 1) throw Error(result.logs.join('\n') || 'Expected exactly one CLI bundle');
await Bun.write(join(destination, 'domiro_cli.mjs'), result.outputs[0]);
console.log('Domiro JS CLI bundle bytes:', result.outputs[0].size);
