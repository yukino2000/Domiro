import fs from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { digestEngineFile, engineNoticeDirectory, engineNotices, type EngineKind, type EnginePin } from '../cli/engine-store';
import { engineFiles, parseEngineCatalogue, webEngineFiles } from '../packaging/engine-catalogue.cjs';

if (import.meta.main) {
  try {
    const [target, destination, base, ...args] = process.argv.slice(2);
    const usage = 'Usage: bun scripts/pack-engine.ts <win32-x64|linux-x64> <new-output-dir> <https://base/|file:///mirror/> [--js <bin-dir>] [--web <bin-dir>]';
    if (!target || !destination || !base || !args.length || args.length % 2) throw Error(usage);
    const { compiler, component, webHost } = engineFiles(target);
    const input = new Map<EngineKind, string>();
    for (let i = 0; i < args.length; i += 2) {
      const arg = args[i];
      const kind = arg === '--js' ? 'js' : arg === '--web' ? 'web' : undefined;
      const path = args[i + 1];
      if (!kind || !path || path.startsWith('--') || input.has(kind)) throw Error(usage);
      input.set(kind, resolve(path));
    }
    const baseUrl = new URL(base);
    if ((baseUrl.protocol !== 'https:' && (baseUrl.protocol !== 'file:' || !base.startsWith('file:///') || baseUrl.host)) ||
        baseUrl.username || baseUrl.password || baseUrl.search || baseUrl.hash) {
      throw Error('expected an HTTPS base directory or an explicit local file:/// mirror URL');
    }
    if (!baseUrl.pathname.endsWith('/')) baseUrl.pathname += '/';
    const output = resolve(destination);
    if (fs.lstatSync(output, { throwIfNoEntry: false })) throw Error(`engine output already exists: ${output}`);
    const parent = dirname(output);
    fs.mkdirSync(parent, { recursive: true });
    const stage = fs.mkdtempSync(join(parent, '.pack-engine-'));
    try {
      const extensions: Partial<Record<EngineKind, { files: EnginePin[] }>> = {};
      for (const [kind, source] of input) {
        const payload = [compiler, component, ...(kind === 'web' ? webEngineFiles(target) : [])];
        if (kind === 'web') {
          const locales = join(source, 'locales');
          if (!fs.lstatSync(locales, { throwIfNoEntry: false })?.isDirectory()) {
            throw Error(`expected an engine locale directory: ${locales}`);
          }
        }
        const notices = engineNotices(source);
        if (notices.length > 256 - payload.length) throw Error(`too many ${kind} engine notice files`);
        const files: EnginePin[] = [];
        const bin = join(stage, target, kind);
        for (const path of [...payload, ...notices.map(name => `${engineNoticeDirectory}/${name}`)]) {
          const file = join(bin, path);
          fs.mkdirSync(dirname(file), { recursive: true });
          const pin = digestEngineFile(join(source, path), undefined, file);
          if (process.platform !== 'win32') fs.chmodSync(file, path === compiler || path === webHost ? 0o755 : 0o644);
          files.push({ path, url: new URL(`${target}/${kind}/${path}`, baseUrl).href, ...pin });
        }
        extensions[kind] = { files };
      }
      const catalogue = parseEngineCatalogue({ version: 1, platforms: { [target]: extensions } }, { allowFile: true });
      fs.writeFileSync(join(stage, 'engines.json'), JSON.stringify(catalogue, null, 2) + '\n', { flag: 'wx' });
      fs.renameSync(stage, output);
      console.log(join(output, 'engines.json'));
    } finally {
      fs.rmSync(stage, { recursive: true, force: true });
    }
  } catch (error) {
    console.error(`pack-engine: ${error instanceof Error ? error.message : String(error)}`);
    process.exitCode = 1;
  }
}
