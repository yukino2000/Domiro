#version 450
// SPDX-License-Identifier: MIT
#extension GL_GOOGLE_include_directive : require
#define DOMIRO_SPATIAL_SHADOW_PASS true
layout(location=5) in vec3 shadowClipPosition;
layout(location=2) in vec2 baseUv;
layout(location=3) in vec2 bakeUv;
layout(location=0) out vec2 shadowUv;
layout(location=1) out vec2 shadowUv2;
#if defined(DOMIRO_GODOT_VERTEX) || defined(DOMIRO_LOCAL_SHADOW_DEPTH)
#include "scene_config.glsl"
#endif
#ifdef DOMIRO_LOCAL_SHADOW_DEPTH
#include "local_shadow.glsl"
#endif
#ifdef DOMIRO_GODOT_VERTEX
#include "godot_vertex_host.glsl"
#endif
void main() {
#ifdef DOMIRO_GODOT_VERTEX
    // Re-run the camera vertex stage for its varyings. The position comes
    // from the light fit over the same post-vertex world positions.
    vec3 normal, viewPosition, worldPosition;
    godotLocalVertex(baseUv,bakeUv,shadowUv,shadowUv2,normal,viewPosition,worldPosition);
#else
    shadowUv = baseUv;
    shadowUv2 = bakeUv;
#endif
#ifdef DOMIRO_LOCAL_SHADOW_DEPTH
    gl_Position = domiro_local_shadow_caster_clip(shadowClipPosition);
#else
    gl_Position = vec4(shadowClipPosition.xy, shadowClipPosition.z * 0.5 + 0.5, 1.0);
#endif
}
