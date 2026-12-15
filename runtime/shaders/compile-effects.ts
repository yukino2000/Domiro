// SPDX-License-Identifier: MIT
// bun runtime/shaders/compile-effects.ts --compiler /path/to/glslang [--check]
import { join } from 'node:path';

const directory = import.meta.dir;
const args = Bun.argv.slice(2);
const common = /^const(?:expr)? /;
const lut = await Bun.file(join(directory, '..', 'gpu_agx_lut.inc')).text();
const constants = /agx_lut_constants = R"GLSL\(\r?\n([\s\S]*?)\)GLSL";/.exec(lut)?.[1];
if (!constants || !common.test(constants)) throw new Error('Missing shared AgX LUT constants');
const expected = '// Generated from gpu_agx_lut.inc by compile-effects.ts. Do not edit.\n' + constants.replaceAll('\r\n', '\n');
const path = join(directory, 'effects_agx_constants.glsl');
if (args.includes('--check')) {
    if ((await Bun.file(path).text()).replaceAll('\r\n', '\n') !== expected)
        throw new Error('effects_agx_constants.glsl does not match gpu_agx_lut.inc');
} else {
    await Bun.write(path, expected);
}
const compile = (...variant: string[]) => {
    const command = [process.execPath, join(directory, 'compile.ts'), ...args, ...variant];
    const result = Bun.spawnSync(command, { stdout: 'inherit', stderr: 'inherit' });
    if (result.exitCode !== 0) throw new Error(`Effect shader generation failed: ${variant.join(' ')}`);
};
compile('--shader', 'effects_fullscreen.vert', 'effects_fullscreen_vert',
        '--shader', 'shadow.vert', 'shadow_vert', '--shader', 'shadow.frag', 'shadow_frag',
        '--shader', 'effects_temporal.frag', 'temporal_frag', '--shader', 'effects_display.frag', 'display_frag');
compile('--shader', 'shadow_capture.frag', 'shadow_capture_frag');
compile('--define', 'DOMIRO_LOCAL_SHADOW_DEPTH', '--shader', 'shadow.vert', 'shadow_local_vert');
compile('--define', 'DOMIRO_BUILTIN_VERTEX_COLOR', '--shader', 'shadow.vert', 'shadow_color_vert',
        '--shader', 'shadow.frag', 'shadow_color_frag');
compile('--define', 'DOMIRO_BUILTIN_VERTEX_COLOR', '--define', 'DOMIRO_LOCAL_SHADOW_DEPTH',
        '--shader', 'shadow.vert', 'shadow_local_color_vert');
compile('--shader', 'effects_depth_snapshot.frag', 'depth_snapshot_frag');
compile('--define', 'MULTISAMPLE_INPUT', '--shader', 'effects_depth_snapshot.frag', 'depth_snapshot_ms_frag');
compile('--shader', 'effects_normal_roughness_resolve.frag', 'normal_roughness_resolve_frag');
compile('--shader', 'effects_owner_resolve.frag', 'effects_owner_resolve_frag');
compile('--define', 'DOMIRO_MSAA_OWNERS', '--shader', 'scene.vert', 'scene_owner_vert');
compile('--define', 'DOMIRO_MSAA_OWNERS', '--define', 'DOMIRO_DIRECTIONAL_SHADOW',
        '--shader', 'scene.vert', 'scene_shadow_owner_vert');
for (let variant = 0; variant < 8; ++variant) {
    const flags = ['DOMIRO_MSAA_OWNERS'];
    if (variant & 1) flags.push('DOMIRO_DIRECTIONAL_SHADOW');
    if (variant & 2) flags.push('DOMIRO_SKY_ENVIRONMENT');
    if (variant & 4) flags.push('DOMIRO_LOCAL_SHADOWS');
    compile(...flags.flatMap(flag => ['--define', flag]), '--shader', 'scene.frag', `scene_owner_${variant}_frag`);
}
compile('--shader', 'effects_skin_diffusion.frag', 'skin_horizontal_frag');
compile('--define', 'DOMIRO_SKIN_VERTICAL', '--shader', 'effects_skin_diffusion.frag', 'skin_vertical_frag');
for (let variant = 0; variant < 8; ++variant) {
    const flags = ['DOMIRO_OPAQUE_SURFACE'];
    if (variant & 1) flags.push('DOMIRO_DIRECTIONAL_SHADOW');
    if (variant & 2) flags.push('DOMIRO_SKY_ENVIRONMENT');
    if (variant & 4) flags.push('DOMIRO_LOCAL_SHADOWS');
    compile(...flags.flatMap(flag => ['--define', flag]), '--shader', 'scene.frag', `scene_opaque_surface_${variant}_frag`);
}
compile('--define', 'MULTISAMPLE_INPUT', '--shader', 'effects_temporal.frag', 'temporal_ms_frag',
        '--shader', 'effects_display.frag', 'display_ms_frag');
compile('--define', 'AGX_VIEW', '--shader', 'effects_display.frag', 'display_agx_frag');
compile('--define', 'AGX_VIEW', '--define', 'MULTISAMPLE_INPUT',
        '--shader', 'effects_display.frag', 'display_agx_ms_frag');
compile('--shader', 'fog_composite.frag', 'fog_composite_frag');
compile('--define', 'DOMIRO_TRANSLUCENT_FOG', '--shader', 'scene.frag', 'scene_fog_frag');
compile('--define', 'DOMIRO_TRANSLUCENT_FOG', '--define', 'DOMIRO_DIRECTIONAL_SHADOW',
        '--shader', 'scene.frag', 'scene_shadow_fog_frag');
compile('--define', 'DOMIRO_TRANSLUCENT_FOG', '--define', 'DOMIRO_SKY_ENVIRONMENT',
        '--shader', 'scene.frag', 'scene_fog_ambient_frag');
compile('--define', 'DOMIRO_TRANSLUCENT_FOG', '--define', 'DOMIRO_DIRECTIONAL_SHADOW',
        '--define', 'DOMIRO_SKY_ENVIRONMENT', '--shader', 'scene.frag', 'scene_shadow_fog_ambient_frag');
for (const [prefix, shadow] of [['scene', false], ['scene_shadow', true]] as const) {
    for (const ambient of [false,true])
        compile('--define','DOMIRO_TRANSLUCENT_FOG','--define','DOMIRO_LOCAL_SHADOWS',
            ...(shadow?['--define','DOMIRO_DIRECTIONAL_SHADOW']:[]), ...(ambient?['--define','DOMIRO_SKY_ENVIRONMENT']:[]),
            '--shader','scene.frag',`${prefix}_local_fog${ambient?'_ambient':''}_frag`);
}
