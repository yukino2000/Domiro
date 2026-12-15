#version 450
// SPDX-License-Identifier: MIT
#extension GL_GOOGLE_include_directive : require
#include "scene_config.glsl"
#include "scene_material.glsl"
#include "scene_clip.glsl"

layout(location=0) in vec4 position;
layout(location=1) in vec4 vertexNormal; // W restores authored winding for flat normals.
layout(location=2) in vec2 texCoord;
layout(location=3) in vec2 bakeCoord;
layout(location=4) in vec4 inkData;
layout(location=0) out vec3 normal;
layout(location=1) out vec2 uv;
layout(location=2) out vec2 uv2;
layout(location=3) out vec3 inkDistance;
layout(location=4) flat out float inkEdges;
#ifdef DOMIRO_MSAA_OWNERS
layout(location=6) flat out uint sceneOwner;
#endif
layout(location=8) out vec3 authoredViewPosition;
#ifdef DOMIRO_DIRECTIONAL_SHADOW
layout(location=5) in vec4 shadowClipPosition;
layout(location=5) out vec3 shadowClip;
#endif
#ifdef DOMIRO_TEMPORAL_AA
#include "temporal_scene.vert.glsl"
#endif

#ifdef DOMIRO_GODOT_VERTEX
#include "godot_vertex_host.glsl"
#else
layout(location=9) in vec4 meshBaseColor;
layout(location=13) out vec4 vertexBaseColor;
#endif
#ifdef DOMIRO_VERTEX_LIGHT_COLOR
layout(location=14) out vec4 godotVertexDiffuse;
layout(location=15) out vec4 godotVertexSpecular;
#endif
void main() {
#if defined(DOMIRO_MODEL_POINTS) || defined(DOMIRO_GODOT_VERTEX)
    gl_PointSize = 1.0;
#endif
#ifdef DOMIRO_GODOT_VERTEX
    vec3 inputNormal, worldPosition;
    vec4 clip = godotLocalVertex(texCoord, bakeCoord, uv, uv2, inputNormal, authoredViewPosition, worldPosition);
#else
    vec4 clip = scene_camera_position(position);
    authoredViewPosition = scene.controls.w != 0 ? godotViewPosition(clip) : vec3(0.0);
    vec3 inputNormal = vertexNormal.xyz;
    uv = texCoord;
    uv2 = bakeCoord;
    vertexBaseColor = meshBaseColor;
#endif
#ifdef DOMIRO_VERTEX_LIGHT_COLOR
    domiro_godot_vertex_light(authoredViewPosition,inputNormal,godotVertexDiffuse,godotVertexSpecular);
#endif
    bool outline = draw.pass == passOutline;
    if (outline) {
        vec3 grow = vertexNormal.xyz * (vertexNormal.w * material.outlineStyle.w);
        clip += grow.x * scene.outlineDelta[0] + grow.y * scene.outlineDelta[1] + grow.z * scene.outlineDelta[2];
    }
#ifdef DOMIRO_TEMPORAL_AA
    clip = temporal_position(clip, outline);
#endif
    gl_Position = scene_vulkan_clip(clip);
#ifdef DOMIRO_MSAA_OWNERS
    sceneOwner = uint(gl_VertexIndex / 3) + 1u;
#endif
    normal = inputNormal;
    inkDistance = inkData.xyz;
    inkEdges = inkData.w;
#ifdef DOMIRO_DIRECTIONAL_SHADOW
    shadowClip = shadowClipPosition.w != 0.0 ? shadowClipPosition.xyz : vec3(2.0);
#endif
}
