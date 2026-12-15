// SPDX-License-Identifier: MIT
import { projectFile } from './assets';
import { applyShaderUniformOverrides, shaderUniformAccess, wireShaderNumber, type CompiledShader, type ShaderMode, type ShaderModeWrapper } from './render-shader';

export type TextureBlit = {
  readonly id: string; readonly shader: CompiledShader;
  readonly sources: string[]; readonly targets: string[];
  readonly rect: number[]; readonly modulate: number[];
  readonly targetMip: number;
};
export const drawableFormats = ['rgba8','rgba8_srgb','rgbah','rgbaf'] as const;
export type DrawableFormat = typeof drawableFormats[number];
export type DrawableSeed = {format: DrawableFormat; initialColor?: number[]};

export function inspectDrawableFormats(root: string, value: unknown, blits: readonly TextureBlit[]): Map<string, DrawableSeed> {
  const result = new Map<string, DrawableSeed>();
  if (value === undefined) return result;
  if (!Array.isArray(value) || !value.length || value.length>64) throw Error('textureBlitFormats: expected 1 to 64 entries');
  const used = new Set(blits.flatMap(pass => [...pass.sources,...pass.targets]));
  for (const [i,row] of value.entries()) {
    const at = `textureBlitFormats[${i}]`;
    if (!row || typeof row !== 'object' || Array.isArray(row) ||
        Object.keys(row).some(key=>key!=='texture' && key!=='format' && key!=='initialColor')) throw Error(`${at}: invalid drawable metadata`);
    const {texture,format,initialColor} = row;
    if (!(drawableFormats as readonly string[]).includes(format)) throw Error(`${at}.format: expected rgba8, rgba8_srgb, rgbah or rgbaf`);
    if (typeof texture!=='string' || !texture.endsWith('.tga')) throw Error(`${at}.texture: expected a project-relative TGA`);
    const {path} = projectFile(root,texture,`${at}.texture`);
    if (!used.has(path) || result.has(path)) throw Error(`${at}.texture: unused or duplicate texture_blit drawable`);
    if (initialColor!==undefined) {
      if (!Array.isArray(initialColor) || initialColor.length!==4 || initialColor.some(c =>
        typeof c!=='number' || !Number.isFinite(Math.fround(c)) || (format==='rgbah' && Math.abs(c)>65504) ||
        ((format==='rgba8' || format==='rgba8_srgb') && (c<0 || c>1)))) throw Error(`${at}.initialColor: four finite components within the target format are required`);
    }
    result.set(path,{format,...(initialColor===undefined?{}:{initialColor:initialColor.map(Math.fround)})});
  }
  return result;
}
const asciiId = /^[A-Za-z_][A-Za-z0-9_-]{0,63}$/;
const keys: Record<string, true> = {id: true, shader: true, sources: true, targets: true, rect: true, targetMip: true, modulate: true, uniforms: true};
export function inspectTextureBlits(root: string, value: unknown, inspect: (
    file: {path: string; absolute: string}, mode: ShaderMode) => CompiledShader): TextureBlit[] {
  if (value === undefined) return [];
  if (!Array.isArray(value) || value.length < 1 || value.length > 32) throw Error('textureBlits: expected 1 to 32 passes');
  const ids = new Set<string>();
  const images = new Set<string>();
  return value.map((raw, i) => {
    const at = `textureBlits[${i}]`;
    if (!raw || typeof raw !== 'object' || Array.isArray(raw) || Object.keys(raw).some(key => !Object.hasOwn(keys, key))) {
      throw Error(`${at}: invalid texture blit pass`);
    }
    const {id, shader, sources, targets, rect, targetMip = 0, modulate = [1, 1, 1, 1], uniforms} = raw;
    if (typeof id !== 'string' || !asciiId.test(id) || ids.has(id)) throw Error(`${at}.id: invalid or duplicate blit id`);
    ids.add(id);
    if (typeof shader !== 'string' || !/\.(gdshader|shader)$/.test(shader)) {
      throw Error(`${at}.shader: expected a project-relative .gdshader or .shader`);
    }
    const paths = (input: unknown, field: string): string[] => {
      const minimum = field === 'sources' ? 0 : 1;
      if (!Array.isArray(input) || input.length < minimum || input.length > 4) throw Error(`${at}.${field}: expected ${minimum} to 4 textures`);
      return input.map(item => {
        if (typeof item !== 'string' || !item.endsWith('.tga')) throw Error(`${at}.${field}: expected a project-relative TGA`);
        const {path} = projectFile(root, item, `${at}.${field}`);
        images.add(path);
        if (images.size > 64) throw Error('textureBlits: supports at most 64 texture paths');
        return path;
      });
    };
    const src = paths(sources, 'sources'), dst = paths(targets, 'targets');
    if (new Set(dst).size !== dst.length || dst.some(x => src.includes(x))) throw Error(`${at}: duplicate targets or source/target feedback`);
    if (!Array.isArray(rect) || rect.length !== 4 || rect.some((x, j) => !Number.isInteger(x) || x < (j < 2 ? 0 : 1) || x > 4096)) {
      throw Error(`${at}.rect: expected [x, y, width, height] in level-zero texture pixels`);
    }
    if (!Number.isInteger(targetMip) || targetMip < 0 || targetMip > 12) throw Error(`${at}.targetMip: expected an integer from 0 to 12`);
    if (!Array.isArray(modulate) || modulate.length !== 4 ||
        modulate.some(x => typeof x !== 'number' || !Number.isFinite(Math.fround(x)))) throw Error(`${at}.modulate: expected four finite components`);
    const compiled = inspect(projectFile(root, shader, `${at}.shader`), 'texture_blit');
    if (uniforms !== undefined) applyShaderUniformOverrides(compiled, uniforms, `${at}.uniforms`);
    return {id, shader: compiled, sources: src, targets: dst, rect, targetMip, modulate: modulate.map(Math.fround)};
  });
}

