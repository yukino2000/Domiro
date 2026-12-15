'use strict';

const compiler = 'domiro-behavior';
const noticePrefix = 'licenses/domiro-behavior/';
const filesByTarget = Object.freeze({
  'win32-x64': Object.freeze({ compiler: `${compiler}.exe`, component: 'domiro-behavior-runtime.dll', webHost: 'domiro_surface.exe' }),
  'linux-x64': Object.freeze({ compiler, component: 'libdomiro-behavior-runtime.so', webHost: 'domiro_surface' }),
});

// Windows x64 stock CEF runtime inventory (SDK CEF_BINARY_FILES and
// CEF_RESOURCE_FILES), plus Domiro's sandbox bootstrap and client DLL.
const windowsWebFiles = Object.freeze([
  'chrome_100_percent.pak',
  'chrome_200_percent.pak',
  'chrome_elf.dll',
  'd3dcompiler_47.dll',
  'domiro_surface.dll',
  filesByTarget['win32-x64'].webHost,
  'dxcompiler.dll',
  'icudtl.dat',
  'libcef.dll',
  'locales/en-US.pak',
  'locales/zh-CN.pak',
  'resources.pak',
  'v8_context_snapshot.bin',
  'vk_swiftshader.dll',
  'vk_swiftshader_icd.json',
  'vulkan-1.dll',
]);

// Linux x64 stock CEF uses the user-namespace sandbox, not a setuid helper.
const linuxWebFiles = Object.freeze([
  'chrome_100_percent.pak',
  'chrome_200_percent.pak',
  filesByTarget['linux-x64'].webHost,
  'icudtl.dat',
  'libcef.so',
  'libvk_swiftshader.so',
  'libvulkan.so.1',
  'locales/en-US.pak',
  'locales/zh-CN.pak',
  'resources.pak',
  'v8_context_snapshot.bin',
  'vk_swiftshader_icd.json',
]);

function webEngineFiles(target) {
  if (target === 'win32-x64') return windowsWebFiles;
  if (target === 'linux-x64') return linuxWebFiles;
  throw Error(`unsupported web engine target: ${target}`);
}

function engineFiles(target) {
  if (!Object.hasOwn(filesByTarget, target)) throw Error(`unsupported engine target: ${target}`);
  return filesByTarget[target];
}

function isEngineNoticeName(name) {
  return typeof name === 'string' && /^[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}$/.test(name) && !name.endsWith('.') &&
    !/^(?:CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])(?:\.|$)/i.test(name);
}

const record = value => value !== null && typeof value === 'object' && !Array.isArray(value);
const hasOnly = (value, keys) => record(value) && Object.keys(value).length === keys.length &&
  keys.every(key => Object.hasOwn(value, key));

function validUrl(value, allowFile) {
  if (typeof value !== 'string' || /[\x00-\x20\x7f\\#]/.test(value)) return false;
  let url;
  try { url = new URL(value); } catch { return false; }
  if (/^https:\/\//i.test(value) && url.protocol === 'https:') {
    return Boolean(url.hostname) && !url.username && !url.password;
  }
  // Local fixtures require explicit opt-in; release packaging uses the HTTPS-only default.
  return allowFile && /^file:\/\/\/[^/]/i.test(value) && url.protocol === 'file:' && !url.host && !value.includes('?');
}

function parseEngineCatalogue(input, { allowFile = false, allowBundled = false } = {}) {
  if (!hasOnly(input, ['version', 'platforms']) || input.version !== 1 || !record(input.platforms)) {
    throw Error('engines.json must declare version 1 and a platforms object');
  }
  const targets = Object.entries(input.platforms);
  const fileKeys = ['path', 'url', 'size', 'sha256'];
  for (const [target, extensions] of targets) {
    const { compiler, component } = engineFiles(target);
    const variants = record(extensions) ? Object.entries(extensions) : [];
    if (!variants.length || variants.some(([kind]) => kind !== 'js' && kind !== 'web')) {
      throw Error(`engines.json ${target} must declare js and/or web`);
    }
    for (const [kind, extension] of variants) {
      const where = `engines.json ${target}/${kind}`;
      const webFiles = kind === 'web' ? webEngineFiles(target) : [];
      const required = new Set([compiler, component, ...webFiles]);
      let webBytesRemaining = (target === 'linux-x64' ? 2048 : 512) * 1024 * 1024;
      const minimum = required.size + 1; // Require a notice as well as the executable payload.
      if (!hasOnly(extension, ['files']) || !Array.isArray(extension.files) || extension.files.length < minimum || extension.files.length > 256) {
        throw Error(`${where} must declare ${minimum}–256 files`);
      }
      const seen = new Set();
      for (const file of extension.files) {
        if (!hasOnly(file, fileKeys) || typeof file.path !== 'string' ||
            !Number.isSafeInteger(file.size) || file.size <= 0 || typeof file.sha256 !== 'string' || !/^[0-9a-f]{64}$/.test(file.sha256) ||
            !(allowBundled && file.url === `bundle:${kind}/${file.path}`) && !validUrl(file.url, allowFile)) {
          throw Error(`${where} has an invalid file record (expected path, a permitted source, size and SHA-256)`);
        }
        if (!required.has(file.path) &&
            !(file.path.startsWith(noticePrefix) && isEngineNoticeName(file.path.slice(noticePrefix.length)))) {
          throw Error(`${where} has an unexpected file path: ${file.path}`);
        }
        const key = file.path.toLowerCase();
        if (seen.has(key)) throw Error(`${where} has a duplicate file path: ${file.path}`);
        seen.add(key);
        if (webFiles.includes(file.path)) {
          webBytesRemaining -= file.size;
          if (webBytesRemaining < 0) throw Error(`${where} exceeds the web engine byte limit`);
        }
      }
      for (const path of required) {
        if (!seen.has(path.toLowerCase())) throw Error(`${where} must declare ${path}`);
      }
    }
  }
  return input;
}

module.exports = { engineFiles, webEngineFiles, isEngineNoticeName, parseEngineCatalogue };
