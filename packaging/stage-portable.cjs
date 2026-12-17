'use strict';
const fs = require('node:fs');
const { join, resolve } = require('node:path');
const { createHash } = require('node:crypto');
const { engineFiles, webEngineFiles, parseEngineCatalogue } = require('./engine-catalogue.cjs');
const { cefArchive, cefMember } = require('./cef-archive.cjs');

async function digest(file) {
  const hash = createHash('sha256');
  const stat = fs.lstatSync(file);
  if (!stat.isFile()) throw Error(`Not a regular file: ${file}`);
  for await (const bytes of fs.createReadStream(file)) hash.update(bytes);
  return { size: stat.size, sha256: hash.digest('hex') };
}

async function main(target, bin, web, sdk) {
  if (!sdk) throw Error('stage-portable.cjs TARGET CORE_BIN INSTALLED_WEB_HOST EXTRACTED_MINIMAL_SDK');
  const { compiler, component } = engineFiles(target);
  const archive = cefArchive(target);
  const bridge = target === 'win32-x64' ? 'domiro_surface.dll' : 'domiro_surface';
  const notices = 'licenses/domiro-behavior/';
  const common = [compiler, component, ...['QuickJS-ng.LICENSE', 'QuickJS-ng.ORIGIN', 'nlohmann-json.LICENSE'].map(n => notices + n)];
  const bundled = [...common, bridge, notices + 'CEF.LICENSE'];
  const payload = join(resolve(bin), 'components');
  fs.mkdirSync(payload);
  fs.mkdirSync(join(payload, notices), { recursive: true });
  for (const path of bundled) {
    fs.copyFileSync(join(web, path), join(payload, path), fs.constants.COPYFILE_EXCL);
  }
  const variants = {};
  for (const kind of ['js', 'web']) {
    const files = [];
    const paths = kind === 'js' ? common : [...common, ...webEngineFiles(target), notices + 'CEF.LICENSE', notices + 'CEF.CREDITS.html'];
    for (const path of paths) {
      const local = bundled.includes(path);
      const source = local ? join(payload, path) : join(sdk, cefMember(target, path).slice(archive.root.length + 1));
      files.push({ path, url: local ? `bundle:${kind}/${path}` : archive.url, ...await digest(source) });
    }
    variants[kind] = { files };
  }
  const catalogue = parseEngineCatalogue({ version: 1, platforms: { [target]: variants } }, { allowBundled: true });
  fs.writeFileSync(join(bin, 'engines.json'), JSON.stringify(catalogue) + '\n', { flag: 'wx' });
  const root = resolve(bin, '..');
  const { version } = JSON.parse(fs.readFileSync(join(root, 'package.json'), 'utf8'));
  require('./author-guides.cjs')(root, version);
}
main(...process.argv.slice(2)).catch(error => { console.error(error.message); process.exitCode = 1; });
