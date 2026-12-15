// SPDX-License-Identifier: MIT
import compute from '../runtime/shaders/godot_particles.comp.glsl' with {type: 'text'};
import modelCollision from '../runtime/shaders/particle_model_collision.glsl' with {type: 'text'};
import { applyShaderUniformOverrides, shaderFloat, wireShaderNumber, type CompiledShader, type ShaderModeWrapper } from './render-shader';

type Triple = [number, number, number];
type Quaternion = [number, number, number, number];
type ParticleFieldBounds = {shape: 'sphere' | 'box'; position: Triple; rotation: Quaternion; halfExtents: Triple};
type ParticleModelCollider = {shape: 'model'; instance: string; deformed: boolean};
export const maxParticleCollisionModels = 16;
export const maxParticleCollisionTriangles = 16384;
type ParticleAttractor = ParticleFieldBounds & {strength: number; attenuation: number; directionality: number};
export type ParticleDraw = {image?: string; model?: string; mesh?: string};
export type ParticleSource = {instance: string; mesh: string; joint: string};
export type ParticleEmitter = {
  id: string; shader: CompiledShader; amount: number; lifetimeTicks: number;
  position: Triple; size: number; seed: number; emitting: boolean; oneShot: boolean;
  collisionRadius: number; colliders: (ParticleFieldBounds | ParticleModelCollider)[]; attractors: ParticleAttractor[];
  rotation: Quaternion; scale: Triple; amountRatio: number; interpolateToEnd: number;
  draw?: ParticleDraw;
  trail?: {ticks: number; width: number; material?: string};
  subEmitter?: string;
  source?: ParticleSource;
};
type Resource = {path: string; content: Uint8Array};
const fields = {id:true, shader:true, amount:true, lifetime:true, position:true, size:true,
  seed:true, emitting:true, oneShot:true, uniforms:true, collisionRadius:true, colliders:true, attractors:true, subEmitter:true,
  rotation:true, scale:true, amountRatio:true, interpolateToEnd:true, draw:true, trail:true, source:true} as const;
const colliderFields = {shape:true, position:true, rotation:true, scale:true, radius:true, halfExtents:true} as const;
const attractorFields = {...colliderFields, strength:true, attenuation:true, directionality:true} as const;

function triple(value: unknown, where: string, min: number, max: number): Triple {
  if (!Array.isArray(value) || value.length !== 3) throw Error(`${where}: expected an XYZ tuple`);
  return value.map((v, axis) => {
    const n = shaderFloat(v, `${where}[${axis}]`);
    if (n < min || n > max) throw Error(`${where}[${axis}]: expected a number in [${min}, ${max}]`);
    return n;
  }) as Triple;
}

function readFieldBounds(c: Record<string, unknown>, at: string, kind: 'collider' | 'attractor'): ParticleFieldBounds {
  if (c.shape !== 'sphere' && c.shape !== 'box') throw Error(`${at}.shape: only sphere and box particle ${kind}s are supported`);
  const position = triple(c.position === undefined ? [0,0,0] : c.position, `${at}.position`, -65536, 65536);
  const scale = triple(c.scale === undefined ? [1,1,1] : c.scale, `${at}.scale`, Math.fround(0.001), 100);
  const q = c.rotation === undefined ? [0,0,0,1] : c.rotation;
  if (!Array.isArray(q) || q.length !== 4) throw Error(`${at}.rotation: expected a nonzero XYZW quaternion`);
  const values = q.map((component, axis) => shaderFloat(component, `${at}.rotation[${axis}]`));
  const norm = Math.hypot(...values);
  if (!(norm > 0)) throw Error(`${at}.rotation: expected a nonzero XYZW quaternion`);
  const rotation = values.map(component => Math.fround(component / norm)) as Quaternion;
  let halfExtents: Triple;
  if (c.shape === 'sphere') {
    if (Object.hasOwn(c,'halfExtents')) throw Error(`${at}.halfExtents: sphere ${kind}s use radius`);
    const radius = shaderFloat(c.radius, `${at}.radius`);
    if (radius < Math.fround(0.001) || radius > 100) throw Error(`${at}.radius: expected world units in [0.001, 100]`);
    const scaled = Math.fround(radius * ((scale[0]+scale[1]+scale[2]) / 3));
    halfExtents = [scaled,scaled,scaled];
  } else {
    if (Object.hasOwn(c,'radius')) throw Error(`${at}.radius: box ${kind}s use halfExtents`);
    halfExtents = triple(c.halfExtents, `${at}.halfExtents`, Math.fround(0.001), 100);
    for (let i=0; i<3; ++i) halfExtents[i] = Math.fround(halfExtents[i]! * scale[i]!);
  }
  return {shape:c.shape,position,rotation,halfExtents};
}

