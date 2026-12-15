'use strict';
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { createHash } = require('node:crypto');
const { binary, entry, host, nativeTarget, sha } = require('./payload.cjs');
const { run } = require('./process.cjs');
const { verifyToolchain } = require('./toolchain.cjs');

function toolEnvironment(compiler, scratch) {
  // Do not inherit compiler/include/library overrides or user tool PATH. Windows
  // process loading still needs the operating system's own SystemRoot.
  const env = { PATH: path.dirname(compiler), TMPDIR: scratch, TEMP: scratch, TMP: scratch, LC_ALL: 'C' };
  if (process.platform === 'win32') env.SystemRoot = process.env.SystemRoot;
  return env;
}

function compile(root, tools, mode, sources, output, scratch, earlierObjects = [], frameHeader) {
  const windows = process.platform === 'win32';
  const isCpp = mode === 'cpp';
  const isLibrary = mode !== 'loader';
  const header = frameHeader ?? entry(root, 'sdk/include', true);
  const defines = isLibrary ? (frameHeader
    ? ['-DDOMIRO_FRAME_BUILD_MODULE', '-include', path.join(frameHeader, 'domiro_frame_behavior.h')]
    : ['-DDOMIRO_BUILDING_BEHAVIOR']) : [];
  const env = toolEnvironment(tools.compiler, scratch);
  if (tools.driver === 'zig') {
    env.ZIG_LIB_DIR = tools.libraryDir;
    env.ZIG_GLOBAL_CACHE_DIR = path.join(scratch, 'zig-global-cache');
    env.ZIG_LOCAL_CACHE_DIR = path.join(scratch, 'zig-local-cache');
    const target = windows ? 'x86_64-windows-gnu' : 'x86_64-linux-gnu.2.28';
    const command = [isCpp ? 'c++' : 'cc', '-target', target, '-O2'];
    const objects = sources.map((file, index) => {
      const object = path.join(scratch, `${mode}-${index}.o`);
      run(tools.compiler, [...command, isCpp ? '-std=c++17' : '-std=c11', '-I', header,
        '-fvisibility=hidden', ...defines,
        ...(!windows && isLibrary ? ['-fPIC'] : []), ...(windows && !isLibrary ? ['-D_WIN32_WINNT=0x0602'] : []),
        '-c', file, '-o', object], { cwd: scratch, env });
      return object;
    });
    if (!output) return objects;
    run(tools.compiler, [...command, ...(isLibrary ? ['-shared'] : windows ? ['-municode'] : ['-ldl']),
      ...(isLibrary && !windows ? ['-Wl,-z,defs'] : []), ...earlierObjects, ...objects, '-o', output], { cwd: scratch, env });
    binary(output, host, isLibrary ? 'library' : 'executable');
    return;
  }
  const driver = ['--no-default-config', `--target=${tools.triple}`, `--sysroot=${tools.sysroot}`, `-resource-dir=${tools.resourceDir}`];
  const includes = [...(isCpp ? tools.cppHeaders : []), path.join(tools.resourceDir, 'include'), ...tools.cHeaders];
  const objects = sources.map((file, index) => {
    const obj = path.join(scratch, `${mode}-${index}.o`);
    run(tools.compiler, [...driver, '-x', isCpp ? 'c++' : 'c', isCpp ? '-std=c++17' : '-std=c11', '-nostdinc',
      '-I', header, ...includes.flatMap(dir => ['-isystem', dir]), '-O2', '-fvisibility=hidden',
      ...defines,
      ...(!windows && isLibrary ? ['-fPIC'] : []), ...(windows && !isLibrary ? ['-D_WIN32_WINNT=0x0602'] : []),
      '-c', file, '-o', obj], { cwd: scratch, env });
    return obj;
  });
  if (!output) return objects;
  const link = tools.link[mode];
  run(tools.compiler, [...driver, '--ld-path=' + tools.linker, '-nostdlib',
    ...(isLibrary ? ['-shared', ...(!windows ? ['-Wl,-z,defs'] : [])] : []),
    ...(windows && !isLibrary ? ['-municode'] : []),
    ...link.before, ...earlierObjects, ...objects, ...link.after, '-o', output], { cwd: scratch, env });
  binary(output, host, isLibrary ? 'library' : 'executable');
}

const usage = 'domiro native build <new-output.dll|.so> <source.c|.cpp>... | domiro native smoke';

