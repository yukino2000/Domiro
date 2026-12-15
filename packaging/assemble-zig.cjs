'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { digest, entry, filesUnder, host, nativeTarget } = require('./payload.cjs');
const { run } = require('./process.cjs');
const { verifyToolchain } = require('./toolchain.cjs');

const zigVersion = '0.14.1';
const llvmVersion = '19.1.7';
const componentLicenses = {
  Clang: 'ebcd9bbf783a73d05c53ba4d586b8d5813dcdf3bbec50265860ccc885e606f47',
  LLD: 'f7891568956e34643eb6a0db1462db30820d40d7266e2a78063f2fe233ece5a0',
  LLVM: '8d85c1057d742e597985c7d4e6320b015a9139385cff4cbae06ffc0ebe89afee',
};
const assets = {
  'win32-x64': {
    zig: ['zig-x86_64-windows-0.14.1.zip', '554f5378228923ffd558eac35e21af020c73789d87afeabf4bfd16f2e6feed2c'],
  },
  'linux-x64': {
    zig: ['zig-x86_64-linux-0.14.1.tar.xz', '24aeeec8af16c381934a6cd7d95c807a8cb2cf7df9fa40d359aa884195c4716c'],
  },
};

function assemble(root, cache) {
  const manifestFile = entry(root, 'domiro.payload.json');
  const manifest = JSON.parse(fs.readFileSync(manifestFile, 'utf8'));
  const { target } = manifest;
  const platform = nativeTarget(target);
  if (host !== target || manifest.format !== 'domiro.payload/1') throw Error('assemble on the matching native host with domiro.payload/1');
  const lockFile = path.join(root, 'toolchain.lock.json');
  const toolDirectory = path.join(root, 'toolchain');
  const noticeDestination = path.join(root, 'licenses', 'private-toolchain');
  for (const dir of [lockFile, toolDirectory, noticeDestination]) {
    if (fs.lstatSync(dir, { throwIfNoEntry: false })) throw Error(`refusing to replace ${dir}`);
  }
  const inputs = Object.fromEntries(Object.entries(assets[target]).map(([key, [name, sha256]]) => {
    const file = entry(cache, name);
    if (digest(file) !== sha256) throw Error(`upstream archive digest mismatch: ${file}`);
    return [key, { name, sha256, file, url: `https://ziglang.org/download/${zigVersion}/${name}` }];
  }));
  const llvmNotices = Object.entries(componentLicenses).map(([component, sha256]) => {
    const name = `${component}-${llvmVersion}-LICENSE.txt`;
    const file = entry(cache, name);
    if (digest(file) !== sha256) throw Error(`upstream notice digest mismatch: ${file}`);
    const url = `https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-${llvmVersion}/${component.toLowerCase()}/LICENSE.TXT`;
    return { name, file, url, sha256 };
  });
  if (!Array.isArray(manifest.behaviorHosts) || manifest.behaviorHosts.length !== 1 || manifest.behaviorHosts[0] !== 'native') {
    throw Error('Zig candidate requires the assembled native behavior host');
  }
  entry(root, 'licenses', true);
  const scratch = fs.mkdtempSync(path.join(root, '.zig-assembly-'));
  const owned = [];
  try {
    const unpack = path.join(scratch, 'unpack');
    fs.mkdirSync(unpack);
    run(process.platform === 'win32' ? 'tar.exe' : 'tar', ['-xf', inputs.zig.file, '-C', unpack]);
    const archiveRoot = `zig-x86_64-${platform.os === 'win32' ? 'windows' : 'linux'}-${zigVersion}`;
    const payload = path.join(scratch, 'toolchain');
    fs.renameSync(entry(unpack, archiveRoot, true), payload);
    const compiler = `toolchain/zig${platform.extension}`;
    const files = Object.fromEntries(filesUnder(scratch, 'toolchain', true).map(file => [file, digest(path.join(scratch, file))]));
    const versions = { zig: zigVersion, clang: `${llvmVersion} in Zig ${zigVersion}`, lld: `${llvmVersion} in Zig ${zigVersion}`,
      sysroot: `Zig ${zigVersion} libc`, cxxRuntime: `Zig ${zigVersion} libc++` };
    const repo = path.resolve(__dirname, '..');
    const sdkFrameSha256 = digest(entry(repo, 'native-behavior/include/domiro_frame_behavior.h'));
    const lock = { format: 'domiro.toolchain/1', driver: 'zig', target, triple: platform.triple, sdkAbi: 1,
      versions, compiler, libraryDir: 'toolchain/lib', sdkFrameSha256, files };
    const tmpLock = path.join(scratch, 'toolchain.lock.json');
    const text = value => `${JSON.stringify(value, null, 2)}\n`;
    fs.writeFileSync(tmpLock, text(lock));
    const pin = digest(tmpLock);
    verifyToolchain(scratch, target, pin);

    const noticeDir = path.join(scratch, 'notices');
    fs.mkdirSync(noticeDir);
    const copies = {
      'Zig-MIT.txt': 'LICENSE', 'libcxx.txt': 'lib/libcxx/LICENSE.TXT', 'libcxxabi.txt': 'lib/libcxxabi/LICENSE.TXT',
      'libunwind.txt': 'lib/libunwind/LICENSE.TXT', 'glibc-LICENSES.txt': 'lib/libc/glibc/LICENSES',
      'mingw-COPYING.txt': 'lib/libc/mingw/COPYING', 'wasi-LICENSE.txt': 'lib/libc/wasi/LICENSE',
      'wasi-APACHE.txt': 'lib/libc/wasi/LICENSE-APACHE', 'wasi-APACHE-LLVM.txt': 'lib/libc/wasi/LICENSE-APACHE-LLVM',
      'wasi-MIT.txt': 'lib/libc/wasi/LICENSE-MIT', 'cloudlibc.txt': 'lib/libc/wasi/libc-bottom-half/cloudlibc/LICENSE',
    };
    for (const [name, from] of Object.entries(copies)) fs.copyFileSync(entry(payload, from), path.join(noticeDir, name));
    for (const { name, file } of llvmNotices) fs.copyFileSync(file, path.join(noticeDir, name));
    fs.writeFileSync(path.join(noticeDir, 'ORIGIN.json'), text({
      scope: 'local candidate only; complete redistribution/relinking obligations not reviewed',
      zigIndex: 'https://ziglang.org/download/index.json', zigSource: 'https://ziglang.org/download/0.14.1/zig-0.14.1.tar.xz',
      zigBootstrap: 'https://github.com/ziglang/zig-bootstrap/tree/de1b01a8c1dddf75a560123ac1c2ab182b4830da',
      target, files: [...Object.values(inputs), ...llvmNotices].map(({ name, sha256, url }) => ({ name, sha256, url })),
    }));
    const notice = (version, ...names) => ({ version, files: names.map(name => `licenses/private-toolchain/${name}`) });
    const declarations = {
      zig: notice(versions.zig, 'Zig-MIT.txt', 'ORIGIN.json'),
      clang: notice(versions.clang, `Clang-${llvmVersion}-LICENSE.txt`, `LLVM-${llvmVersion}-LICENSE.txt`, 'ORIGIN.json'),
      lld: notice(versions.lld, `LLD-${llvmVersion}-LICENSE.txt`, `LLVM-${llvmVersion}-LICENSE.txt`, 'ORIGIN.json'),
      sysroot: notice(versions.sysroot, ...Object.keys(copies).filter(name => /^(glibc|mingw|wasi|cloudlibc)/.test(name))),
      'cxx-runtime': notice(versions.cxxRuntime, 'libcxx.txt', 'libcxxabi.txt', 'libunwind.txt'),
    };
    for (const [name, declaration] of Object.entries(declarations)) {
      declaration.files = [...new Set([...(manifest.notices?.[name]?.files ?? []), ...declaration.files])];
    }
    fs.writeFileSync(path.join(scratch, 'domiro.payload.json'), text({ ...manifest, notices: { ...manifest.notices, ...declarations } }));
    for (const [from, to] of [[payload, toolDirectory], [noticeDir, noticeDestination], [tmpLock, lockFile]]) {
      fs.renameSync(from, to);
      owned.push(to);
    }
    fs.renameSync(path.join(scratch, 'domiro.payload.json'), manifestFile);
    return pin;
  } catch (error) {
    for (const dir of owned.reverse()) fs.rmSync(dir, { recursive: true, force: true });
    throw error;
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }
}

if (require.main === module) {
  try {
    const [root, cache, ...extra] = process.argv.slice(2);
    if (!root || !cache || extra.length) throw Error('usage: node packaging/assemble-zig.cjs <native-payload> <upstream-cache>');
    console.log(assemble(path.resolve(root), path.resolve(cache)));
  } catch (error) {
    console.error(`assemble-zig: ${error.message}`);
    process.exitCode = 1;
  }
}

module.exports = { assemble, assets };