function inspectFields(value: unknown, where: string, kind: 'collider'): (ParticleFieldBounds | ParticleModelCollider)[];
function inspectFields(value: unknown, where: string, kind: 'attractor'): ParticleAttractor[];
function inspectFields(value: unknown, where: string, kind: 'collider' | 'attractor'): (ParticleFieldBounds | ParticleModelCollider)[] {
  if (value === undefined) return [];
  if (!Array.isArray(value) || value.length > 32) throw Error(`${where}: expected up to 32 particle ${kind}s`);
  const selected = new Set<string>();
  return value.map((raw, index) => {
    const at = `${where}[${index}]`;
    if (!raw || typeof raw !== 'object' || Array.isArray(raw)) throw Error(`${at}: expected a particle ${kind} object`);
    const row = raw as Record<string, unknown>;
    if (kind === 'collider' && row.shape === 'model') {
      for (const key of Object.keys(row)) if (!['shape','instance','deformed'].includes(key))
        throw Error(`${at}.${key}: unsupported model collider field`);
      const {instance, deformed = false} = row;
      if (typeof instance !== 'string' || !/^[A-Za-z0-9._:-]{1,96}$/.test(instance) || selected.has(instance))
        throw Error(`${at}.instance: expected a unique scene instance identifier`);
      if (typeof deformed !== 'boolean') throw Error(`${at}.deformed: expected a boolean`);
      selected.add(instance);
      return {shape: 'model', instance, deformed};
    }
    const allowed = kind === 'collider' ? colliderFields : attractorFields;
    for (const key of Object.keys(row)) if (!Object.hasOwn(allowed, key)) throw Error(`${at}.${key}: unsupported ${kind} field`);
    const bounds = readFieldBounds(row,at,kind);
    if (kind === 'collider') return bounds;
    const parameter = (key: string, defaultValue: number, min: number, max: number) => {
      const v = shaderFloat(row[key] === undefined ? defaultValue : row[key],`${at}.${key}`);
      if (v < min || v > max) throw Error(`${at}.${key}: expected a number in [${min}, ${max}]`);
      return v;
    };
    const attractor: ParticleAttractor = {...bounds, strength:parameter('strength',1,-128,128),
      attenuation:parameter('attenuation',1,0,8), directionality:parameter('directionality',0,0,1)};
    return attractor;
  });
}

function inspectDraw(value: unknown, at: string): ParticleDraw | undefined {
  if (value === undefined) return;
  if (!value || typeof value !== 'object' || Array.isArray(value)) throw Error(`${at}: expected a draw object`);
  const entries = Object.entries(value);
  const [kind,path] = entries[0] ?? [];
  if (entries.length !== 1 || (kind !== 'image' && kind !== 'model' && kind !== 'mesh') || typeof path !== 'string' || !path)
    throw Error(`${at}: expected exactly one image, model, or mesh path`);
  return {[kind]:path};
}

