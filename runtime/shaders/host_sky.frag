#version 450
#extension GL_GOOGLE_include_directive : require

layout(location = 0) out vec4 domiro_output;
#ifdef DOMIRO_SKY_MOTION
layout(location = 1) out vec4 domiro_motion;
#endif
layout(std140, set = 0, binding = 0) uniform SkyState {
    vec4 eye_time;
    vec4 right_tan;
    vec4 up_tan;
    vec4 forward;
    vec4 light_direction[4];
    vec4 light_color[4];
    uvec4 values[16];
} domiro_state;
layout(set = 0, binding = 1) uniform texture2D domiro_radiance;
layout(set = 0, binding = 2) uniform texture2D domiro_half;
layout(set = 0, binding = 3) uniform texture2D domiro_quarter;
layout(set = 0, binding = 4) uniform sampler domiro_sky_sampler;
layout(push_constant) uniform SkyPass {
    vec2 inv_extent;
    // xy = output oct padding/scale; zw = sampled radiance oct padding/scale.
    vec4 oct_border;
    ivec4 pass;
} domiro_pass;
#define DOMIRO_UNIFORM_SLOTS domiro_state.values
#include "godot_uniform_access.glsl"

bool domiro_at_cube, domiro_at_half, domiro_at_quarter;
vec3 domiro_eye_dir, domiro_color;
vec2 domiro_screen_uv, domiro_sky_uv;
float domiro_alpha;
vec4 domiro_half_color, domiro_quarter_color, domiro_fog;

// Match the Godot RD projection and wrap its octahedral seams. Padding is
// populated by evaluating the mirrored direction, not copying edge colors.
vec2 vec3_to_oct_with_border(vec3 n, vec2 border) {
    float l1 = abs(n.x) + abs(n.y) + abs(n.z);
    if (l1 == 0.0) return vec2(0.5);
    n /= l1;
    vec2 s = mix(vec2(-1.0), vec2(1.0), greaterThanEqual(n.xy, vec2(0.0)));
    vec2 oct = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * s;
    return (oct * 0.5 + 0.5) * border.y + border.x;
}
vec3 domiro_oct_dir(vec2 uv, float scale) {
    uv = (uv - 0.5) * (2.0 / scale);
    vec2 mask = step(vec2(1.0), abs(uv));
    uv = 2.0 * clamp(uv, -1.0, 1.0) - uv;
    uv = mix(uv, -uv, mask.yx);
    vec3 v = vec3(uv, 1.0 - abs(uv.x) - abs(uv.y));
    vec2 s = mix(vec2(-1.0), vec2(1.0), greaterThanEqual(v.xy, vec2(0.0)));
    v.xy -= max(-v.z, 0.0) * s;
    return normalize(v);
}
// Identifier used by upstream ShaderCompiler for RADIANCE lowering.
struct DomiroRadianceParams { vec2 border_size; } params;

#include "godot_sky.glsl"

void main() {
    // w is nonzero only for the visible main background pass.
    domiro_at_cube = domiro_pass.pass.x != 0;
    domiro_at_half = domiro_pass.pass.y == 2;
    domiro_at_quarter = domiro_pass.pass.y == 4;
    params.border_size = domiro_pass.oct_border.zw;
    domiro_screen_uv = gl_FragCoord.xy * domiro_pass.inv_extent;
    vec2 ndc = domiro_screen_uv * vec2(2.0, -2.0) + vec2(-1.0, 1.0);
    domiro_eye_dir = domiro_at_cube ? domiro_oct_dir(domiro_screen_uv, domiro_pass.oct_border.y)
        : normalize(domiro_state.forward.xyz + ndc.x * domiro_state.right_tan.xyz * domiro_state.right_tan.w
            + ndc.y * domiro_state.up_tan.xyz * domiro_state.up_tan.w);
    const float pi = 3.14159265358979323846;
    // atan(y, x) is undefined for x == 0; +X/-X are exact quarter turns.
    float longitude = domiro_eye_dir.z == 0.0
        ? sign(domiro_eye_dir.x) * (pi * 0.5)
        : atan(domiro_eye_dir.x, -domiro_eye_dir.z);
    float angle = abs(domiro_eye_dir.y) >= 1.0 ? 0.0 : longitude;
    domiro_sky_uv = vec2(fract(angle / (2.0 * pi)), acos(clamp(domiro_eye_dir.y, -1.0, 1.0)) / pi);
    vec2 uv = domiro_at_cube ? vec3_to_oct_with_border(domiro_eye_dir, domiro_pass.oct_border.xy) : domiro_screen_uv;
    domiro_half_color = textureLod(sampler2D(domiro_half, domiro_sky_sampler), uv, 0.0);
    domiro_quarter_color = textureLod(sampler2D(domiro_quarter, domiro_sky_sampler), uv, 0.0);
    domiro_color = vec3(0.0);
    domiro_alpha = 1.0;
    domiro_fog = vec4(0.0);
    domiro_authored_sky();
#ifndef DOMIRO_SKY_DISABLE_FOG
    if (domiro_fog.a > 0.0) domiro_color = mix(domiro_color, domiro_fog.rgb, domiro_fog.a);
#endif
#ifdef DOMIRO_SKY_DEBANDING
    float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 2.0 - 1.0;
    domiro_color += vec3(noise, -noise, noise) * (1.0 / 255.0);
#endif
    domiro_output = vec4(domiro_color, domiro_pass.pass.w != 0 ? 1.0 : domiro_alpha);
#ifdef DOMIRO_SKY_MOTION
    domiro_motion = vec4(0.0); // Infinite background: never a participating surface motion sample.
#endif
}
