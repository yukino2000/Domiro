import { expect, test } from 'bun:test';
import { createHash } from 'node:crypto';
import { existsSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { compileScenePackage, sceneTriangles, validatePlayerCapabilities } from './app-pack';
import { initProject } from './init';
import { compilePreview } from './preview-store';
import { prepareSourcePreview } from './preview-trust';
import { listProject, projectSettings } from './settings';

function fixture(work: (source: string, cache: string, configure: (fields: object) => void) => void) {
  const dir = mkdtempSync(join(tmpdir(), 'domiro-render-quality-'));
  try {
    const source = join(dir, 'source');
    const { source: marker } = initProject(source);
    const base = JSON.parse(readFileSync(marker, 'utf8'));
    work(source, join(dir, 'cache'), fields => writeFileSync(marker, JSON.stringify({ ...base, ...fields })));
  } finally {
    rmSync(dir, { force: true, recursive: true });
  }
}

const capable = { format: 'domiro.player-check/1', renderScene: 1, renderQuality: 1 };

test('quality settings expose typed ranges and selected profile provenance without writing defaults', () => {
  fixture((source, _cache, configure) => {
    expect(listProject(source).groups).not.toHaveProperty('rendering');
    expect(projectSettings(source, 'rendering.msaa')).toMatchObject({ value: 1, source: 'default', allowed: [1, 2, 4, 8], type: 'number' });
    configure({ rendering: { msaa: 4 }, profiles: { smooth: { rendering: { textureFilter: 'linear-mipmap' } } } });
    expect(projectSettings(source, 'rendering.msaa', 'smooth')).toMatchObject({ value: 4, source: 'project' });
    expect(projectSettings(source, 'rendering.textureFilter', 'smooth')).toMatchObject({
      value: 'linear-mipmap', source: 'profile:smooth', allowed: ['nearest', 'linear', 'linear-mipmap'], apply: 'rebuild',
    });
    expect(listProject(source).groups.rendering).toEqual({ msaa: 4 });
  });
});

test('effects expose effective defaults and a selected profile can switch off the GPU path', () => {
  fixture((source, _cache, configure) => {
    expect(projectSettings(source)).toMatchObject({
      settings: {
        'rendering.targetFps': { value: 60, source: 'default' },
        'rendering.temporalAA': { value: false, source: 'default' },
        'rendering.directionalShadows': { value: false, source: 'default' },
        'rendering.viewTransform': { value: 'standard', source: 'default' },
      },
    });
    configure({
      rendering: { targetFps: 120, temporalAA: true, viewTransform: 'standard' },
      profiles: { quiet: { rendering: { temporalAA: false, directionalShadows: false } } },
    });
    expect(projectSettings(source, 'rendering.targetFps', 'quiet')).toMatchObject({
      value: 120, source: 'project', type: 'number', allowed: [30, 60, 120], apply: 'rebuild',
    });
    expect(projectSettings(source, 'rendering.temporalAA', 'quiet')).toMatchObject({
      value: false, source: 'profile:quiet', type: 'boolean', allowed: [false, true],
    });
    expect(projectSettings(source, 'rendering.viewTransform', 'quiet')).toMatchObject({
      value: 'standard', source: 'project', type: 'string', allowed: ['standard', 'agx'],
    });
    const base = compileScenePackage(source);
    expect(base.manifest.renderScene).toBe('scene.render');
    expect(base.manifest.renderQuality).not.toHaveProperty('directionalShadows');
    const quiet = compileScenePackage(source, { profile: 'quiet' });
    expect(quiet.manifest.renderQuality).toEqual({
      msaa: 1, textureFilter: 'nearest', targetFps: 120, temporalAA: false,
      directionalShadows: false, viewTransform: 'standard',
    });
    expect(quiet.manifest).not.toHaveProperty('renderScene');
    expect(quiet.manifest.revision).not.toBe(base.manifest.revision);
  });
});

test('invalid quality cannot escape source validation or be repaired by a profile', () => {
  fixture((source, _cache, configure) => {
    for (const [key, value, valid] of [
      ['msaa', '4', 4], ['msaa', 3, 4], ['msaa', 2.5, 4], ['msaa', { value: 4 }, 4],
      ['textureFilter', 'mipmap', 'linear'], ['textureFilter', null, 'linear'],
      ['targetFps', '60', 60], ['targetFps', 30.5, 30], ['targetFps', 144, 120],
      ['temporalAA', 1, true], ['directionalShadows', 'true', true], ['viewTransform', 'AgX', 'agx'],
    ] as const) {
      const diagnostic = `invalid project setting rendering.${key}`;
      configure({ rendering: { [key]: value }, profiles: { smooth: { rendering: { [key]: valid } } } });
      expect(() => projectSettings(source, undefined, 'smooth')).toThrow(diagnostic);
      expect(() => compileScenePackage(source, { profile: 'smooth' })).toThrow(diagnostic);
      configure({ rendering: { [key]: valid }, profiles: { bad: { rendering: { [key]: value } } } });
      const profileDiagnostic = `invalid profile:bad setting rendering.${key}`;
      expect(() => projectSettings(source, undefined, 'bad')).toThrow(profileDiagnostic);
      expect(() => compileScenePackage(source, { profile: 'bad' })).toThrow(profileDiagnostic);
    }
    expect(() => compileScenePackage(source, { profile: 'missing' })).toThrow('unknown or invalid profile missing');
  });
});

test('absent quality preserves legacy revision; explicit defaults stay flat; forced GPU retains auto framing', () => {
  fixture((source, _cache, configure) => {
    const path = join(source, 'scenes', 'desk.scene.json');
    const scene = JSON.parse(readFileSync(path, 'utf8'));
    scene.instances[0].transform = { translation: [10, -20, 30], scale: [3, 1, 1] };
    writeFileSync(path, JSON.stringify(scene));
    const legacy = compileScenePackage(source);
    expect(legacy.manifest).not.toHaveProperty('renderQuality');
    expect(legacy.manifest).not.toHaveProperty('renderScene');
    expect(legacy.files.get('scene.tri')).toBe(sceneTriangles(source));
    configure({ rendering: { style: 'toon' } });
    expect(compileScenePackage(source).manifest.revision).toBe(legacy.manifest.revision);
    configure({ rendering: { msaa: 1 } });
    const flat = compileScenePackage(source);
    expect(flat.manifest.renderQuality).toEqual({ msaa: 1, textureFilter: 'nearest' });
    expect(flat.manifest).not.toHaveProperty('renderScene');
    expect(flat.manifest.revision).not.toBe(legacy.manifest.revision);
    expect(() => sceneTriangles(source)).toThrow('triangle stream alone omits authored render state');
    configure({ rendering: { msaa: 4 } });
    const gpu = compileScenePackage(source);
    expect(gpu.manifest.renderQuality).toEqual({ msaa: 4, textureFilter: 'nearest' });
    expect(gpu.manifest.renderScene).toBe('scene.render');
    const camera = String(gpu.files.get('scene.render')).split('\n')[1].split(' ');
    expect(camera.slice(0, 2)).toEqual(['camera', 'ortho']);
    const values = camera.slice(2).map(Number);
    expect(values.slice(3, 5)).toEqual([10, -20]);
    expect(values[9]).toBeCloseTo(4.08 / 0.9, 5);
    expect(gpu.files.get('scene.tri')).toBe(legacy.files.get('scene.tri')!);
  });
});

test('unconfigured and legacy-quality projects emit identical package bytes to the pre-effects CLI', () => {
  fixture((source, _cache, configure) => {
    for (const [rendering, manifestSha, renderSha] of [
      [undefined, 'd3f6581537a53d72fb8092f9c4094906ef87fb2d9161174f20d76325f2b422e1'],
      [{ msaa: 1, textureFilter: 'nearest' }, 'da2d691b560767e49f2c8757fc7e85449f364fff3c28e6f9e445258956f09112'],
      [{ msaa: 4, textureFilter: 'linear-mipmap' }, 'dfd88e5b0e7fb51a2b7c301f8822ce82ba1e72d56172663d4f927cc6aed6ea31',
        'c4ca6c237eb7b45813960bceac2d7104dfdc8e4f3c179f76b31acc334dd4a30d'],
    ] as const) {
      configure({ application: { id: 'domiro.fixture', entryScene: 'scenes/desk.scene.json' }, rendering });
      const { files, manifest } = compileScenePackage(source);
      const hashes = Object.fromEntries([...files].map(([path, bytes]) => [path, createHash('sha256').update(bytes).digest('hex')]));
      expect(hashes).toEqual({
        'scene.tri': '2939836acd93550feb3c983697e3ee7188dac14c50ee0c25b540983a1af90eb0',
        ...(renderSha ? { 'scene.render': renderSha } : {}),
        'app.manifest.json': manifestSha,
      });
      validatePlayerCapabilities(JSON.stringify(capable), manifest, 'legacy player');
    }
  });
});

test('every authored quality effect requires an attestation, but only active GPU effects force a rich scene', () => {
  fixture((source, _cache, configure) => {
    for (const [key, value, isRich] of [
      ['targetFps', 30, false], ['targetFps', 60, false], ['targetFps', 120, false],
      ['temporalAA', false, false], ['directionalShadows', false, false], ['viewTransform', 'standard', false],
      ['temporalAA', true, true], ['directionalShadows', true, true], ['viewTransform', 'agx', true],
    ] as const) {
      configure({ rendering: { [key]: value } });
      const { manifest, files } = compileScenePackage(source);
      expect(files.has('scene.render')).toBe(isRich);
      expect(manifest.renderQuality).toEqual({ msaa: 1, textureFilter: 'nearest', [key]: value });
      expect(() => validatePlayerCapabilities(JSON.stringify(capable), manifest, 'legacy player')).toThrow(/packaged render quality effects/);
      validatePlayerCapabilities(JSON.stringify({ ...capable, qualityEffects: 1 }), manifest, 'new player');
    }
  });
});

test('managed preview requires versioned quality attestation without replacing a valid revision', () => {
  fixture((source, cache, configure) => {
    const first = compilePreview(source, cache);
    const current = () => JSON.parse(readFileSync(first.manifest, 'utf8')).revision;
    configure({ profiles: { smoothed: { rendering: { textureFilter: 'linear' } } } });
    const { package: candidate } = prepareSourcePreview(source, cache, undefined, 'smoothed');
    expect(candidate.manifest.renderQuality).toEqual({ msaa: 1, textureFilter: 'linear' });
    for (const response of [{ ...capable, renderQuality: undefined }, { ...capable, renderQuality: true }, { ...capable, format: 'unknown' }]) {
      const validate = (path: string, manifest: typeof candidate.manifest) =>
        validatePlayerCapabilities(JSON.stringify(response), manifest, path);
      expect(() => compilePreview(source, cache, validate, candidate)).toThrow(/does not validate/);
      expect(current()).toBe(first.revision);
      expect(readdirSync(join(cache, 'revisions'))).toEqual([first.revision]);
      expect(existsSync(join(cache, 'revisions', candidate.manifest.revision))).toBe(false);
    }
    const accept = (path: string, manifest: typeof candidate.manifest) =>
      validatePlayerCapabilities(JSON.stringify(capable), manifest, path);
    const published = compilePreview(source, cache, accept, candidate);
    expect(current()).toBe(candidate.manifest.revision);
    expect(JSON.parse(readFileSync(join(published.directory, 'app.manifest.json'), 'utf8')).renderQuality).toEqual({ msaa: 1, textureFilter: 'linear' });
  });
});

test('managed preview publishes an effects profile only after numeric qualityEffects attestation', () => {
  fixture((source, cache, configure) => {
    configure({ rendering: { msaa: 1 }, profiles: { paced: { rendering: { targetFps: 30 } } } });
    const first = compilePreview(source, cache);
    const { package: candidate } = prepareSourcePreview(source, cache, undefined, 'paced');
    const publish = (qualityEffects: unknown) => compilePreview(source, cache, (path, manifest) =>
      validatePlayerCapabilities(JSON.stringify({ ...capable, qualityEffects }), manifest, path), candidate);
    for (const invalid of [undefined, true, '1', 2]) {
      expect(() => publish(invalid)).toThrow(/packaged render quality effects/);
      expect(JSON.parse(readFileSync(first.manifest, 'utf8')).revision).toBe(first.revision);
      expect(readdirSync(join(cache, 'revisions'))).toEqual([first.revision]);
    }
    const updated = publish(1);
    expect(updated.revision).not.toBe(first.revision);
    expect(JSON.parse(readFileSync(updated.manifest, 'utf8')).revision).toBe(updated.revision);
    expect(JSON.parse(readFileSync(join(updated.directory, 'app.manifest.json'), 'utf8')).renderQuality)
      .toEqual({ msaa: 1, textureFilter: 'nearest', targetFps: 30 });
  });
});
