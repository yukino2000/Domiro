// SPDX-License-Identifier: MIT
#version 450
struct Particle {
    mat4 transform;
    vec4 velocity_active;
    vec4 color;
    vec4 custom;
    vec4 userdata[6];
    uvec4 lifecycle;
};
layout(std430, set = 0, binding = 0) readonly buffer State { Particle particles[]; };
layout(push_constant) uniform View { mat4 matrix; vec4 size; } view;
layout(location=0) flat out vec4 rgba;
const vec2 quad[6] = vec2[6](vec2(-.5,-.5), vec2(.5,-.5), vec2(.5,.5),
                             vec2(-.5,-.5), vec2(.5,.5), vec2(-.5,.5));
void main() {
    rgba = vec4(0);
    gl_Position = vec4(0, 0, 2, 1);
    if (particles[gl_InstanceIndex].velocity_active.w != 1.0) return;
    vec4 color = particles[gl_InstanceIndex].color;
    if (any(isinf(color)) || any(isnan(color)) || !(color.a > 0.0)) return;
    vec4 projected = view.matrix * particles[gl_InstanceIndex].transform * vec4(quad[gl_VertexIndex] * view.size.x, 0, 1);
    if (any(isinf(projected)) || any(isnan(projected))) return;
    gl_Position = projected;
    rgba = clamp(color, 0.0, 1.0);
}
