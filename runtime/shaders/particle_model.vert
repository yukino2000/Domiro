// SPDX-License-Identifier: MIT
#version 450
#extension GL_GOOGLE_include_directive : require
#define DOMIRO_PARTICLE_MATERIAL_VERTEX
#include "scene_config.glsl"
#include "scene_clip.glsl"

// std430 layout shared with the simulator and legacy particle quad.
struct Particle {
    mat4 transform;
    vec4 velocity_active;
    vec4 color;
    vec4 custom;
    vec4 userdata[6];
    uvec4 lifecycle;
};
layout(std430, set=4, binding=0) readonly buffer State { Particle particles[]; };
layout(push_constant) uniform ParticleDrawBlock { layout(offset=4) float size; } particleDraw;
layout(location=0) in vec3 position;
layout(location=1) in vec4 vertexNormal;
layout(location=2) in vec2 texCoord;
layout(location=3) in vec2 bakeCoord;
layout(location=0) out vec3 normal;
layout(location=1) out vec2 uv;
layout(location=2) out vec2 uv2;
layout(location=3) out vec3 inkDistance;
layout(location=4) flat out float inkEdges;
layout(location=7) flat out vec4 tint;
layout(location=8) out vec3 authoredViewPosition;
layout(location=9) flat out mat4 particleModel;
layout(location=13) out vec4 vertexBaseColor;

void main() {
    gl_Position = vec4(0, 0, 2, 1);
    if (particles[gl_InstanceIndex].velocity_active.w != 1.0) return;
    vec4 color = particles[gl_InstanceIndex].color;
    if (any(isinf(color)) || any(isnan(color)) || !(color.a > 0.0)) return;
    mat4 model = particles[gl_InstanceIndex].transform;
    vec4 world = model * vec4(position * particleDraw.size, 1.0);
    vec3 delta = world.xyz - scene.cameraRows[0].xyz * world.w;
    float depth = dot(delta, scene.cameraRows[3].xyz);
    vec2 view = vec2(dot(delta, scene.cameraRows[1].xyz), dot(delta, scene.cameraRows[2].xyz));
    vec4 clip = scene_vulkan_clip(vec4(view / vec2(scene.cameraRows[1].w, scene.cameraRows[2].w),
        depth * scene.cameraRows[4].x + world.w * scene.cameraRows[4].y,
        scene.cameraRows[3].w != 0.0 ? depth : world.w));
    if (any(isinf(clip)) || any(isnan(clip))) return;
    gl_Position = clip;
    // Cofactors transform normals by inverse transpose up to a common factor.
    vec3 x = model[0].xyz, y = model[1].xyz, z = model[2].xyz;
    vec3 yz = cross(y,z);
    float det = dot(x,yz);
    vec3 n = mat3(yz,cross(z,x),cross(x,y)) * vertexNormal.xyz;
    if (vertexNormal.w != 0.0) {
        vec3 toward = scene.cameraRows[3].w != 0.0 ? -delta : -scene.cameraRows[3].xyz;
        if (dot(n, toward) < 0.0) n = -n;
    } else {
        n *= sign(det);
    }
    float n2 = dot(n,n);
    normal = n2 > 0.0 && !isinf(n2) ? n * inversesqrt(n2) : vec3(0.0);
    uv = texCoord;
    uv2 = bakeCoord;
    inkDistance = vec3(0);
    inkEdges = 0;
    tint = clamp(color, 0.0, 1.0);
    authoredViewPosition = world.w != 0.0 ? vec3(view, -depth) / world.w : vec3(0);
    particleModel = model;
    vertexBaseColor = vec4(1.0); // The particle draw mesh has no scene COLOR stream.
}
