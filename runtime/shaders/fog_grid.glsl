// SPDX-License-Identifier: MIT
// Shared ABI prefix: existing authored fog compute modules use the original first 96 bytes.
#ifndef DOMIRO_FOG_SET
#define DOMIRO_FOG_SET 0
#endif
layout(std140, set=DOMIRO_FOG_SET, binding=0) uniform FogView {
    vec4 eye_near;
    vec4 right_half_x;
    vec4 up_half_y;
    vec4 forward_perspective;
    vec4 far_time_frame;
    ivec4 grid;
    vec4 illumination_background;
    vec4 frame_reciprocal;
} fog;

struct FogCell { vec4 scattering_density; vec4 emission; };
uint fog_index(ivec3 p) { return uint((p.z * fog.grid.y + p.y) * fog.grid.x + p.x); }
float fog_distance(float z) {
    return mix(fog.eye_near.w, fog.far_time_frame.x, z * z);
}
vec3 fog_screen_vector(vec2 uv) {
    return (2.0 * uv.x - 1.0) * fog.right_half_x.xyz * fog.right_half_x.w
         + (1.0 - 2.0 * uv.y) * fog.up_half_y.xyz * fog.up_half_y.w;
}
