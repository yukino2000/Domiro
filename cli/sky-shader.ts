import source from '../runtime/shaders/host_sky.frag' with { type: 'text' };
import type { ShaderModeWrapper } from './render-shader';

export const skyShaderWrapper: ShaderModeWrapper = {
  stages: ['sky'],
  globals: ['fragment'],
  resource(codegen, where) {
    if (codegen.uniforms.some(uniform => uniform.scope === 'instance')) throw Error(`${where}: sky has no instance uniforms`);
    const godot = `${codegen.globals.fragment}\nvoid domiro_authored_sky() {\n${codegen.stages.sky}\n}\n`;
    // Resolve after upstream preprocessing/lowering, so comments, aliases and ordinary samplers cannot match.
    if (/\btextureGrad\s*\(\s*sampler2D\s*\(\s*domiro_radiance\s*,/.test(godot)) {
      throw Error(`${where}: textureGrad(RADIANCE, ...) is unsupported by the Vulkan sky host; use textureLod(RADIANCE, direction, lod)`);
    }
    const enabled = (name: string) => codegen.flags[name] === true;
    const defines = [
      ...(enabled('disableFog') ? ['DOMIRO_SKY_DISABLE_FOG'] : []),
      ...(enabled('debanding') ? ['DOMIRO_SKY_DEBANDING'] : []),
    ];
    return {
      meta: {
        half: enabled('half') ? '1' : '0',
        quarter: enabled('quarter') ? '1' : '0',
        usesTime: enabled('usesTime') ? '1' : '0',
        disableFog: enabled('disableFog') ? '1' : '0',
      },
      includes: {'godot_sky.glsl': godot},
      stages: [
        {backend: 'vk', name: 'fragment', variant: 0, kind: 'frag', source, defines},
        {backend: 'vk', name: 'fragment', variant: 1, kind: 'frag', source, defines: [...defines, 'DOMIRO_SKY_MOTION']},
      ],
    };
  },
};