export function textureBlitRecord(pass: TextureBlit, program: string,
    texture: (name: string) => {index: number; width: number; height: number; format: DrawableFormat}): string {
  const sources = pass.sources.map(name => texture(name).index);
  while (sources.length < 4) sources.push(-1);
  const targets = pass.targets.map(name => texture(name));
  const {width, height, format} = targets[0];
  if (targets.some(t => t.format!==format)) throw Error(`textureBlits.${pass.id}: all targets must have the same drawable format`);
  const [x, y, w, h] = pass.rect;
  if (targets.some(t => t.width !== width || t.height !== height) || x + w > width || y + h > height) {
    throw Error(`textureBlits.${pass.id}: target extents differ or rect is outside the target`);
  }
  if (pass.targetMip > Math.floor(Math.log2(Math.max(width, height)))) {
    throw Error(`textureBlits.${pass.id}: targetMip exceeds the drawable mip chain`);
  }
  return ['texture_blit', pass.id, program, ...pass.rect, ...pass.modulate.map(wireShaderNumber), ...sources,
    targets.length, ...targets.map(t => t.index), pass.shader.uniforms.length,
    ...pass.shader.uniforms.flatMap(uniform => uniform.value.map(wireShaderNumber)),
    ...(pass.targetMip ? ['mip', pass.targetMip] : [])].join(' ');
}

export const blitSamplerNames = ['linear_clamp', 'nearest_clamp', 'linear_mipmap_clamp', 'nearest_mipmap_clamp',
  'linear_repeat', 'nearest_repeat', 'linear_mipmap_repeat', 'nearest_mipmap_repeat'] as const;
