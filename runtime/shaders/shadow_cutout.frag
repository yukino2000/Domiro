#version 450
// SPDX-License-Identifier: MIT
#extension GL_GOOGLE_include_directive : require
#define DOMIRO_SPATIAL_SHADOW_PASS true
layout(location=0) in vec2 shadowUv;
layout(location=1) in vec2 shadowUv2;
#include "scene_config.glsl"
#include "godot_uniforms.glsl"
#include "godot_fragment.glsl"
void main() {
    // Only the authored discard side effect controls shadow depth writes.
    domiro_godot_fragment(shadowUv,shadowUv2,gl_FrontFacing);
}