function inspectTrail(value: unknown, at: string): ParticleEmitter['trail'] {
  if (value === undefined) return;
  if (!value || typeof value !== 'object' || Array.isArray(value)) throw Error(`${at}: expected a trail object`);
  const {length,width,material} = value as Record<string,unknown>;
  if (Object.keys(value).some(k => k !== 'length' && k !== 'width' && k !== 'material')) throw Error(`${at}: unsupported trail field`);
  if (material !== undefined && (typeof material !== 'string' || !material))
    throw Error(`${at}.material: expected a project-local material file`);
  const seconds = shaderFloat(length, `${at}.length`);
  if (seconds < Math.fround(2/60) || seconds > Math.fround(64/60))
    throw Error(`${at}.length: expected seconds in [2/60, 64/60]`);
  const w = shaderFloat(width, `${at}.width`);
  if (w < Math.fround(.001) || w > 100) throw Error(`${at}.width: expected world units in [0.001, 100]`);
  return {ticks:Math.round(seconds*60),width:w,...(typeof material === 'string' ? {material} : {})};
}

function boundedInteger(value: unknown, min: number, max: number, where: string): number {
  if (typeof value !== 'number' || !Number.isInteger(value) || value < min || value > max)
    throw Error(`${where}: expected an integer in [${min}, ${max}]`);
  return value;
}

function inspectSource(value: unknown, at: string): ParticleSource | undefined {
  if (value === undefined) return;
  if (!value || typeof value !== 'object' || Array.isArray(value)) throw Error(`${at}: expected {instance,mesh,joint}`);
  const row = value as Record<string, unknown>;
  if (Object.keys(row).length !== 3) throw Error(`${at}: expected exactly instance, mesh and joint`);
  const field = (key: keyof ParticleSource, max: number) => {
    const v = row[key];
    if (typeof v !== 'string' || !v.length || Buffer.byteLength(v) > max || /[\u0000-\u001f\u007f]/u.test(v))
      throw Error(`${at}.${key}: invalid attachment selector`);
    return v;
  };
  return {instance:field('instance',256),mesh:field('mesh',1024),joint:field('joint',256)};
}

