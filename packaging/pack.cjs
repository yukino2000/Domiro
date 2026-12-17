'use strict';
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { parseEngineCatalogue } = require('./engine-catalogue.cjs');
const { assetManifest, digest, host, nativeTarget, sha } = require('./payload.cjs');
const { verifyToolchain } = require('./toolchain.cjs');
const { npm, run } = require('./process.cjs');
const stageGuides = require('./author-guides.cjs');

function manifest(dir, value) {
  fs.writeFileSync(path.join(dir, 'package.json'), `${JSON.stringify(value, null, 2)}\n`);
}

function copy(sourceRoot, destinationRoot, relative, executable = false) {
  const dest = path.join(destinationRoot, relative);
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  fs.copyFileSync(path.join(sourceRoot, relative), dest);
  fs.chmodSync(dest, executable ? 0o755 : 0o644);
}

function archive(dir, out, expected, executable = []) {
  const result = JSON.parse(npm(['pack', '--offline', '--ignore-scripts', '--json', '--pack-destination', out], {
    cwd: dir, stdio: ['ignore', 'pipe', 'inherit'], encoding: 'utf8', maxBuffer: 128 * 1024 * 1024,
  }));
  const [{ filename, files }] = result;
  const contents = new Map(files.map(file => [file.path, file.mode]));
  for (const file of expected) if (!contents.has(file)) throw Error(`npm omitted required package file: ${file}`);
  for (const file of executable) if (!(contents.get(file) & 0o100)) throw Error(`npm packed non-executable Linux entry: ${file}`);
  return filename;
}

function nativeArchive(dir, out, filename, expected, executable) {
  // The staging tree is already allowlisted. Avoid npm-packlist walking the
  // full compiler tree, while preserving npm's package/ archive layout.
  const tar = process.platform === 'win32' ? 'tar.exe' : 'tar';
  const staged = path.join(path.dirname(dir), 'package');
  fs.renameSync(dir, staged);
  for (const file of executable) fs.accessSync(path.join(staged, file), fs.constants.X_OK);
  const archiveFile = path.join(out, filename);
  run(tar, ['-czf', archiveFile, '-C', path.dirname(staged), 'package']);
  const listing = path.join(path.dirname(staged), 'tar-list.txt');
  const fd = fs.openSync(listing, 'wx');
  try {
    run(tar, ['-tf', archiveFile], { stdio: ['ignore', fd, 'inherit'] });
  } finally {
    fs.closeSync(fd);
  }
  const contents = fs.readFileSync(listing, 'utf8').split(/\r?\n/).filter(file => file && !file.endsWith('/')).sort();
  const paths = expected.map(file => `package/${file}`).sort();
  if (contents.length !== paths.length || contents.some((file, index) => file !== paths[index])) {
    throw Error('native archive differs from the validated file inventory');
  }
  return filename;
}

