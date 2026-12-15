#version 450
// SPDX-License-Identifier: MIT
#extension GL_GOOGLE_include_directive : require
#include "scene_coverage.glsl"

layout(location=0) in vec2 uv;
layout(location=1) flat in uint owner;
#ifdef DOMIRO_BUILTIN_VERTEX_COLOR
layout(location=3) in float vertexBaseAlpha;
#endif
#ifndef DOMIRO_ALPHA_DEPTH_PREPASS
layout(location=0) out uint triangleId;
#endif
#ifdef DOMIRO_GODOT_SHADER
#include "scene_config.glsl"
layout(location=2) in vec2 uv2;
#include "godot_uniforms.glsl"
#include "godot_fragment.glsl"
#endif

void main() {
#ifdef DOMIRO_BUILTIN_VERTEX_COLOR
    bool blendPick = material.alphaCutoffPad.z != 0.0;
    if (material.alphaCutoffPad.x >= 0.0 || blendPick) {
        float alpha = sample_base_map(uv).a;
        if (material.alphaCutoffPad.y != 0.0) alpha *= vertexBaseAlpha;
        if (material_mask_rejected(alpha) || (blendPick && !(material.baseFactor.a * alpha > 0.0))) discard;
    }
#else
    if (material.alphaCutoffPad.x >= 0.0 && material_mask_rejected(sample_base_map(uv).a)) discard;
#endif
#ifdef DOMIRO_GODOT_SHADER
    float alpha = domiro_godot_fragment(uv, uv2, gl_FrontFacing).a;
#ifdef DOMIRO_ALPHA_DEPTH_PREPASS
    if (!(alpha >= 0.99)) discard;
#else
    if (!(alpha > 0.0)) discard;
#endif
#endif
#ifndef DOMIRO_ALPHA_DEPTH_PREPASS
    triangleId = owner;
#endif
}
