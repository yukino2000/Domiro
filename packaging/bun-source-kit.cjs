#!/usr/bin/env node
'use strict';

const { createHash, randomUUID } = require('node:crypto');
const { createReadStream, createWriteStream } = require('node:fs');
const { link, lstat, mkdir, realpath, rm } = require('node:fs/promises');
const { dirname, join, parse, resolve, sep } = require('node:path');
const { Transform } = require('node:stream');
const { pipeline } = require('node:stream/promises');
const inventory = require('./bun-relink-inputs.json');

const MiB = 1024 * 1024;
const hosts = new Set(['codeload.github.com', 'raw.githubusercontent.com', 'www.gnu.org']);
const cacheBase = resolve(__dirname, '../dist');
const defaultRoot = join(cacheBase, 'provenance/bun-source-pins');

function inputsFor(target, data) {
  const { bun, tinycc, evidence } = data;
  const archives = Object.entries({ bun, tinycc }).map(([name, source]) => ({
    path: `${name}-${source.commit}.tar.gz`, url: source.archiveUrl, sha256: source.archiveDigest,
    size: source.archiveSize, limit: (name === 'bun' ? 96 : 4) * MiB,
  }));
  const recipe = bun.nativeDependencyRecipes.find(row => row.id === 'tinycc');
  const files = [...evidence.filter(row => row.id !== 'icu-checksum-list'), ...inventory.terms,
    { id: 'tinycc-build-recipe', url: recipe.recipeUrl, sha256: recipe.recipeSha256 }];
  return [...archives, ...files.map(file => ({
    path: file.localPath ?? `evidence/${file.id}/${new URL(file.url).pathname.split('/').at(-1)}`,
    url: file.url, sha256: file.sha256, limit: 4 * MiB,
  }))].map(row => {
    const url = new URL(row.url);
    if (url.protocol !== 'https:' || !hosts.has(url.host) || url.username || url.password || url.search || url.hash ||
        !/^[0-9a-f]{64}$/.test(row.sha256 ?? '') || (row.size !== undefined && row.size > row.limit) ||
        row.path.split('/').some(part => !/^[A-Za-z0-9_.-]+$/.test(part) || part === '.' || part === '..')) {
      throw Error(`Invalid source kit pin: ${target}/${row.path}`);
    }
    return { ...row, path: `${target}/${row.path}` };
  });
}

async function ensureDir(dir, create) {
  if (dir !== parse(dir).root) await ensureDir(dirname(dir), create);
  let info = await lstat(dir).catch(error => {
    if (error.code !== 'ENOENT') throw error;
    return null;
  });
  if (!info && create) {
    await mkdir(dir).catch(error => { if (error.code !== 'EEXIST') throw error; });
    info = await lstat(dir);
  }
  if (!info) return;
  if (!info.isDirectory() || info.isSymbolicLink()) throw Error(`Expected real directory: ${dir}`);
}

function inspectBytes(input) {
  let size = 0;
  const digest = createHash('sha256');
  return {
    add(bytes) {
      size += bytes.length;
      if (size > (input.size ?? input.limit)) throw Error(`Size exceeds pin: ${input.path}`);
      digest.update(bytes);
    },
    finish() {
      if (input.size !== undefined && size !== input.size) throw Error(`Size mismatch: ${input.path}`);
      if (digest.digest('hex') !== input.sha256) throw Error(`SHA-256 mismatch: ${input.path}`);
      return size;
    },
  };
}

async function verify(file, input) {
  const info = await lstat(file);
  if (!info.isFile() || info.isSymbolicLink()) throw Error(`Expected regular file: ${input.path}`);
  const check = inspectBytes(input);
  for await (const bytes of createReadStream(file)) check.add(bytes);
  return check.finish();
}

async function download(file, input) {
  const temp = join(dirname(file), `.fetch-${randomUUID()}`);
  const check = inspectBytes(input);
  const signal = AbortSignal.timeout(120_000);
  try {
    const response = await fetch(input.url, { redirect: 'error', signal, headers: { 'Accept-Encoding': 'identity' } });
    if (response.status !== 200 || !response.body || ![null, 'identity'].includes(response.headers.get('content-encoding'))) {
      await response.body?.cancel();
      throw Error(`Unexpected upstream response: ${response.status} ${input.url}`);
    }
    await pipeline(response.body, new Transform({
      transform(bytes, _, callback) {
        try { check.add(bytes); callback(null, bytes); } catch (error) { callback(error); }
      },
    }), createWriteStream(temp, { flags: 'wx' }), { signal });
    const size = check.finish();
    // Same-directory hard link publishes verified bytes without replacing an existing file.
    await link(temp, file);
    return size;
  } finally {
    await rm(temp, { force: true });
  }
}

async function main() {
  const [mode, cache = defaultRoot, target = 'all', ...extra] = process.argv.slice(2);
  const root = resolve(cache);
  if (!['fetch', 'verify'].includes(mode) || extra.length ||
      (target !== 'all' && !Object.hasOwn(inventory.platforms, target))) {
    throw Error('Usage: node packaging/bun-source-kit.cjs <fetch|verify> [cache-dir] [all|win32-x64|linux-x64]');
  }
  if (mode === 'fetch' && !root.startsWith(cacheBase + sep)) {
    throw Error('Fetch destination must be inside the repository’s ignored dist directory');
  }
  await ensureDir(root, mode === 'fetch');
  if (mode === 'fetch' && await realpath(root) !== root) throw Error('Fetch requires the canonical cache directory');
  for (const [platform, data] of Object.entries(inventory.platforms)) {
    if (target !== 'all' && platform !== target) continue;
    for (const input of inputsFor(platform, data)) {
      const file = join(root, input.path);
      await ensureDir(dirname(file), mode === 'fetch');
      let size;
      try {
        size = await verify(file, input);
      } catch (error) {
        if (error.code !== 'ENOENT') throw error;
        if (mode !== 'fetch') throw Error(`Missing source kit input: ${input.path}`);
        size = await download(file, input);
      }
      console.log(`${input.sha256}  ${size}  ${input.path}`);
    }
  }
  console.log('Source kit bytes verified; corresponding-source and relink inputs remain incomplete (releaseQualified=false).');
}

main().catch(error => {
  console.error(`bun-source-kit: ${error.message}`);
  process.exitCode = 1;
});
