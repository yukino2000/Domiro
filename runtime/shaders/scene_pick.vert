#version 450
// SPDX-License-Identifier: MIT
#extension GL_GOOGLE_include_directive : require
#include "scene_config.glsl"
#include "scene_clip.glsl"

layout(location=0) in vec4 position;
layout(location=2) in vec2 baseUv;
layout(location=3) in vec2 bakeUv;
layout(location=0) out vec2 uv;
layout(location=1) flat out uint owner;
layout(location=2) out vec2 uv2;
#ifdef DOMIRO_BUILTIN_VERTEX_COLOR
layout(location=9) in vec4 meshBaseColor;
layout(location=3) out float vertexBaseAlpha;
#endif

#ifdef DOMIRO_GODOT_VERTEX
#include "godot_vertex_host.glsl"
#endif

void main() {
#if defined(DOMIRO_MODEL_POINTS) || defined(DOMIRO_GODOT_VERTEX)
    gl_PointSize = 1.0;
#endif
#ifdef DOMIRO_GODOT_VERTEX
    vec3 normal, viewPosition, worldPosition;
    gl_Position = scene_vulkan_clip(godotLocalVertex(baseUv, bakeUv, uv, uv2, normal, viewPosition, worldPosition));
#else
    gl_Position = scene_vulkan_clip(scene_camera_position(position));
    uv = baseUv;
    uv2 = bakeUv;
#endif
    owner = uint(gl_VertexIndex / 3) + 1u;
#ifdef DOMIRO_BUILTIN_VERTEX_COLOR
    vertexBaseAlpha = meshBaseColor.a;
#endif
}
