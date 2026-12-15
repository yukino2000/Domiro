import { readFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { authorConfigFields, authorConfigSources, configFields, defaultRenderQuality, projectRootFields, profileBuildFields,
  msaaValues, textureFilterValues, targetFpsValues, viewTransformValues, type ConfigField } from './config-metadata';

export const isRecord = (value: unknown): value is Record<string, unknown> => value !== null && typeof value === 'object' && !Array.isArray(value);
export function listProject(root: string) {
  const projectRoot = resolve(root), source = join(projectRoot, 'domiro.project.json');
  try {
    const data: unknown = JSON.parse(readFileSync(source, 'utf8'));
    if (!isRecord(data) || data.format !== projectRootFields.format.allowed[0]) throw Error('expected domiro.project/1');
    const { format, ...groups } = data;
    if (!isRecord(groups.application) || typeof groups.application.id !== 'string' || !groups.application.id.trim()) throw Error('expected non-empty application.id');
    return { projectRoot, projectId: groups.application.id, source, groups };
  } catch (e) { throw Error(`${source}: ${e instanceof Error ? e.message : e}`); }
}

export { msaaValues, textureFilterValues, targetFpsValues, viewTransformValues } from './config-metadata';
const qualityEffectKeys = ['targetFps', 'temporalAA', 'directionalShadows', 'viewTransform'] as const;
export type RenderQuality = Readonly<{
  msaa: (typeof msaaValues)[number];
  textureFilter: (typeof textureFilterValues)[number];
  targetFps?: (typeof targetFpsValues)[number];
  temporalAA?: boolean;
  directionalShadows?: boolean;
  viewTransform?: (typeof viewTransformValues)[number];
}>;

export function hasQualityEffects(quality?: RenderQuality): boolean {
  return quality !== undefined && qualityEffectKeys.some(key => Object.hasOwn(quality, key));
}

export function needsRichRenderQuality(quality?: RenderQuality): boolean {
  return quality !== undefined && (quality.msaa !== defaultRenderQuality.msaa ||
    quality.textureFilter !== defaultRenderQuality.textureFilter ||
    quality.temporalAA === true || quality.directionalShadows === true || quality.viewTransform === 'agx');
}

// The existing effective command resolves only these scalar settings. The
// broader discovery catalog deliberately doesn't inject nested defaults.
const scalarKeys = ['camera.projection', 'camera.verticalSize',
  ...[...configFields.keys()].filter(key => key.startsWith('rendering.'))];
const rules = new Map(scalarKeys.map(key => [key, configFields.get(key)!]));

// Arrays, open user maps with unaddressable keys, and empty groups remain
// opaque values. A dotted map key must not be mistaken for a nested path.
function leaves(record:Record<string,unknown>, prefix:string, put:(key:string,value:unknown)=>void) {
  for(const [key,value] of Object.entries(record)) {
    const path=prefix?`${prefix}.${key}`:key;
    if (!key || /[.\\[\]]/.test(key)) continue;
    if(!rules.has(path) && isRecord(value) && Object.keys(value).length &&
      Object.keys(value).every(key => key.length && !/[.\\[\]]/.test(key))) leaves(value,path,put);
    else put(path,value);
  }
}
export function selectProjectProfile(profiles: unknown, profile: string | undefined, source: string) {
  if (profile === undefined) return undefined;
  if (!isRecord(profiles) || !Object.hasOwn(profiles, profile) || !isRecord(profiles[profile])) throw Error(`${source}: unknown or invalid profile ${profile}`);
  const overrides = profiles[profile];
  if (Object.hasOwn(overrides, 'profiles') || Object.hasOwn(overrides, 'format') ||
      (isRecord(overrides.application) && Object.hasOwn(overrides.application, 'id'))) {
    throw Error(`${source}: profile cannot redefine project identity or profiles`);
  }
  return overrides;
}

function resolveSettings(source: string, explicit: Record<string, unknown>,
  overrides?: Record<string, unknown>, profile?: string) {
  const result=new Map<string,{value:unknown;source:string}>();
  for (const [name, rule] of rules) result.set(name, {value: rule.default, source: 'default'});
  const setLayer=(layer:Record<string,unknown>,origin:string)=>leaves(layer,'',(path,value)=>{
    const r=rules.get(path);
    if (r && (typeof value !== r.type || (r.allowed && !r.allowed.some(allowed => allowed === value)) ||
      (r.exclusiveMinimum !== undefined && !(typeof value === 'number' && Number.isFinite(value) && value > r.exclusiveMinimum)))) {
      throw Error(`${source}: invalid ${origin} setting ${path}`);
    }
    // An override of a whole group replaces all descendants and vice versa.
    for(const old of result.keys()) if(old.startsWith(path+'.') || path.startsWith(old+'.')) result.delete(old);
    result.set(path,{value,source:origin});
  });
  // Keep whole-group replacement and provenance identical for config queries and compilation.
  setLayer(explicit,'project');
  if(overrides) setLayer(overrides,`profile:${profile}`);
  return result;
}

export function resolveRenderQuality(source: string, rendering: Record<string, unknown> | undefined,
  override: Record<string, unknown> | undefined, profile?: string): RenderQuality | undefined {
  const settings = resolveSettings(source, rendering ? { rendering } : {}, override ? { rendering: override } : undefined, profile);
  function authored<K extends keyof RenderQuality>(key: K): RenderQuality[K] | undefined {
    const setting = settings.get(`rendering.${key}`);
    return setting?.source === 'default' ? undefined : setting?.value as RenderQuality[K];
  }
  const msaa = authored('msaa'), textureFilter = authored('textureFilter');
  const targetFps = authored('targetFps'), temporalAA = authored('temporalAA');
  const directionalShadows = authored('directionalShadows'), viewTransform = authored('viewTransform');
  if (msaa === undefined && textureFilter === undefined && targetFps === undefined &&
      temporalAA === undefined && directionalShadows === undefined && viewTransform === undefined) return undefined;
  return Object.freeze({
    msaa: msaa ?? defaultRenderQuality.msaa,
    textureFilter: textureFilter ?? defaultRenderQuality.textureFilter,
    ...(targetFps === undefined ? {} : { targetFps }),
    ...(temporalAA === undefined ? {} : { temporalAA }),
    ...(directionalShadows === undefined ? {} : { directionalShadows }),
    ...(viewTransform === undefined ? {} : { viewTransform }),
  });
}

type ConfigMatch = { selector: string; field: ConfigField };

const catalogIndex = new Map<string, string[]>();
for (const selector of authorConfigFields.keys()) {
  const root = selector.split(/[.[]/, 1)[0]!;
  const keys = catalogIndex.get(root) ?? [];
  keys.push(selector);
  catalogIndex.set(root, keys);
}

function registeredField(key: string): ConfigMatch | undefined {
  if (key.length > 4096) return;
  const segments = key.replaceAll(/\[\d+\]/g, '[]').split('.');
  // Finite shapes can refer to themselves. Consume query segments before
  // following another reference, and bound the traversal even for bad input.
  const follow = (path: string[], depth: number): ConfigMatch | undefined => {
    if (depth > segments.length + 2) return;
    const full=path.join('.');
    const exact=authorConfigFields.get(full);
    if (exact) return {selector:full,field:exact};
    const candidates=catalogIndex.get(path[0]!.replace(/\[\]$/, '')) ?? [];
    for (let length=path.length;length>0;length--) {
      const prefix=path.slice(0,length);
      let match: ConfigMatch | undefined;
      let best=-1;
      for (const candidate of candidates) {
        const shape=candidate.split('.');
        if(shape.length!==length)continue;
        let score=0;
        if (!shape.every((part,index)=>{
          if(part===prefix[index]) {score++;return true;}
          return part==='*' && /^[^.*[\]\\]+$/.test(prefix[index]!);
        }) || score<=best) continue;
        match={selector:candidate,field:authorConfigFields.get(candidate)!};
        best=score;
      }
      if (!match) continue;
      if (length===path.length) return match;
      const next=match.field.constraints?.shape ?? match.field.constraints?.ref;
      // shape/ref names an author shape, not a filesystem path.
      if (typeof next==='string' && next!==match.selector && authorConfigFields.has(next)) {
        const resolved=follow([...next.split('.'),...path.slice(length)],depth+1);
        if (resolved) return resolved;
      }
    }
  };
  return follow(segments,0);
}

function fieldMetadata(field?: ConfigField) {
  return {
    access: field ? field.access ?? 'author' : 'unregistered',
    type: field?.type ?? null, description: field?.description ?? null,
    apply: field?.apply ?? null, unit: field?.unit ?? null, allowed: field?.allowed ?? null,
    exclusiveMinimum: field?.exclusiveMinimum ?? null, exclusiveMaximum: field?.exclusiveMaximum ?? null,
    platforms: field?.platforms ?? null, conditions: field?.conditions ?? [],
    constraints: field?.constraints ?? null, unsupportedValues: field?.unsupportedValues ?? [],
    ...(field?.default === undefined ? {} : { default: field.default }),
  };
}

function availability(field: ConfigField | undefined, selector?: string): 'unsupported' | 'conditional' | 'supported' | 'unknown' | 'not-applicable' {
  if (!field) return 'unknown';
  if (field.access === 'unsupported' || (field.platforms && !field.platforms.some(platform => platform === process.platform))) return 'unsupported';
  if (field.access === 'readonly') return 'not-applicable';
  return field.conditions?.length || field.constraints?.dynamic || selector?.includes('.*') ? 'conditional' : 'supported';
}

export function configSchema(key?: string) {
  const catalog = { format: 'domiro.config-schema/1', platform: process.platform,
    coverage: 'project-and-public-author-resource-grammar',
    limits: {projectIndependent:true, readsResources:false, validatesProject:false, probesCapabilities:false,
      array:'[]', map:'*', recursive:'constraints.shape or constraints.ref (catalog selectors, not files)'} };
  if (key !== undefined) {
    const match = registeredField(key);
    if (!match) throw Error(`no registered configuration metadata for ${key}`);
    const {selector, field}=match;
    const namespace=selector.split(/[.[]/,1)[0]!;
    const children=(catalogIndex.get(namespace) ?? []).filter(path=>path.startsWith(`${selector}.`) || path===`${selector}[]`);
    return { ...catalog, key, selector, ...fieldMetadata(field), availability: availability(field, selector),
      sources:authorConfigSources[namespace] ?? [], children };
  }
  const roots = Object.keys(projectRootFields);
  return { ...catalog, roots, resources: Object.keys(authorConfigSources).filter(key=>!Object.hasOwn(projectRootFields,key)&&key!=='manifest'),
    sources:authorConfigSources,
    fields: Object.fromEntries([...authorConfigFields].map(([name, field]) => [name, { ...fieldMetadata(field), availability: availability(field, name) }])) };
}

function atPath(value: unknown, path: string) {
  for (const segment of path.replaceAll(/\[(\d+)\]/g, '.$1').split('.')) {
    if (!(isRecord(value) || Array.isArray(value)) || !Object.hasOwn(value, segment)) return undefined;
    value = (value as Record<string, unknown>)[segment];
  }
  return value;
}

export function projectSettings(root: string, key?: string, profile?: string) {
  const {projectRoot,projectId,source,groups:{profiles,...explicit}} = listProject(root);
  const overrides = selectProjectProfile(profiles, profile, source);
  const result = resolveSettings(source, explicit, overrides, profile);
  if (key === undefined) return {projectRoot,projectId,settings:Object.fromEntries(result)};
  const match = registeredField(key);
  const field = match?.field;
  // A JSON array is one effective setting. Indexed describe resolves the
  // enclosing authored array as a whole and keeps its source.
  let effective = result.get(key);
  const arrayStart = key.indexOf('[');
  const array = arrayStart < 0 ? undefined : result.get(key.slice(0, arrayStart));
  if (array && !key.includes('[]')) {
    const value = atPath({ items: array.value }, `items${key.slice(arrayStart)}`);
    if (value !== undefined) effective = { value, source: array.source };
  } else if (!effective && arrayStart < 0) {
    const selected = atPath(overrides, key);
    const authored = key === 'format' ? projectRootFields.format.allowed[0] :
      key === 'profiles' ? profiles : key.startsWith('profiles.') ? atPath(profiles, key.slice('profiles.'.length)) : atPath(explicit, key);
    if (selected !== undefined) effective = { value: selected, source: `profile:${profile}` };
    // Do not resurface a base value hidden by an explicit whole-group replacement.
    else if (authored !== undefined) {
      let ancestor = key.lastIndexOf('.');
      while (ancestor > 0 && !result.has(key.slice(0, ancestor))) ancestor = key.lastIndexOf('.', ancestor - 1);
      if (ancestor <= 0) effective = { value: authored, source: 'project' };
    }
  }
  if (!field && !effective) throw Error(`${source}: unknown setting ${key}`);
  const metadata = fieldMetadata(field);
  let available = availability(field, match?.selector);
  let applicable = true;
  let reason: string | undefined;
  if (field?.access === 'unsupported') {
    reason = field.description;
  } else if (available === 'unsupported') {
    reason = `not supported on ${process.platform}`;
  } else if (effective && typeof effective.value === 'string' && field?.unsupportedValues?.includes(effective.value)) {
    available = 'unsupported';
    reason = 'this authored value has been removed';
  } else if (effective?.source.startsWith('profile:') && !profileBuildFields.some(group => key === group || key.startsWith(`${group}.`))) {
    available = 'unsupported';
    reason = 'the selected profile value is visible here but the app compiler accepts only rendering overrides';
  } else if (field && !Object.hasOwn(projectRootFields,key.split(/[.[]/,1)[0]!)) {
    applicable = false;
    reason = 'resource grammar only; use config schema (describe does not open sidecar files)';
  } else if (key === 'camera' || key.startsWith('camera.')) {
    const projected = result.get('camera.projection')?.value ?? configFields.get('camera.projection')?.default;
    if (Object.hasOwn(explicit, 'cameras') || Object.hasOwn(explicit, 'viewports')) {
      applicable = false;
      reason = 'named cameras/viewports replace the legacy camera';
    } else if ((key === 'camera.fovYDegrees' && projected !== 'perspective') ||
      ((key === 'camera.verticalSize' || key === 'camera.orthoHeight') && projected !== 'orthographic')) {
      applicable = false;
      reason = 'not applicable to the selected projection';
    }
    if (applicable && (key === 'camera.verticalSize' || key === 'camera.orthoHeight')) {
      const alias = result.get(key === 'camera.verticalSize' ? 'camera.orthoHeight' : 'camera.verticalSize');
      if (alias && alias.source !== 'default' && (!effective || effective.source === 'default')) {
        effective = alias;
        reason = 'value resolved from the equivalent legacy camera height field';
      }
    }
  }
  if (arrayStart >= 0 && !effective && field?.access !== 'readonly') {
    const lastIndex = [...key.matchAll(/\[\d+\]/g)].at(-1);
    if (key.includes('[]') || !array || !lastIndex ||
      atPath({ items: array.value }, `items${key.slice(arrayStart, lastIndex.index + lastIndex[0].length)}`) === undefined) {
      applicable = false;
      reason ??= 'no selected array element; use config schema to discover the field';
    }
  }
  const extent = /^(display\.surfaces\[\d+\]\.extent)\.(width|height)$/.exec(key);
  if (extent && atPath(explicit, `${extent[1]}.mode`) === 'monitor') {
    applicable = false;
    reason = 'fixed width and height do not apply to monitor extents';
  }
  const panelIndex = /^ui\.panels\[(\d+)\]\.transform(?:\.|Mode$)/.exec(key)?.[1];
  if (panelIndex !== undefined && applicable && available !== 'unsupported') {
    const panel = atPath(explicit, `ui.panels[${panelIndex}]`);
    const primary = atPath(explicit, 'display.surfaces[0]');
    const regular = isRecord(primary) && primary.layer === 'regular' && primary.transparent !== true &&
      atPath(panel, 'inSurface.surface') === primary.id && typeof primary.id === 'string';
    const travel = atPath(panel, 'transform.space') === 'travel';
    const full = key.endsWith('.scale') || key.endsWith('.rotation') || (key.endsWith('Mode') && effective?.value === 'snapshot') ||
      (key.endsWith('.position') && travel);
    if ((regular && full) || (process.platform === 'linux' && !regular)) {
      available = 'unsupported';
      reason = 'this surface/platform combination does not support the requested panel transform; regular inSurface supports live relative position only';
    }
  }
  if (field?.access === 'readonly') effective = undefined;
  if (!applicable && available !== 'unsupported') available = 'not-applicable';
  const useDefault = available !== 'unsupported' && applicable && field?.access !== 'readonly';
  if (effective?.source === 'default' && !useDefault) effective = undefined;
  if (!effective && useDefault && field?.default !== undefined) effective = { value: field.default, source: 'default' };
  const state = field?.access === 'readonly' ? 'generated' : effective?.source === 'default' ? 'default' : effective ? 'authored' : 'unset';
  return { projectRoot, projectId, key, ...(match ? {selector:match.selector} : {}), ...metadata,
    type: metadata.type ?? (Array.isArray(effective?.value) ? 'array' : effective?.value === null ? 'null' : typeof effective?.value),
    state, availability: available, reason: reason ?? null, source: effective?.source ?? state,
    ...(effective ? { value: effective.value } : {}),
  };
}