function packageToolchain(root) {
  const installation = JSON.parse(fs.readFileSync(entry(root, 'installation.json'), 'utf8'));
  if (installation.format !== 'domiro.installation/1' || installation.target !== host) throw Error('Domiro native package does not match this host');
  if (installation.distribution !== 'toolchain-candidate') {
    throw Error('this core package has no verified private C/C++ toolchain; no system compiler fallback');
  }
  return { ...verifyToolchain(root, host, installation.toolchainLockSha256), pin: installation.toolchainLockSha256 };
}

/** @param {string} root @param {string[]} argv */
function main(root, [command, ...args]) {
  if (!['build', 'smoke'].includes(command) ||
      (command === 'smoke' ? args.length !== 0 : args.length < 2)) throw Error(usage);
  if (command === 'build') {
    console.log(JSON.stringify(buildNative(root, args[0], args.slice(1))));
    return;
  }
  const tools = packageToolchain(root);
  const libraryExtension = process.platform === 'win32' ? '.dll' : '.so';
  if (command === 'smoke') {
    const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'domiro-abi-'));
    try {
      const loader = path.join(scratch, `loader${nativeTarget(host).extension}`);
      compile(root, tools, 'loader', [entry(root, 'sdk/loader.c')], loader, scratch);
      for (const mode of ['c', 'cpp']) {
        const output = path.join(scratch, `counter-${mode}${libraryExtension}`);
        compile(root, tools, mode, [entry(root, `sdk/examples/counter.${mode}`)], output, scratch);
        run(loader, [output], { cwd: scratch, env: toolEnvironment(tools.compiler, scratch) });
      }
    } finally {
      // Windows can retain a just-exited loader's image mapping briefly.
      fs.rmSync(scratch, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
    }
    return;
  }
}

function buildNative(root, dest, inputs) {
  return buildLibrary(root, dest, inputs, false);
}

function buildNativeFrame(root, absoluteOutput, absoluteSources) {
  if (!path.isAbsolute(absoluteOutput) || !Array.isArray(absoluteSources) || !absoluteSources.every(file => path.isAbsolute(file))) {
    throw Error('frame compiler requires absolute output and source paths');
  }
  return buildLibrary(root, absoluteOutput, absoluteSources, true);
}

function buildLibrary(root, dest, inputs, frame) {
  const tools = packageToolchain(root);
  if (!Array.isArray(inputs) || !inputs.length) throw Error('at least one C/C++ source is required');
  const libraryExtension = process.platform === 'win32' ? '.dll' : '.so';
  const output = path.resolve(dest);
  if (!output.endsWith(libraryExtension)) throw Error(`expected output ending in ${libraryExtension}`);
  if (fs.lstatSync(output, { throwIfNoEntry: false })) throw Error(`output already exists: ${output}`);
  const sources = inputs.map(file => {
    const absolute = path.resolve(file);
    if (!fs.lstatSync(absolute).isFile() || !['.c', '.cpp'].includes(path.extname(absolute))) throw Error(`expected a .c or .cpp file: ${absolute}`);
    return absolute;
  });
  const scratch = fs.mkdtempSync(path.join(path.dirname(output), '.domiro-native-'));
  try {
    let frameHeader;
    let sdkAbi = 1;
    if (frame) {
      const verified = fs.readFileSync(entry(root, 'sdk/include/domiro_frame_behavior.h'));
      const actual = createHash('sha256').update(verified).digest('hex');
      if (!sha.test(tools.sdkFrameSha256) || actual !== tools.sdkFrameSha256) throw Error('native frame SDK header digest mismatch');
      const declaration = /^#define DOMIRO_FRAME_ABI_VERSION UINT32_C\(([234])\)\r?$/m.exec(verified.toString('utf8'));
      if (!declaration) throw Error('native frame SDK ABI declaration is missing or unsupported');
      sdkAbi = Number(declaration[1]);
      frameHeader = path.join(scratch, 'frame-sdk');
      fs.mkdirSync(frameHeader);
      fs.writeFileSync(path.join(frameHeader, 'domiro_frame_behavior.h'), verified, { flag: 'wx' });
    }
    const result = path.join(scratch, `module${libraryExtension}`);
    // A mixed project uses each source's language, then links with the C++ recipe.
    const c = sources.filter(source => source.endsWith('.c'));
    const cpp = sources.filter(source => source.endsWith('.cpp'));
    const cObjects = c.length && cpp.length ? compile(root, tools, 'c', c, undefined, scratch, [], frameHeader) : [];
    compile(root, tools, cpp.length ? 'cpp' : 'c', cpp.length ? cpp : c, result, scratch, cObjects, frameHeader);
    fs.linkSync(result, output);
    return { output, target: host, sdkAbi, toolchainLockSha256: tools.pin };
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
  }
}

module.exports = { buildNative, buildNativeFrame, main, packageToolchain };
