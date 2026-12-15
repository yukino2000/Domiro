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
struct Sample {
    vec4 position;
    vec4 color;
    uvec4 stamp; // exact tick, birth tick, valid, reserved
};
layout(std430, set = 0, binding = 0) readonly buffer State { Particle particles[]; };
layout(std430, set = 0, binding = 1) readonly buffer History { Sample samples[]; };
layout(push_constant) uniform View { mat4 matrix; vec4 params; vec4 forward; } view;
layout(location = 0) flat out vec4 rgba;

bool finite4(vec4 v) { return !any(isnan(v)) && !any(isinf(v)); }

// Reject startup ages before indexing the ring; the recorder writes every slot each tick.
bool sampleIndex(uint ring, uint count, uint tick, uint birth, uint age, out uint index) {
    if (age > tick || age >= count) return false;
    uint wanted = tick - age;
    index = ring + wanted % count;
    return all(equal(samples[index].stamp.xyz, uvec3(wanted, birth, 1u)));
}

vec3 unitOrZero(vec3 v) {
    float scale = max(max(abs(v.x), abs(v.y)), abs(v.z));
    if (!(scale > 0.0) || !finite4(vec4(v, 0))) return vec3(0);
    return normalize(v / scale);
}

vec3 segmentSide(vec3 newer, vec3 older, vec3 forward) {
    vec3 side = cross(forward, unitOrZero(newer - older));
    float norm2 = dot(side, side);
    return norm2 > 1e-10 ? side * inversesqrt(norm2) : vec3(0);
}

// Both incident segments use the same pair of camera-plane sides, in the same
// order. A full reversal pinches to a point instead of twisting the ribbon.
vec3 jointSide(vec3 newer, vec3 older) {
    vec3 side = newer + older;
    float norm2 = dot(side, side);
    return norm2 > 1e-10 ? side * inversesqrt(norm2) : vec3(0);
}

void main() {
    rgba = vec4(0);
    gl_Position = vec4(0, 0, 2, 1);
    uint count = floatBitsToUint(view.params.z);
    float width = view.params.x;
    if (count < 2u || count > 64u || !(width > 0.0) || isinf(width)) return;

    uint vertex = uint(gl_VertexIndex);
    uint age = vertex / 6u;
    if (age >= count - 1u) return;
    uint tick = floatBitsToUint(view.params.y);
    if (age + 1u > tick) return;

    uint slot = uint(gl_InstanceIndex);
    uvec4 lifecycle = particles[slot].lifecycle;
    if (lifecycle.z == 0u || particles[slot].velocity_active.w != 1.0) return;
    uint ring = slot * count, birth = lifecycle.x;
    uint newer, older;
    if (!sampleIndex(ring, count, tick, birth, age, newer) ||
        !sampleIndex(ring, count, tick, birth, age + 1u, older)) return;

    vec3 p = samples[newer].position.xyz, q = samples[older].position.xyz;
    vec3 forward = unitOrZero(view.forward.xyz);
    vec3 side = segmentSide(p, q, forward);
    if (all(equal(side, vec3(0)))) return;
    vec3 before = vec3(0), after = vec3(0);
    uint neighbor;
    if (age > 0u && sampleIndex(ring, count, tick, birth, age - 1u, neighbor))
        before = segmentSide(samples[neighbor].position.xyz, p, forward);
    if (sampleIndex(ring, count, tick, birth, age + 2u, neighbor))
        after = segmentSide(q, samples[neighbor].position.xyz, forward);

    float scale = 1.0 / float(count - 1u);
    float pAge = float(age) * scale, qAge = float(age + 1u) * scale;
    vec3 pOffset = ((0.5 * width) * mix(1.0, 0.25, pAge)) * jointSide(before, side);
    vec3 qOffset = ((0.5 * width) * mix(1.0, 0.25, qAge)) * jointSide(side, after);
    uint corner = vertex % 6u;
    if (all(equal(corner < 3u ? pOffset : qOffset, vec3(0)))) return;

    // Validate all corners before emitting the segment. Clip-space depth still
    // comes from the projected world vertices, including for the fog fragment.
    vec4 pLeft = view.matrix * vec4(p - pOffset, 1.0);
    vec4 pRight = view.matrix * vec4(p + pOffset, 1.0);
    vec4 qLeft = view.matrix * vec4(q - qOffset, 1.0);
    vec4 qRight = view.matrix * vec4(q + qOffset, 1.0);
    if (!finite4(pLeft) || !finite4(pRight) || !finite4(qLeft) || !finite4(qRight)) return;

    const uint corners[6] = uint[6](0u, 1u, 3u, 0u, 3u, 2u);
    uint index = corners[corner];
    gl_Position = index == 0u ? pLeft : index == 1u ? pRight : index == 2u ? qLeft : qRight;
    // Flat RGBA must agree across both faces: one midpoint color per segment.
    rgba = 0.5 * (clamp(samples[newer].color, 0.0, 1.0) + clamp(samples[older].color, 0.0, 1.0));
    rgba.a *= 1.0 - 0.5 * (pAge + qAge);
}
