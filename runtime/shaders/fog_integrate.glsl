// SPDX-License-Identifier: MIT
#include "fog_grid.glsl"
layout(std430, set=DOMIRO_FOG_SET, binding=1) readonly buffer FogCells { FogCell cells[]; } fog_field;

FogCell fog_slice(ivec2 lo, ivec2 hi, vec2 ratio, int z) {
    FogCell a = fog_field.cells[fog_index(ivec3(lo.x,lo.y,z))];
    FogCell b = fog_field.cells[fog_index(ivec3(hi.x,lo.y,z))];
    FogCell c = fog_field.cells[fog_index(ivec3(lo.x,hi.y,z))];
    FogCell d = fog_field.cells[fog_index(ivec3(hi.x,hi.y,z))];
    return FogCell(mix(mix(a.scattering_density,b.scattering_density,ratio.x),mix(c.scattering_density,d.scattering_density,ratio.x),ratio.y),
                   mix(mix(a.emission,b.emission,ratio.x),mix(c.emission,d.emission,ratio.x),ratio.y));
}

// Integrate only the medium in front of this sample. Return (radiance, transmittance),
// not premultiplied coverage. Vulkan depth is reversed, with zero at the far plane.
vec4 fog_integrate(float depth) {
    float begin = fog.eye_near.w;
    if (fog.far_time_frame.x <= begin) return vec4(0,0,0,1);
    vec2 uv = gl_FragCoord.xy * fog.frame_reciprocal.xy;
    float project_z = 2.0 * depth - 1.0;
    float scale = fog.far_time_frame.z;
    float offset = fog.far_time_frame.w;
    bool perspective = fog.forward_perspective.w > 0.5;
    float stop = depth <= 0.0 ? fog.far_time_frame.x : perspective
        ? offset / (project_z - scale) : (project_z - offset) / scale;
    stop = clamp(stop, begin, fog.far_time_frame.x);
    float ray_length = perspective ? length(fog.forward_perspective.xyz + fog_screen_vector(uv)) : 1.0;
    vec2 cell = clamp(uv * vec2(fog.grid.xy) - 0.5, vec2(0.0), vec2(fog.grid.xy - 1));
    ivec2 lo = ivec2(cell);
    ivec2 hi = min(lo + 1, fog.grid.xy - 1);
    vec2 ratio = fract(cell);
    float transmittance = 1.0;
    vec3 radiance = vec3(0.0);
    for (int z = 0; z < fog.grid.z; ++z) {
        if (begin >= stop || transmittance <= 0.0001) break;
        float end = min(stop, fog_distance(float(z + 1) / float(fog.grid.z)));
        FogCell sample_value = fog_slice(lo,hi,ratio,z);
        float density = max(sample_value.scattering_density.w,0.0);
        if (density > 0.001) {
            float remain = exp(-density * (end - begin) * ray_length);
            vec3 source = clamp(sample_value.scattering_density.rgb * fog.illumination_background.rgb + sample_value.emission.rgb,0.0,64.0);
            radiance += (transmittance * (1.0 - remain)) * min(source / density,vec3(64.0));
            transmittance *= remain;
        }
        begin = end;
    }
    return vec4(radiance,transmittance);
}
