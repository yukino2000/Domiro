'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { binary, digest, engineAsset, entry, filesUnder, nativeTarget, sha } = require('./payload.cjs');

function verifyToolchain(root, target, pin) {
  const lockFile = entry(root, 'toolchain.lock.json');
  if (typeof pin !== 'string' || !sha.test(pin) || digest(lockFile) !== pin) {
    throw Error('private toolchain lock SHA-256 does not match the reviewed digest');
  }
  const lock = JSON.parse(fs.readFileSync(lockFile, 'utf8'));
  const platform = nativeTarget(target);
  if (lock?.format !== 'domiro.toolchain/1' || lock.target !== target || lock.triple !== platform.triple ||
      lock.sdkAbi !== 1 || !lock.versions || ['clang', 'lld', 'sysroot', 'cxxRuntime'].some(key =>
        typeof lock.versions[key] !== 'string' || !lock.versions[key].trim())) throw Error('invalid locked toolchain identity');
  if (Object.hasOwn(lock, 'qjsc') || Object.hasOwn(lock, 'quickjs') || Object.keys(lock.versions).some(engineAsset)) {
    throw Error('private C/C++ toolchain lock cannot include a JS engine');
  }
  if (!lock.files || typeof lock.files !== 'object' || Array.isArray(lock.files)) throw Error('missing locked file digests');
  if (lock.driver !== undefined && lock.driver !== 'zig') throw Error('unknown private compiler driver');
  const files = filesUnder(root, 'toolchain', lock.driver === 'zig');
  if (JSON.stringify(files) !== JSON.stringify(Object.keys(lock.files).sort())) throw Error('private toolchain does not match locked file inventory');
  // Validate and retain only locked paths; never resolve executables on PATH.
  for (const file of files) {
    if (engineAsset(file)) throw Error(`engine file belongs in an extension: ${file}`);
    if (!sha.test(lock.files[file]) || digest(entry(root, file, false, lock.driver === 'zig')) !== lock.files[file]) throw Error(`private toolchain digest mismatch: ${file}`);
  }
  function lockedFile(file) {
    if (!Object.hasOwn(lock.files, file)) throw Error(`undeclared toolchain input: ${file}`);
    return entry(root, file);
  }
  function lockedDirectory(directory) {
    if (typeof directory !== 'string' || !directory.startsWith('toolchain/') || !files.some(file => file.startsWith(`${directory}/`))) {
      throw Error(`toolchain directory has no locked files: ${directory}`);
    }
    return entry(root, directory, true);
  }
  if (lock.driver === 'zig') {
    if (lock.versions.zig !== '0.14.1') throw Error('invalid pinned Zig driver identity');
    const executables = [lock.compiler];
    const compiler = lockedFile(lock.compiler);
    binary(compiler, target, 'executable');
    const libraryDir = lockedDirectory(lock.libraryDir);
    for (const required of ['include/stdint.h', 'libcxx/include/new', 'libcxxabi/src/cxa_exception.cpp',
      platform.os === 'win32' ? 'libc/mingw/COPYING' : 'libc/glibc/LICENSES']) {
      lockedFile(`${lock.libraryDir}/${required}`);
    }
    return { driver: 'zig', compiler, libraryDir, files, executables, triple: lock.triple, versions: lock.versions,
      sdkFrameSha256: lock.sdkFrameSha256 };
  }
  const executables = [lock.compiler, lock.linker];
  if (new Set(executables).size !== executables.length) throw Error('compiler and linker must be distinct files');
  const [compiler, linker] = executables.map(file => {
    const absolute = lockedFile(file);
    binary(absolute, target, 'executable');
    if (platform.os === 'win32' && !file.endsWith('.exe')) throw Error(`expected .exe filename: ${file}`);
    return absolute;
  });
  for (const file of executables) {
    if (path.posix.dirname(file) !== path.posix.dirname(lock.compiler)) throw Error('put both private tools in the same directory');
  }
  const sysroot = lockedDirectory(lock.sysroot);
  const resourceDir = lockedDirectory(lock.resourceDir);
  const headerDirs = lock.headers;
  if (!Array.isArray(headerDirs?.c) || !headerDirs.c.length || !Array.isArray(headerDirs.cpp) || !headerDirs.cpp.length) {
    throw Error('private target C and C++ include trees are required');
  }
  const cHeaders = headerDirs.c.map(lockedDirectory);
  const cppHeaders = headerDirs.cpp.map(lockedDirectory);
  if (!files.includes(`${lock.resourceDir}/include/stdint.h`)) throw Error('Clang resource headers must include stdint.h');
  const link = {};
  for (const mode of ['c', 'cpp', 'loader']) {
    const recipe = lock.link?.[mode];
    if (!Array.isArray(recipe?.before) || !Array.isArray(recipe.after) || !recipe.after.length) {
      throw Error(`missing explicit startup/library link inputs for ${mode}`);
    }
    link[mode] = { before: recipe.before.map(lockedFile), after: recipe.after.map(lockedFile) };
  }
  if (!link.cpp.after.some(file => !link.c.after.includes(file))) throw Error('explicit C++ runtime link inputs are required');
  return { compiler, linker, sysroot, resourceDir, cHeaders, cppHeaders, link, files, executables, triple: lock.triple, versions: lock.versions };
}

module.exports = { verifyToolchain };
