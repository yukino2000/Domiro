#version 450
#ifdef DOMIRO_LOCAL_SHADOW_DEPTH
#extension GL_GOOGLE_include_directive : require
#include "scene_config.glsl"
#include "local_shadow.glsl"
#endif
layout(location=5) in vec3 shadowClipPosition;
layout(location=2) in vec2 texCoord;
layout(location=0) out vec2 shadowUv;
#ifdef DOMIRO_BUILTIN_VERTEX_COLOR
layout(location=9) in vec4 meshBaseColor;
layout(location=3) out float vertexBaseAlpha;
#endif
void main() {
#ifdef DOMIRO_LOCAL_SHADOW_DEPTH
    gl_Position = domiro_local_shadow_caster_clip(shadowClipPosition);
#else
    gl_Position = vec4(shadowClipPosition.xy, shadowClipPosition.z * 0.5 + 0.5, 1.0);
#endif
    shadowUv = texCoord;
#ifdef DOMIRO_BUILTIN_VERTEX_COLOR
    vertexBaseAlpha = meshBaseColor.a;
#endif
}
