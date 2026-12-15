#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_coverage.glsl"
layout(location=0) in vec2 shadowUv;
#ifdef DOMIRO_BUILTIN_VERTEX_COLOR
layout(location=3) in float vertexBaseAlpha;
#endif
void main() {
    if (material.alphaCutoffPad.x >= 0.0) {
        float alpha = sample_base_map(shadowUv).a;
#ifdef DOMIRO_BUILTIN_VERTEX_COLOR
        if (material.alphaCutoffPad.y != 0.0) alpha *= vertexBaseAlpha;
#endif
        if (material_mask_rejected(alpha)) discard;
    }
}
