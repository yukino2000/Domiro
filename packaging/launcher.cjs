#!/usr/bin/env node
'use strict';
const path = require('node:path');
const { spawn } = require('node:child_process');

function main(args) {
  const target = `${process.platform}-${process.arch}`;
  if (target !== 'win32-x64' && target !== 'linux-x64') throw Error(`unsupported Domiro platform: ${target}`);
  const name = `@domiro/${target}`;
  let manifest;
  try {
    manifest = require.resolve(`${name}/package.json`);
  } catch (error) {
    if (error.code !== 'MODULE_NOT_FOUND') throw error;
    throw Error(`missing ${name}; install the matching Domiro platform tarball in the same local project`);
  }
  const ownVersion = require('./package.json').version;
  const native = require(manifest);
  if (native.name !== name || native.version !== ownVersion) throw Error(`Domiro ${ownVersion} requires ${name}@${ownVersion}`);
  const root = path.dirname(manifest);
  const bin = path.join(root, 'bin');
  const cli = path.join(bin, 'domiro_cli.mjs');
  const windows = process.platform === 'win32';
  const program = windows ? path.join(bin, 'domiro.exe') : process.execPath;
  const runtimeArgs = windows ? [] : process.versions.bun ? ['--no-env-file', cli] : [cli];
  const env = { ...process.env };
  delete env.DOMIRO_LAUNCHER_PATH;
  delete env.DOMIRO_SYSTEM_DIRECTORY;
  const child = spawn(program, [...runtimeArgs, ...args], { env, stdio: 'inherit', windowsHide: true });
  child.on('error', error => {
    console.error(`domiro: ${error.message}`);
    process.exitCode = 1;
  });
  child.on('exit', (status, signal) => {
    if (signal && process.platform !== 'win32') process.kill(process.pid, signal);
    else process.exitCode = status ?? 1;
  });
}

try {
  main(process.argv.slice(2));
} catch (error) {
  console.error(`domiro: ${error.message}`);
  process.exitCode = 1;
}
