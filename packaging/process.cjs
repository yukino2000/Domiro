'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

function run(executable, args, options = {}) {
  const result = spawnSync(executable, args, { stdio: 'inherit', ...options });
  if (result.error) throw result.error;
  if (result.status !== 0) throw Error(`${path.basename(executable)} exited ${result.signal ?? result.status}`);
  return result.stdout;
}

function npm(args, options) {
  if (process.platform !== 'win32') return run('npm', args, options);
  const override = process.env.DOMIRO_NPM_CLI;
  const direct = path.join(path.dirname(process.execPath), 'node_modules', 'npm', 'bin', 'npm-cli.js');
  const fromWrapper = process.env.npm_execpath;
  const script = override || (fromWrapper && /npm-cli\.js$/i.test(fromWrapper) ? fromWrapper : direct);
  if (!fs.existsSync(script)) throw Error('cannot find npm-cli.js; point DOMIRO_NPM_CLI to the installed npm JavaScript entrypoint');
  return run(process.execPath, [script, ...args], options);
}

module.exports = { npm, run };
