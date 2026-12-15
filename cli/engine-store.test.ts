import { expect, test } from 'bun:test';
import fs from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { engineFiles, webEngineFiles } from '../packaging/engine-catalogue.cjs';
import { engineNoticeDirectory, engineNotices, selectEngineInProfile, type EngineKind, type EnginePin } from './engine-store';

const target = `${process.platform}-${process.arch}`;
const { compiler, component } = engineFiles(target);
const packer = resolve(import.meta.dir, '../scripts/pack-engine.ts');

function fixture(check: (f: { mirror: string; bin: string; profile: string;
  catalogue: { version: number; platforms: Record<string, Record<EngineKind, { files: EnginePin[] }>> } }) => void) {
  const root = fs.mkdtempSync(join(tmpdir(), 'domiro-engines-'));
  try {
    const mirror = join(root, 'mirror');
    const sources = ['js','web'].map(kind => {
      const source = join(root, kind);
      fs.mkdirSync(join(source, engineNoticeDirectory), { recursive: true });
      fs.writeFileSync(join(source, compiler), 'compiler');
      fs.writeFileSync(join(source, component), `${kind}-component`);
      fs.writeFileSync(join(source, engineNoticeDirectory, `${kind}.LICENSE`), `${kind} license`);
      fs.writeFileSync(join(source, engineNoticeDirectory, 'QuickJS.NOTICE'), 'QuickJS notice');
      if (kind === 'web') {
        fs.mkdirSync(join(source, 'locales'));
        for (const path of webEngineFiles(target)) fs.writeFileSync(join(source, path), path);
      }
      return source;
    });
    const run = Bun.spawnSync([process.execPath, '--no-env-file', packer, target, mirror, pathToFileURL(mirror).href,
      '--js', sources[0]!, '--web', sources[1]!], { cwd: root, timeout: 15_000 });
    if (run.exitCode !== 0) throw Error(run.stderr.toString());
    const bin = join(root, 'trusted-bin');
    const profile = join(root, 'profile');
    fs.mkdirSync(bin);
    fs.mkdirSync(profile);
    const content = fs.readFileSync(join(mirror, 'engines.json'), 'utf8');
    fs.writeFileSync(join(bin, 'engines.json'), content);
    check({ mirror, bin, profile, catalogue: JSON.parse(content) });
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
}

test('portable JS rejects a substituted runtime before publishing a cache entry', () => {
  fixture(({ bin, profile, catalogue }) => {
    for (const pin of catalogue.platforms[target]!.js.files) {
      const path = join(bin, 'components', pin.path);
      fs.mkdirSync(join(path, '..'), { recursive: true });
      fs.copyFileSync(fileURLToPath(pin.url), path);
      pin.url = `bundle:js/${pin.path}`;
    }
    fs.writeFileSync(join(bin, 'engines.json'), JSON.stringify(catalogue));
    const runtime = join(bin, 'components', component);
    fs.writeFileSync(runtime, 'XX-component');
    expect(() => selectEngineInProfile(bin, 'js', () => profile)).toThrow(/digest mismatch/);
    fs.writeFileSync(runtime, 'js-component');
    const valid = selectEngineInProfile(bin, 'js', () => profile);
    expect(fs.readFileSync(join(valid, component), 'utf8')).toBe('js-component');
  });
});

test('engine packs resolve to isolated authenticated trees and cached pins work offline', () => {
  fixture(({ mirror, bin, profile }) => {
    const js = selectEngineInProfile(bin, 'js', () => profile);
    const web = selectEngineInProfile(bin, 'web', () => profile);
    expect(web).not.toBe(js);
    expect(fs.readFileSync(join(js, component), 'utf8')).toBe('js-component');
    expect(fs.readFileSync(join(web, component), 'utf8')).toBe('web-component');
    expect(engineNotices(js)).toEqual(['QuickJS.NOTICE', 'js.LICENSE']);
    expect(engineNotices(web)).toEqual(['QuickJS.NOTICE', 'web.LICENSE']);
    const cef = target === 'linux-x64' ? 'libcef.so' : 'libcef.dll';
    expect(fs.existsSync(join(js,cef))).toBe(false);
    expect(fs.readFileSync(join(web,cef),'utf8')).toBe(cef);
    if (target === 'linux-x64') {
      const helper = join(web, 'domiro_surface');
      expect(fs.statSync(join(mirror,target,'web','domiro_surface')).mode & 0o7777).toBe(0o755);
      expect(fs.statSync(helper).mode & 0o7777).toBe(0o500);
      expect(fs.statSync(join(web,cef)).mode & 0o111).toBe(0);
      fs.chmodSync(helper, 0o400);
      expect(() => selectEngineInProfile(bin, 'web', () => profile)).toThrow(/execute/);
      fs.chmodSync(helper, 0o500);
    }
    expect(fs.readFileSync(join(web,'locales/zh-CN.pak'),'utf8')).toBe('locales/zh-CN.pak');
    fs.rmSync(mirror, { recursive: true });
    expect(selectEngineInProfile(bin, 'web', () => profile)).toBe(web);
    if (process.platform !== 'win32') fs.chmodSync(join(web, component), 0o600);
    fs.writeFileSync(join(web, component), 'bad-component');
    expect(() => selectEngineInProfile(bin, 'web', () => profile)).toThrow(/SHA-256 mismatch/);
    fs.writeFileSync(join(js, 'extra.dll'), 'unlisted library');
    expect(() => selectEngineInProfile(bin, 'js', () => profile)).toThrow(/unexpected file inventory/);
  });
});

test('size and SHA-256 failures never publish a partial cache entry', () => {
  fixture(({ mirror, bin, profile }) => {
    const file = join(mirror, target, 'js', component);
    fs.writeFileSync(file, 'short');
    expect(() => selectEngineInProfile(bin, 'js', () => profile)).toThrow(/size mismatch/);
    const targetDir = join(profile, '.domiro', 'engines-v1', target);
    expect(fs.readdirSync(targetDir)).toEqual([]);
    fs.writeFileSync(file, 'no-component');
    expect(() => selectEngineInProfile(bin, 'js', () => profile)).toThrow(/SHA-256 mismatch/);
    expect(fs.readdirSync(targetDir)).toEqual([]);
    fs.writeFileSync(file, 'js-component');
    expect(fs.readFileSync(join(selectEngineInProfile(bin, 'js', () => profile), component), 'utf8')).toBe('js-component');
  });
});

test('unsafe catalogue paths fail before the profile or any engine bytes are accessed', () => {
  fixture(({ bin, profile, catalogue }) => {
    const pins = catalogue.platforms[target]!.js.files;
    pins[2] = { ...pins[2]!, path: `${engineNoticeDirectory}/../../extra.dll` };
    fs.writeFileSync(join(bin, 'engines.json'), JSON.stringify(catalogue));
    expect(() => selectEngineInProfile(bin, 'js', () => profile)).toThrow(/unexpected file path/);
    expect(fs.readdirSync(profile)).toEqual([]);
  });
});

test.skipIf(target !== 'linux-x64')('Linux web excludes foreign libraries and privileged helpers and bounds total engine bytes', () => {
  fixture(({ bin, profile, catalogue }) => {
    const web = catalogue.platforms[target]!.web.files;
    const index = web.findIndex(pin => pin.path === 'libcef.so');
    const library = web[index]!;
    for (const path of ['libcef.dll','chrome-sandbox','libGLESv2.so']) {
      web[index] = { ...library, path };
      fs.writeFileSync(join(bin, 'engines.json'), JSON.stringify(catalogue));
      expect(() => selectEngineInProfile(bin, 'web', () => profile)).toThrow(/unexpected file path/);
    }
    web[index] = { ...library, size: 2 * 1024 ** 3 };
    fs.writeFileSync(join(bin, 'engines.json'), JSON.stringify(catalogue));
    expect(() => selectEngineInProfile(bin, 'web', () => profile)).toThrow(/byte limit/);
    expect(fs.readdirSync(profile)).toEqual([]);
  });
});