export function inspectParticles(value: unknown, resolveShader: (path: unknown, where: string) => CompiledShader, where: string): ParticleEmitter[] {
  if (value === undefined) return [];
  if (!Array.isArray(value) || value.length > 8) throw Error(`${where}: expected an array of at most eight particle emitters`);
  const seen = new Set<string>();
  const emitters = value.map((raw, index): ParticleEmitter => {
    const at = `${where}[${index}]`;
    if (!raw || typeof raw !== 'object' || Array.isArray(raw)) throw Error(`${at}: expected a particle emitter object`);
    const row = raw as Record<string, unknown>;
    for (const key of Object.keys(row)) if (!Object.hasOwn(fields, key)) throw Error(`${at}.${key}: unsupported particle emitter field`);
    const {id} = row;
    if (typeof id !== 'string' || !/^[A-Za-z0-9._:-]{1,96}$/.test(id) || seen.has(id))
      throw Error(`${at}.id: expected a unique particle emitter identifier`);
    seen.add(id);
    const amount = boundedInteger(row.amount, 1, 512, `${at}.amount`);
    const seconds = row.lifetime;
    if (typeof seconds !== 'number' || !Number.isFinite(seconds) || seconds < 1/60 || seconds > 60)
      throw Error(`${at}.lifetime: expected seconds in [1/60, 60]`);
    const lifetimeTicks = Math.round(seconds * 60);
    const seed = boundedInteger(row.seed === undefined ? 1 : row.seed, 0, 0xffffffff, `${at}.seed`);
    const size = shaderFloat(row.size === undefined ? 0.1 : row.size, `${at}.size`);
    if (size < Math.fround(0.001) || size > 100) throw Error(`${at}.size: expected world units in [0.001, 100]`);
    const position = triple(row.position === undefined ? [0,0,0] : row.position, `${at}.position`, -65536, 65536);
    const rawRotation = row.rotation === undefined ? [0,0,0,1] : row.rotation;
    if (!Array.isArray(rawRotation) || rawRotation.length !== 4) throw Error(`${at}.rotation: expected a nonzero XYZW quaternion`);
    const q = rawRotation.map((v,i)=>shaderFloat(v,`${at}.rotation[${i}]`));
    const norm = Math.hypot(...q);
    if (!(norm > 0)) throw Error(`${at}.rotation: expected a nonzero XYZW quaternion`);
    const rotation = q.map(v=>Math.fround(v/norm)) as Quaternion;
    const scale = triple(row.scale === undefined ? [1,1,1] : row.scale,`${at}.scale`,Math.fround(.001),100);
    const ratio = (name: 'amountRatio' | 'interpolateToEnd', defaultValue: number) => {
      const v = shaderFloat(row[name] === undefined ? defaultValue : row[name],`${at}.${name}`);
      if (v < 0 || v > 1) throw Error(`${at}.${name}: expected a value in [0, 1]`);
      return v;
    };
    const amountRatio = ratio('amountRatio',1), interpolateToEnd = ratio('interpolateToEnd',0);
    const draw = inspectDraw(row.draw,`${at}.draw`);
    const trail = inspectTrail(row.trail,`${at}.trail`);
    const collisionRadius = shaderFloat(row.collisionRadius === undefined ? 0.01 : row.collisionRadius, `${at}.collisionRadius`);
    if (collisionRadius < 0 || collisionRadius > 128) throw Error(`${at}.collisionRadius: expected world units in [0, 128]`);
    const colliders = inspectFields(row.colliders, `${at}.colliders`, 'collider');
    const attractors = inspectFields(row.attractors, `${at}.attractors`, 'attractor');
    const emitting = row.emitting === undefined ? true : row.emitting;
    const oneShot = row.oneShot === undefined ? false : row.oneShot;
    if (typeof emitting !== 'boolean' || typeof oneShot !== 'boolean')
      throw Error(`${at}: emitting and oneShot must be booleans`);
    const {subEmitter} = row;
    if (subEmitter !== undefined && (typeof subEmitter !== 'string' || !/^[A-Za-z0-9._:-]{1,96}$/.test(subEmitter)))
      throw Error(`${at}.subEmitter: expected a particle emitter identifier`);
    if (typeof row.shader !== 'string') throw Error(`${at}.shader: expected a project-local .gdshader or .shader path`);
    const shader = resolveShader(row.shader, `${at}.shader`);
    if (shader.mode !== 'particles') throw Error(`${at}.shader: expected shader_type particles`);
    applyShaderUniformOverrides(shader, row.uniforms, `${at}.uniforms`);
    return {id, shader, amount, lifetimeTicks, position, size, seed, emitting, oneShot, collisionRadius, colliders, attractors,
      subEmitter, rotation, scale, amountRatio, interpolateToEnd, draw, trail, source:inspectSource(row.source,`${at}.source`)};
  });
  const byId = new Map(emitters.map(p => [p.id,p]));
  for (const p of emitters) {
    const path = new Set<string>();
    for (let current = p; current.subEmitter !== undefined;) {
      if (path.has(current.id)) throw Error(`${where}: particle subEmitter cycle at ${current.id}`);
      path.add(current.id);
      const child = byId.get(current.subEmitter);
      if (!child) throw Error(`${where}: unknown particle subEmitter ${current.subEmitter}`);
      if (child.emitting) throw Error(`${where}: particle subEmitter ${child.id} requires emitting:false`);
      current = child;
    }
  }
  return emitters;
}

