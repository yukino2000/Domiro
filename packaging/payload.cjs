'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { createHash } = require('node:crypto');

const targets = {
  'win32-x64': { os: 'win32', extension: '.exe', triple: 'x86_64-w64-windows-gnu' },
  'linux-x64': { os: 'linux', extension: '', triple: 'x86_64-unknown-linux-gnu' },
};
const host = `${process.platform}-${process.arch}`;
const sha = /^[a-f0-9]{64}$/;
const ver = /^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(?:-[a-z0-9]+(?:[.-][a-z0-9]+)*)?$/i;

function nativeTarget(target) {
  if (!Object.hasOwn(targets, target)) throw Error(`unsupported platform: ${target} (win32-x64 or linux-x64 required)`);
  return targets[target];
}

function entry(root, relative, directory = false, allowEmpty = false) {
  if (typeof relative !== 'string' || !relative.split('/').every(part => /^[\w.+-]+$/.test(part) && part !== '.' && part !== '..' && !part.endsWith('.'))) {
    throw Error(`not a portable relative path: ${relative}`);
  }
  let current = root;
  const parts = relative.split('/');
  for (const [i, part] of parts.entries()) {
    current = path.join(current, part);
    const stat = fs.lstatSync(current);
    if (i < parts.length - 1 || directory ? !stat.isDirectory() : !stat.isFile()) {
      throw Error(`expected a regular ${directory ? 'directory' : 'file'} without symlinks: ${current}`);
    }
    if (i === parts.length - 1 && !directory && !allowEmpty && stat.size === 0) throw Error(`empty payload file: ${current}`);
  }
  return current;
}

function digest(file) {
  const fd = fs.openSync(file, 'r');
  const buf = Buffer.allocUnsafe(1024 * 1024);
  const hash = createHash('sha256');
  try {
    let n;
    while ((n = fs.readSync(fd, buf, 0, buf.length, null)) > 0) hash.update(buf.subarray(0, n));
    return hash.digest('hex');
  } finally {
    fs.closeSync(fd);
  }
}

function binary(file, target, kind) {
  const fd = fs.openSync(file, 'r');
  const header = Buffer.alloc(64);
  try {
    if (fs.readSync(fd, header, 0, 64, 0) < 64) throw Error(`truncated native binary: ${file}`);
    if (target === 'linux-x64') {
      const type = header.readUInt16LE(16);
      if (header.readUInt32BE(0) === 0x7f454c46 && header[4] === 2 && header[5] === 1 && header.readUInt16LE(18) === 62 &&
          (kind === 'library' ? type === 3 : type === 2 || type === 3)) return;
    } else if (header.readUInt16LE(0) === 0x5a4d) {
      const pe = header.readUInt32LE(60);
      if (fs.readSync(fd, header, 0, 32, pe) === 32) {
        const flags = header.readUInt16LE(22);
        if (header.readUInt32LE(0) === 0x4550 && header.readUInt16LE(4) === 0x8664 && header.readUInt16LE(24) === 0x20b &&
            (flags & 2) && Boolean(flags & 0x2000) === (kind === 'library')) return;
      }
    }
    throw Error(`expected a ${target} ${kind}: ${file}`);
  } finally {
    fs.closeSync(fd);
  }
}

function filesUnder(root, relative, allowEmpty = false) {
  const files = [];
  const stack = [relative];
  while (stack.length) {
    const parent = stack.pop();
    for (const item of fs.readdirSync(entry(root, parent, true), { withFileTypes: true })) {
      const child = `${parent}/${item.name}`;
      if (item.isDirectory()) stack.push(child);
      else {
        entry(root, child, false, allowEmpty);
        files.push(child);
      }
    }
  }
  return files.sort();
}

