// SPDX-License-Identifier: MIT
import { applyShaderUniformOverrides, shaderFloat, wireShaderNumber, type CompiledShader } from './render-shader';

const shapes = ['box', 'ellipsoid', 'cylinder', 'cone', 'world'] as const;
const fields = {id: true, shape: true, position: true, size: true, rotation: true, shader: true, uniforms: true};
type xyz = [number, number, number];
type xyzw = [number, number, number, number];
export type CompiledFogVolume = {id: string; shape: typeof shapes[number]; position: xyz; size: xyz; rotation?: xyzw; shader: CompiledShader};
type Resource = {path: string; content: Uint8Array};

function tuple(value: unknown, fallback: xyz, lo: number, hi: number, where: string): xyz {
  if (value === undefined) return fallback;
  if (!Array.isArray(value) || value.length !== 3) throw Error(`${where}: expected a three-component XYZ tuple`);
  return value.map((raw, axis) => {
    const item = shaderFloat(raw, `${where}[${axis}]`);
    if (item < lo || item > hi) throw Error(`${where}[${axis}]: expected world units in [${lo}, ${hi}]`);
    return item;
  }) as xyz;
}

function rotationTuple(input: unknown, where: string): xyzw {
  if (!Array.isArray(input) || input.length !== 4) throw Error(`${where}: expected a unit XYZW quaternion`);
  const q = input.map((value, i) => shaderFloat(value, `${where}[${i}]`)) as xyzw;
  const norm = Math.hypot(...q);
  if (Math.abs(norm - 1) > 1e-5) throw Error(`${where}: expected a unit XYZW quaternion`);
  return q.map(n => Math.fround(n / norm)) as xyzw;
}

export function inspectFogVolumes(input: unknown, inspect: (path: unknown, where: string) => CompiledShader, where: string): CompiledFogVolume[] {
  if (input === undefined) return [];
  if (!Array.isArray(input) || input.length > 8) throw Error(`${where}: expected an array of at most eight fog volumes`);
  const seen = new Set<string>();
  return input.map((raw, i) => {
    const at = `${where}[${i}]`;
    if (!raw || typeof raw !== 'object' || Array.isArray(raw)) throw Error(`${at}: expected a fog volume object`);
    const volume = raw as Record<string, unknown>;
    for (const key of Object.keys(volume)) if (!Object.hasOwn(fields, key)) throw Error(`${at}.${key}: unsupported fog volume field`);
    const {id} = volume;
    if (typeof id !== 'string' || !/^[A-Za-z0-9._:-]{1,96}$/.test(id) || seen.has(id))
      throw Error(`${at}.id: expected a unique fog volume identifier`);
    seen.add(id);
    const shape = volume.shape === undefined ? 'box' : shapes.find(candidate => candidate === volume.shape);
    if (!shape) throw Error(`${at}.shape: expected ${shapes.join(', ')}`);
    const position = tuple(volume.position, [0, 0, 0], -4096, 4096, `${at}.position`);
    const size = tuple(volume.size, [2, 2, 2], Math.fround(0.01), 4096, `${at}.size`);
    if (shape === 'world' && volume.rotation !== undefined) throw Error(`${at}.rotation: world fog volumes cannot rotate`);
    const rotation = volume.rotation === undefined ? undefined : rotationTuple(volume.rotation, `${at}.rotation`);
    const shader = inspect(volume.shader, `${at}.shader`);
    if (shader.mode !== 'fog' || shader.uniforms.some(u => u.scope === 'instance'))
      throw Error(`${at}.shader: expected shader_type fog without instance uniforms`);
    applyShaderUniformOverrides(shader, volume.uniforms, `${at}.uniforms`);
    return {id, shape, position, size, ...(rotation && {rotation}), shader};
  });
}

export function packFogVolumes(volumes: readonly CompiledFogVolume[], pack: (shader: CompiledShader) => Resource): {rows: string[]; resources: Resource[]} {
  const resources = volumes.map(volume => pack(volume.shader));
  const rows = volumes.map((volume, i) => ['fog_volume', volume.id, volume.shape,
    ...[...volume.position, ...volume.size].map(wireShaderNumber), resources[i]!.path, volume.shader.uniforms.length,
    ...volume.shader.uniforms.filter(u => u.scope === 'material').flatMap(u => u.value.map(wireShaderNumber)),
    ...(volume.rotation ? ['rotation', ...volume.rotation.map(wireShaderNumber)] : []),
  ].join(' '));
  return {rows, resources};
}
