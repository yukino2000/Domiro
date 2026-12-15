// SPDX-License-Identifier: MIT
// Exactly the upstream minimal SDK used to build domiro_surface on each platform.
const { webEngineFiles } = require('./engine-catalogue.cjs');
const revision = '158.0.7+g8900448+chromium-158.0.8127.108';
const archives = {
  'win32-x64': ['windows64', 181219954, '023833365c59078555fc083642083dfdd047213bc91f2fbf54074089bfc3e9af'],
  'linux-x64': ['linux64', 339832832, 'c3000d1c405d083ecc8607908a1c211a1ea069c208a129de32d1fdf462381085'],
};
function cefArchive(target) {
  if (!Object.hasOwn(archives, target)) throw Error('Unsupported CEF target');
  const [os, size, sha256] = archives[target];
  const root = `cef_binary_${revision}_${os}_minimal`;
  return { root, size, sha256, url: `https://cef-builds.spotifycdn.com/${encodeURIComponent(root)}.tar.bz2` };
}

function cefMember(target, path) {
  const { root } = cefArchive(target);
  if (path === 'licenses/domiro-behavior/CEF.CREDITS.html') return `${root}/CREDITS.html`;
  if (!webEngineFiles(target).includes(path) || path === 'domiro_surface' || path === 'domiro_surface.dll') {
    throw Error(`Not a CEF archive member: ${path}`);
  }
  if (path === 'domiro_surface.exe') return `${root}/Release/bootstrap.exe`;
  const folder = path.endsWith('.pak') || path === 'icudtl.dat' ? 'Resources' : 'Release';
  return `${root}/${folder}/${path}`;
}
module.exports = { cefArchive, cefMember };
