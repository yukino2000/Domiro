'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { entry, host, nativeTarget, ver } = require('./payload.cjs');
const { npm, run } = require('./process.cjs');

function install(tarballs, version, prefix, manager) {
  nativeTarget(host);
  if (!ver.test(version) || !['npm', 'bun'].includes(manager)) throw Error('expected a package version and npm or bun');
  const thin = entry(tarballs, `domiro-${version}.tgz`);
  const native = entry(tarballs, `domiro-${host}-${version}.tgz`);
  fs.mkdirSync(prefix, { recursive: true });
  if (fs.readdirSync(prefix).length) throw Error(`installation destination must be empty: ${prefix}`);
  const local = file => `file:${path.relative(prefix, file).replaceAll('\\', '/')}`;
  const deps = { domiro: local(thin), [`@domiro/${host}`]: local(native) };
  fs.writeFileSync(path.join(prefix, 'package.json'), `${JSON.stringify({ name: 'domiro-local', private: true, dependencies: deps }, null, 2)}\n`, { flag: 'wx' });
  // Every declared dependency points to a local archive. An unreachable registry
  // also prevents unexpected transitive dependencies from fetching over network.
  const env = { ...process.env, npm_config_registry: 'http://127.0.0.1:1/', BUN_CONFIG_REGISTRY: 'http://127.0.0.1:1/' };
  const opts = { cwd: prefix, env };
  if (manager === 'npm') npm(['install', '--offline', '--ignore-scripts', '--no-audit', '--no-fund', '--cache', path.join(prefix, '.npm-cache')], opts);
  else run('bun', ['install', '--ignore-scripts', '--registry', 'http://127.0.0.1:1/', '--cache-dir', path.join(prefix, '.bun-cache')], opts);
}

module.exports = { install };
if (require.main === module) {
  try {
    const [tarballs, version, prefix, manager, ...extra] = process.argv.slice(2);
    if (!tarballs || !version || !prefix || !manager || extra.length) {
      throw Error('usage: node packaging/install.cjs <tarball-dir> <version> <empty-prefix> <npm|bun>');
    }
    install(path.resolve(tarballs), version, path.resolve(prefix), manager);
  } catch (error) {
    console.error(`install: ${error.message}`);
    process.exitCode = 1;
  }
}
