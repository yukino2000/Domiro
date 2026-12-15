#version 450
// SPDX-License-Identifier: MIT
#extension GL_GOOGLE_include_directive : require
#define DOMIRO_PARTICLE_MATERIAL_VERTEX
#include "scene_config.glsl"
#include "godot_uniforms.glsl"

struct Particle {
    mat4 transform;
    vec4 velocity_active, color, custom, userdata[6];
    uvec4 lifecycle;
};
struct Sample { vec4 position, color; uvec4 stamp; };
layout(std430, set=4, binding=0) readonly buffer State { Particle particles[]; };
layout(std430, set=4, binding=1) readonly buffer History { Sample samples[]; };
layout(push_constant) uniform TrailDraw { int pass; float width; uint tick, count; } draw;
layout(location=0) out vec3 normal;
layout(location=1) out vec2 uv;
layout(location=2) out vec2 uv2;
layout(location=3) out vec3 inkDistance;
layout(location=4) flat out float inkEdges;
layout(location=8) out vec3 authoredViewPosition;
vec4 trailColor;
#include "godot_vertex.glsl"

bool sampleIndex(uint ring, uint birth, uint age, out uint index) {
    if (age > draw.tick || age >= draw.count) return false;
    uint wanted = draw.tick - age;
    index = ring + wanted % draw.count;
    return all(equal(samples[index].stamp.xyz, uvec3(wanted,birth,1u)));
}
vec3 unitOrZero(vec3 v) {
    float m = max(max(abs(v.x),abs(v.y)),abs(v.z));
    return m > 0.0 && !isinf(m) ? normalize(v/m) : vec3(0);
}

void main() {
    gl_Position = vec4(0,0,2,1);
    uint slot = uint(gl_InstanceIndex);
    uvec4 lifecycle = particles[slot].lifecycle;
    if (lifecycle.z == 0u || particles[slot].velocity_active.w != 1.0) return;
    uint segment = uint(gl_VertexIndex)/6u;
    uint ring = slot * draw.count;
    uint a,b;
    if (!sampleIndex(ring,lifecycle.x,segment,a) || !sampleIndex(ring,lifecycle.x,segment+1u,b) ||
        all(equal(samples[a].position.xyz,samples[b].position.xyz))) return;

    const uint topology[6] = uint[6](0u,1u,3u,0u,3u,2u);
    uint corner = topology[uint(gl_VertexIndex)%6u];
    uint age = segment + corner/2u;
    uint here = (corner < 2u) ? a : b;
    vec3 center = samples[here].position.xyz;
    uint i;
    vec3 recent = age != 0u && sampleIndex(ring,lifecycle.x,age-1u,i) ? samples[i].position.xyz : center;
    vec3 past = sampleIndex(ring,lifecycle.x,age+1u,i) ? samples[i].position.xyz : center;
    vec3 axis = unitOrZero(recent-center) + unitOrZero(center-past);
    axis = unitOrZero(axis);
    // Fixed world reference: never orient a custom trail toward the camera.
    // Either incident segment evaluates exactly the same frame for this sample.
    if (all(equal(axis,vec3(0)))) axis = vec3(0,0,1);
    vec3 side = normalize(cross(abs(axis.y)<0.99 ? vec3(0,1,0) : vec3(1,0,0),axis));
    vec3 crossAxis = cross(side,axis);
    mat4 model = mat4(vec4(side,0),vec4(axis,0),vec4(crossAxis,0),vec4(center,1));
    uv = vec2(float(corner & 1u),float(age)/float(draw.count-1u));
    uv2 = uv;
    vec3 p = vec3((uv.x-0.5) * draw.width,0,0), n = vec3(0,0,-1);
    trailColor = clamp(samples[here].color,0.0,1.0);
    mat4 camera = godotViewMatrix();
    mat4 projection = godotProjectionMatrix();
    vec4 ignored;
    bool overrideClip;
    domiro_godot_vertex(p,n,uv,uv2,model,camera,projection,ignored,overrideClip);
    vec4 viewPosition = camera * model * vec4(p,1);
    vec4 clip = projection * viewPosition;
    if (any(isnan(clip)) || any(isinf(clip))) return;
    gl_Position = vec4(clip.x,-clip.y,clip.z,clip.w);
    normal = mat3(model)*n;
    authoredViewPosition = viewPosition.xyz;
    inkDistance = vec3(0);
    inkEdges = 0;
}