export function packParticles(emitters: readonly ParticleEmitter[], packShader: (shader: CompiledShader) => Resource): {rows: string[]; resources: Resource[]} {
  const resources = emitters.map(p => packShader(p.shader));
  const field = (c: ParticleFieldBounds) => [c.shape, ...[...c.position,...c.rotation,...c.halfExtents].map(wireShaderNumber)];
  const rows = emitters.flatMap((p, index) => [[
    'particles', p.id, resources[index]!.path, p.amount, p.lifetimeTicks, p.seed,
    12 + Number(p.emitting) + 2 * Number(p.oneShot), wireShaderNumber(p.size), ...p.position.map(wireShaderNumber),
    p.shader.uniforms.length, ...p.shader.uniforms.flatMap(u => u.value.map(wireShaderNumber)),
  ].join(' '),
    `particle_collision ${p.id} ${wireShaderNumber(p.collisionRadius)}`,
    `particle_emitter_params ${p.id} ${[...p.rotation,...p.scale,p.amountRatio,p.interpolateToEnd].map(wireShaderNumber).join(' ')}`,
    ...(p.source ? [`particle_source ${p.id} ${[p.source.instance,p.source.mesh,p.source.joint].map(v=>Buffer.from(v).toString('hex')).join(' ')}`] : []),
    ...(p.trail ? [`particle_trail ${p.id} ${p.trail.ticks} ${wireShaderNumber(p.trail.width)}`] : []),
    ...p.colliders.map(c => c.shape === 'model'
      ? `particle_model_collider ${p.id} ${c.instance} ${Number(c.deformed)}`
      : ['particle_collider', p.id, ...field(c)].join(' ')),
    ...p.attractors.map(a => ['particle_attractor', p.id, ...field(a),
      ...[a.strength,a.attenuation,a.directionality].map(wireShaderNumber)].join(' '))]);
  for (const p of emitters) if (p.subEmitter !== undefined) rows.push(`particle_subemitter ${p.id} ${p.subEmitter}`);
  return {rows, resources};
}

export const particleWrapper: ShaderModeWrapper = {
  stages: ['start', 'process'], globals: ['compute'],
  resource(codegen, where) {
    const {disableVelocity, collisionUseScale} = codegen.flags;
    if (typeof disableVelocity !== 'boolean' || typeof collisionUseScale !== 'boolean')
      throw Error(`${where}: particles requires a collision-capable Domiro shader compiler`);
    if (codegen.flags.supportsSubemitters !== true)
      throw Error(`${where}: particles requires a subemitter-capable Domiro shader compiler`);
    if (codegen.flags.supportsAttractors !== true)
      throw Error(`${where}: particles requires an attractor-capable Domiro shader compiler`);
    if (codegen.flags.supportsParticleMetadata !== true)
      throw Error(`${where}: particles requires a metadata-capable Domiro shader compiler`);
    if (codegen.flags.supportsParticleSource !== true)
      throw Error(`${where}: particles requires a moving-emitter-capable Domiro shader compiler`);
    if (codegen.flags.usesDiscard === true || codegen.textures.length)
      throw Error(`${where}: particles do not support discard or texture uniforms`);
    const tokens: Record<string, string> = {
      DEFINES: [disableVelocity ? '#define DOMIRO_DISABLE_VELOCITY' : '',
        collisionUseScale ? '#define DOMIRO_COLLISION_USE_SCALE' : ''].join('\n'),
      GLOBALS: codegen.globals.compute ?? '', START: codegen.stages.start ?? '', PROCESS: codegen.stages.process ?? '',
    };
    const source = compute.replace(/\/\* DOMIRO_PARTICLE_(DEFINES|GLOBALS|START|PROCESS) \*\//g, (_, name: string) => tokens[name]!);
    return {meta: {particle_collision: '1', particle_subemitter: '1', particle_attractor: '1', particle_model_collision: '1',
      particle_emitter_params: '1', particle_source: '1'},
      includes: {'particle_model_collision.glsl': modelCollision},
      stages: [{backend: 'vk', name: 'compute', variant: 2, kind: 'comp', source}]};
  },
};