function pack(root, output, pin, engines, allowLocalEngineMirror) {
  if (pin !== undefined && !sha.test(pin)) throw Error('expected reviewed toolchain lock SHA-256');
  const { data, binaries, declared, licenseFiles } = assetManifest(root, pin !== undefined);
  if (allowLocalEngineMirror && !/^0\.0\.0-local\./.test(data.version)) {
    throw Error('--allow-local-engine-mirror requires a 0.0.0-local.* package version');
  }
  if (data.target === 'linux-x64' && process.platform !== 'linux') throw Error('pack Linux payload on Linux so npm preserves executable modes');
  const toolchain = pin === undefined ? null : verifyToolchain(root, data.target, pin);
  const target = nativeTarget(data.target);
  const cataloguePath = 'bin/engines.json';
  let catalogue;
  if (engines !== undefined) {
    const stat = fs.lstatSync(engines);
    if (!stat.isFile() || stat.size > 1024 * 1024) throw Error('expected a regular engine catalogue file up to 1 MiB');
    catalogue = fs.readFileSync(engines);
    if (catalogue.length > 1024 * 1024) throw Error('engine catalogue exceeds 1 MiB');
    const entries = parseEngineCatalogue(
      JSON.parse(new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(catalogue)),
      { allowFile: allowLocalEngineMirror },
    );
    if (!Object.hasOwn(entries.platforms, data.target)) throw Error(`engine catalogue does not declare ${data.target}`);
  }
  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'domiro-pack-'));
  try {
    const native = path.join(scratch, 'native');
    const thin = path.join(scratch, 'thin');
    const tarballs = path.join(scratch, 'tarballs');
    for (const dir of [native, thin, tarballs]) fs.mkdirSync(dir);
    const original = path.join(root, data.notices.domiro.files[0]);
    for (const dir of [native, thin]) fs.copyFileSync(original, path.join(dir, 'LICENSE'));
    for (const file of [...declared, ...licenseFiles]) copy(root, native, file, binaries.includes(file));
    if (catalogue) fs.writeFileSync(path.join(native, cataloguePath), catalogue, { flag: 'wx', mode: 0o644 });
    const ownFiles = ['native.cjs', 'payload.cjs', 'toolchain.cjs', 'process.cjs',
      'sdk/include/domiro_behavior.h', 'sdk/examples/counter.c', 'sdk/examples/counter.cpp', 'sdk/loader.c'];
    for (const file of ownFiles) copy(__dirname, native, file);
    const frameSDK = 'sdk/include/domiro_frame_behavior.h';
    const frameSource = path.join(__dirname, '../native-behavior/include/domiro_frame_behavior.h');
    if (toolchain?.driver === 'zig' && !toolchain.sdkFrameSha256) throw Error('Zig candidate must bind the frame SDK SHA-256');
    if (toolchain?.sdkFrameSha256 && digest(frameSource) !== toolchain.sdkFrameSha256) throw Error('frame SDK differs from the toolchain lock');
    fs.copyFileSync(frameSource, path.join(native, frameSDK), fs.constants.COPYFILE_EXCL);
    ownFiles.push(frameSDK);
    const packagedTools = toolchain ? ['toolchain.lock.json', ...toolchain.files] : [];
    for (const file of packagedTools) copy(root, native, file, toolchain.executables.includes(file));
    fs.writeFileSync(path.join(native, 'installation.json'), `${JSON.stringify({
      format: 'domiro.installation/1', version: data.version, target: data.target,
      distribution: toolchain ? 'toolchain-candidate' : 'core', releaseQualified: false,
      shaderTools: data.shaderTools === true,
      ...(toolchain ? { toolchainLockSha256: pin } : {}),
    }, null, 2)}\n`);
    fs.copyFileSync(path.join(root, 'domiro.payload.json'), path.join(native, 'redistribution.json'));
    const guides = stageGuides(native, data.version);
    stageGuides(thin, data.version);
    const nativeFiles = ['LICENSE', 'installation.json', 'redistribution.json', ...declared, ...licenseFiles, ...ownFiles, ...packagedTools,
      ...guides, ...(catalogue ? [cataloguePath] : [])];
    manifest(native, { name: `@domiro/${data.target}`, version: data.version, private: true, license: 'SEE LICENSE IN LICENSE',
      description: `Domiro ${data.target} native payload`, os: [target.os], cpu: ['x64'],
      files: [...nativeFiles.filter(file => !file.startsWith('toolchain/')), ...(toolchain ? ['toolchain/'] : [])] });
    manifest(thin, { name: 'domiro', version: data.version, private: true, license: 'MIT',
      optionalDependencies: { '@domiro/win32-x64': data.version, '@domiro/linux-x64': data.version },
      description: 'Domiro local platform dispatcher', bin: { domiro: 'launcher.cjs' },
      types: './behavior.d.ts', files: ['launcher.cjs', 'behavior.d.ts', 'LICENSE', ...guides] });
    copy(__dirname, thin, 'launcher.cjs', true);
    copy(__dirname, thin, 'behavior.d.ts');
    const linuxExecutables = data.target === 'linux-x64' ? [...binaries, ...(toolchain?.executables ?? [])] : [];
    const archives = [archive(thin, tarballs, ['package.json', 'LICENSE', 'launcher.cjs', 'behavior.d.ts', ...guides]),
      nativeArchive(native, tarballs, `domiro-${data.target}-${data.version}.tgz`, ['package.json', ...new Set(nativeFiles)], linuxExecutables)];
    fs.mkdirSync(output, { recursive: true });
    for (const file of archives) {
      const destination = path.join(output, file);
      if (fs.existsSync(destination) && digest(destination) !== digest(path.join(tarballs, file))) {
        throw Error(`refusing to overwrite different tarball: ${destination}`);
      }
    }
    for (const file of archives) {
      const destination = path.join(output, file);
      if (!fs.existsSync(destination)) fs.copyFileSync(path.join(tarballs, file), destination, fs.constants.COPYFILE_EXCL);
    }
    console.log(JSON.stringify({ target: data.target, packHost: host, releaseQualified: false, archives }, null, 2));
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }
}

try {
  const [root, output, ...flags] = process.argv.slice(2);
  const options = new Map();
  const localMirrorFlag = '--allow-local-engine-mirror';
  const usage = 'usage: node packaging/pack.cjs <assembled-payload> <tarball-dir> [--toolchain-lock-sha256 <sha256>] [--engines <catalogue.json> [--allow-local-engine-mirror]]';
  if (!root || !output) throw Error(usage);
  let allowLocalEngineMirror = false;
  for (let i = 0; i < flags.length;) {
    const flag = flags[i++];
    if (flag === localMirrorFlag && !allowLocalEngineMirror) {
      allowLocalEngineMirror = true;
      continue;
    }
    const value = flags[i++];
    if (!['--toolchain-lock-sha256', '--engines'].includes(flag) || !value || value.startsWith('--') || options.has(flag)) throw Error(usage);
    options.set(flag, value);
  }
  const engines = options.get('--engines');
  if (allowLocalEngineMirror && engines === undefined) throw Error(`${localMirrorFlag} requires --engines`);
  pack(path.resolve(root), path.resolve(output), options.get('--toolchain-lock-sha256'),
    engines === undefined ? undefined : path.resolve(engines), allowLocalEngineMirror);
} catch (error) {
  console.error(`pack: ${error.message}`);
  process.exitCode = 1;
}
