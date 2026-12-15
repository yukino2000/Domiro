import { lstatSync } from 'node:fs';
import { join } from 'node:path';
import { boundedRegularFile } from './release-behavior';
import { currentUserProfile } from './trust';

export const ambientSources = ['color', 'sky'] as const;
export type AmbientEnvironment = {
  enabled: boolean;
  source: typeof ambientSources[number];
  color: [number, number, number];
  intensity: number;
};
export const ambientDefaults = {enabled: true, color: [0, 0, 0], intensity: 1} as const;
const owns = Object.hasOwn;
function closed(value: unknown, where: string, allowed: readonly string[]): Record<string, unknown> {
  if (!value || typeof value !== 'object' || Array.isArray(value)) throw Error(`${where}: expected an object`);
  for (const key of Object.keys(value)) if (!allowed.includes(key)) throw Error(`${where}: unknown field ${key}`);
  return value as Record<string, unknown>;
}

export function parseEnvironment(value: unknown, where: string): Partial<AmbientEnvironment> {
  const envelope = closed(value, where, ['ambient']);
  if (!owns(envelope, 'ambient')) return {};
  const path = `${where}.ambient`;
  const raw = closed(envelope.ambient, path, ['enabled', 'source', 'color', 'intensity']);
  const out: Partial<AmbientEnvironment> = {};
  if (owns(raw, 'enabled')) {
    if (typeof raw.enabled !== 'boolean') throw Error(`${path}.enabled: expected boolean`);
    out.enabled = raw.enabled;
  }
  if (owns(raw, 'source')) {
    if (raw.source !== 'color' && raw.source !== 'sky') throw Error(`${path}.source: expected color or sky`);
    out.source = raw.source;
  }
  if (owns(raw, 'color')) {
    if (!Array.isArray(raw.color) || raw.color.length !== 3 ||
        !raw.color.every(v => typeof v === 'number' && v >= 0 && v <= 1)) throw Error(`${path}.color: expected linear RGB in [0,1]`);
    out.color = raw.color.map(Math.fround) as AmbientEnvironment['color'];
  }
  if (owns(raw, 'intensity')) {
    if (typeof raw.intensity !== 'number' || !(raw.intensity >= 0) || !Number.isFinite(Math.fround(raw.intensity))) {
      throw Error(`${path}.intensity: expected a nonnegative finite binary32`);
    }
    out.intensity = Math.fround(raw.intensity);
  }
  return out;
}

export function readGlobalEnvironment(): Partial<AmbientEnvironment> {
  const file = join(currentUserProfile(), '.domiro', 'config.json');
  if (!lstatSync(file, {throwIfNoEntry: false})) return {};
  const raw = closed(JSON.parse(new TextDecoder('utf-8', {fatal: true}).decode(boundedRegularFile(file, 64 * 1024))), file, ['format', 'environment']);
  if (raw.format !== 'domiro.config/1') throw Error(`${file}: expected format domiro.config/1`);
  return owns(raw, 'environment') ? parseEnvironment(raw.environment, `${file}: environment`) : {};
}

export function resolveEnvironment(hasSky: boolean, where: string, ...layers: Partial<AmbientEnvironment>[]): AmbientEnvironment {
  const resolved = Object.assign({ ...ambientDefaults, color: [...ambientDefaults.color], source: hasSky ? 'sky' : 'color' } as AmbientEnvironment, ...layers);
  if (resolved.source === 'sky' && !hasSky) throw Error(`${where}.ambient.source: sky requires scene.environment.sky`);
  return resolved;
}