export type BlitCodegen = {
  globals: {fragment: string}; stages: Record<string, string>;
  flags: Record<string, unknown>;
  textures: readonly {alias: string; hint: string; filter: string; repeat: string}[];
};
export function blitShaderStages(code: BlitCodegen): { metadata: Record<string, string>; fragments: string[] } {
  const blend = code.flags.blend;
  if (typeof blend !== 'string' || !['disabled', 'mix', 'add', 'sub', 'mul', 'premul_alpha'].includes(blend) ||
      typeof code.flags.usesTime !== 'boolean' || typeof code.stages.blit !== 'string') throw Error('invalid texture_blit Godot codegen');
  const metadata: Record<string, string> = {blend, srgb_output: '1'};
  const independent = code.textures.some(sampler => sampler.alias.includes('_alt'));
  const inputs = new Map<string, string>();
  for (const sampler of code.textures) {
    const slot = /^hint_blit_source([0-3])$/.exec(sampler.hint)?.[1];
    const key = `sampler${slot}`;
    const filter = sampler.filter.replace(/^filter_/, '');
    const repeat = sampler.repeat === 'repeat_enable' ? 'repeat' : sampler.repeat === 'repeat_disable' ? 'clamp' : '';
    const name = `${filter}_${repeat}`;
    if (slot === undefined || !(blitSamplerNames as readonly string[]).includes(name)) throw Error('invalid texture_blit source sampler');
    const symbol = /^source([0-3])(?:_alt(?:[0-9]|1[0-5]))?$/.exec(sampler.alias);
    if (symbol?.[1] !== slot) throw Error('invalid texture_blit sampler symbol');
    const spec = `${slot}:${name}`;
    if (inputs.has(sampler.alias) && inputs.get(sampler.alias) !== spec) throw Error('conflicting reflected texture_blit sampler');
    inputs.set(sampler.alias, spec);
    if (!independent) metadata[key] = name;
  }
  if (inputs.size > 16) throw Error('too many texture_blit sampler bindings');
  // Binding 4 is the numeric-uniform block in every blit stage.
  const samplers = independent ? [...inputs].map(([symbol, spec], i) => {
    metadata[`input${i.toString().padStart(2, '0')}`] = spec;
    return `layout(set=0,binding=${i < 4 ? i : i + 1}) uniform sampler2D ${symbol};`;
  }) : Array.from({length: 4}, (_, i) => `layout(set=0,binding=${i}) uniform sampler2D source${i};`);
  const fragments = Array.from({length: 4}, (_, variant) => {
    const sequence = [0, 1, 2, 3];
    const outputs = sequence.slice(0, variant + 1);
    return `#version 450
layout(location=0) in vec2 domiro_blit_uv;
layout(push_constant) uniform DomiroBlit { vec4 modulate; float time; } domiro_blit;
layout(constant_id=0) const bool domiro_blit_encode_srgb = false;
vec3 domiro_blit_srgb(vec3 c) {
    return mix(1.055 * pow(max(c, vec3(0)), vec3(1.0 / 2.4)) - 0.055,
        12.92 * c, lessThan(c, vec3(0.0031308)));
}
layout(set=0,binding=4,std140) uniform DomiroBlitValues { uvec4 domiroUniformBits[16]; };
${shaderUniformAccess}
${samplers.join('\n')}
${outputs.map(i => `layout(location=${i}) out vec4 domiro_out${i};`).join('\n')}
${sequence.map(i => `vec4 domiro_blit_color${i};`).join('\n')}
${code.globals.fragment}
void main() {
${sequence.map(i => `domiro_blit_color${i} = vec4(0,0,0,1);`).join('\n')}
${code.stages.blit}
${outputs.map(i => `if (domiro_blit_encode_srgb) domiro_blit_color${i}.rgb = domiro_blit_srgb(domiro_blit_color${i}.rgb);`).join('\n')}
${outputs.map(i => `domiro_out${i} = domiro_blit_color${i};`).join('\n')}
}
`;
  });
  return {metadata, fragments};
}

export const blitShaderWrapper: ShaderModeWrapper = {
  stages: ['blit'], globals: ['fragment'], textures: true,
  resource(codegen) {
    const {metadata, fragments} = blitShaderStages({...codegen, globals: {fragment: codegen.globals.fragment ?? ''}});
    return {meta: metadata, stages: fragments.map((source, variant) => ({backend: 'vk', name: 'fragment', variant, kind: 'frag', source}))};
  },
};