function assetManifest(root, withToolchain) {
  const data = JSON.parse(fs.readFileSync(entry(root, 'domiro.payload.json'), 'utf8'));
  if (data.format !== 'domiro.payload/1' || typeof data.version !== 'string' || !ver.test(data.version)) {
    throw Error('domiro.payload.json: expected domiro.payload/1 and a package version');
  }
  const { extension } = nativeTarget(data.target);
  const cli = 'bin/domiro_cli.mjs';
  entry(root, cli);
  const binaries = ['domiro-host', 'domiro-player'].map(name => `bin/${name}${extension}`);
  if (data.target === 'win32-x64') binaries.push('bin/domiro.exe');
  const behaviorHosts = data.behaviorHosts ?? [];
  if (!Array.isArray(behaviorHosts) || behaviorHosts.length > 1 || behaviorHosts.some(name => name !== 'native') ||
      (withToolchain && !behaviorHosts.includes('native'))) {
    throw Error('behaviorHosts supports only native; toolchain candidates require the native behavior host');
  }
  if (Object.hasOwn(data, 'behaviorRuntime') || Object.hasOwn(data, 'behaviorCacheHelper')) {
    throw Error('engine components and cache helpers cannot be included in the base payload');
  }
  if (behaviorHosts.includes('native')) binaries.push(`bin/domiro-native-behavior${extension}`);
  if (data.shaderTools !== undefined && typeof data.shaderTools !== 'boolean') throw Error('shaderTools must be a boolean');
  if (data.shaderTools) binaries.push(`bin/domiro-godot-shader${extension}`, `bin/glslangValidator${extension}`);
  for (const file of binaries) binary(entry(root, file), data.target, 'executable');
  const notices = data.notices;
  const required = ['domiro', 'nlohmann-json'];
  if (data.shaderTools) required.push('godot-shader', 'glslang');
  if (withToolchain) required.push('clang', 'lld', 'sysroot', 'cxx-runtime');
  if (!notices || required.some(name => !Object.hasOwn(notices, name))) {
    throw Error(`redistribution review incomplete; required explicit notices: ${required.join(', ')}`);
  }
  const licenseFiles = new Set();
  for (const [component, record] of Object.entries(notices)) {
    if (engineAsset(component)) throw Error(`engine notice belongs in an extension: ${component}`);
    if (!record || typeof record.version !== 'string' || !record.version.trim() ||
        !Array.isArray(record.files) || !record.files.length) throw Error(`invalid redistribution notice: ${component}`);
    for (const file of record.files) {
      if (typeof file === 'string' && engineAsset(file)) throw Error(`engine notice belongs in an extension: ${file}`);
      if (typeof file !== 'string' || !file.startsWith('licenses/') || !fs.readFileSync(entry(root, file), 'utf8').trim()) {
        throw Error(`expected a nonempty notice in licenses/ for ${component}`);
      }
      licenseFiles.add(file);
    }
  }
  if (data.shaderTools) {
    for (const name of ['Godot', 'Godot-Grisu2', 'Godot-Unicode', 'Godot-Apache-2.0']) {
      const file = `licenses/${name}-LICENSE.txt`;
      if (!notices['godot-shader'].files.includes(file)) throw Error(`shaderTools requires ${file}`);
    }
    if (!notices.glslang.files.includes('licenses/glslang-LICENSE.txt')) throw Error('shaderTools requires licenses/glslang-LICENSE.txt');
  }
  const extras = data.extraLibraries ?? [];
  if (!Array.isArray(extras)) throw Error('extraLibraries must be an array');
  for (const item of extras) {
    if (!item || typeof item.file !== 'string' || !/^bin\/[^/]+$/.test(item.file) || !Object.hasOwn(notices, item.component)) {
      throw Error('each extra library needs a file in bin/ and a matching notice component');
    }
    if (engineAsset(item.file)) throw Error(`engine library belongs in an extension: ${item.file}`);
    binary(entry(root, item.file), data.target, 'library');
  }
  const declared = [cli, ...binaries, ...extras.map(item => item.file)].sort();
  if (JSON.stringify(declared) !== JSON.stringify(filesUnder(root, 'bin'))) {
    throw Error('bin/ must contain exactly the required CLI, native binaries, native behavior host, shaderTools and licensed extraLibraries');
  }
  return { data, binaries, declared, licenseFiles };
}

function engineAsset(name) {
  return /(?:quickjs|spidermonkey|mozjs|servo)|(?:^|\/)(?:qjs(?:c)?(?:\.exe)?|domiro-behavior(?:-runtime)?(?:\.[^/]+)?|libdomiro-behavior-runtime(?:\.[^/]+)?|domiro-prepare-behavior-cache(?:\.exe)?)(?:\/|$)/i.test(name);
}

module.exports = { assetManifest, binary, digest, engineAsset, entry, filesUnder, host, nativeTarget, sha, ver };
