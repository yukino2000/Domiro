// SPDX-License-Identifier: MIT
// One-way offline conversion only. Not included in the CLI or its asset loader.
import { deepStrictEqual } from 'node:assert';
import { copyFileSync, constants, existsSync, lstatSync, mkdirSync, mkdtempSync, readFileSync, readdirSync,
  realpathSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { basename, dirname, isAbsolute, join, relative, resolve, sep } from 'node:path';
import { decodeMesh, encodeMesh } from '../cli/mesh-codec';

export function migrateProject(input: string, output: string) {
  const source = realpathSync.native(input);
  const target = join(realpathSync.native(dirname(resolve(output))), basename(resolve(output)));
  const rel = relative(source, target);
  if (!rel || (!isAbsolute(rel) && rel !== '..' && !rel.startsWith(`..${sep}`))) throw Error('output must be outside the source tree');
  if (lstatSync(target, {throwIfNoEntry: false})) throw Error('expected a new output directory');
  if (!existsSync(join(source, 'domiro.project.json'))) throw Error('expected a Domiro project');
  const files: string[] = [];
  function scan(dir: string) {
    for (const entry of readdirSync(join(source, dir), {withFileTypes: true})) {
      const path = join(dir, entry.name);
      if (entry.isSymbolicLink()) throw Error(`cannot migrate links: ${path}`);
      if (entry.isDirectory()) {
        if (entry.name !== '.git' && entry.name !== 'node_modules') scan(path);
      } else if (entry.isFile()) files.push(path);
      else throw Error(`not a regular file: ${path}`);
    }
  }
  scan('');
  const meshes = new Map<string, string>();
  for (const file of files) {
    if (file.endsWith('.mesh.json')) meshes.set(file, file.slice(0, -5));
  }
  if (!meshes.size) throw Error('no .mesh.json files to migrate');
  // Change only mesh references. A label, material path, or stable ID may contain the same text.
  function update(value: unknown, key = ''): unknown {
    if (typeof value === 'string' && (key === 'mesh' || key === 'meshes')) {
      const name = relative(source, resolve(source, value.replaceAll('\\', '/')));
      return meshes.get(name)?.split(sep).join('/') ?? value;
    }
    if (Array.isArray(value)) return value.map(item => update(item, key));
    if (value && typeof value === 'object') {
      return Object.fromEntries(Object.entries(value).map(([k,v]) => [k, update(v, k)]));
    }
    return value;
  }
  let before = 0, after = 0;
  const staging = mkdtempSync(join(dirname(target), '.domiro-migrate-'));
  try {
    for (const file of files) {
      const from = join(source, file), to = join(staging, meshes.get(file) ?? file);
      mkdirSync(dirname(to), {recursive:true});
      if (meshes.has(file)) {
        const bytes = readFileSync(from);
        const original = JSON.parse(new TextDecoder('utf-8', {fatal:true}).decode(bytes));
        const packed = encodeMesh(original);
        deepStrictEqual(decodeMesh(packed), original, `mesh round trip failed: ${file}`);
        before += bytes.length; after += packed.length;
        writeFileSync(to, packed, {flag:'wx'});
      } else if (file.endsWith('.json')) {
        const bytes = readFileSync(from);
        const text = new TextDecoder('utf-8', {fatal:true}).decode(bytes);
        const doc = JSON.parse(text);
        const next = update(doc);
        writeFileSync(to, JSON.stringify(doc) === JSON.stringify(next) ? bytes : JSON.stringify(next, null, 2) + '\n', {flag:'wx'});
      } else copyFileSync(from, to, constants.COPYFILE_EXCL);
    }
    if (lstatSync(target, {throwIfNoEntry:false})) throw Error('output already exists');
    renameSync(staging, target);
    return {projectRoot:target, meshes:meshes.size, before, after};
  } catch (error) {
    rmSync(staging, {recursive:true, force:true});
    throw error;
  }
}

if (import.meta.main) {
  const [input, flag, output, ...extra] = process.argv.slice(2);
  if (!input || flag !== '--output' || !output || extra.length) throw Error('usage: bun scripts/migrate-mesh.ts <project> --output <new-project>');
  console.log(JSON.stringify(migrateProject(input, output)));
}
