// SPDX-License-Identifier: MIT
#ifndef DOMIRO_SCENE_COVERAGE_GLSL
#define DOMIRO_SCENE_COVERAGE_GLSL
#include "scene_material.glsl"

// Use an sRGB image view for RGB; the same view leaves alpha linear.
layout(set=0, binding=2) uniform sampler2D baseMap;

vec4 sample_base_map(vec2 baseUv) {
    return material.controls.x != 0 ? texture(baseMap, baseUv) : vec4(1.0);
}

bool material_mask_rejected(float sampledAlpha) {
    return material.alphaCutoffPad.x >= 0.0 && material.baseFactor.a * sampledAlpha < material.alphaCutoffPad.x;
}

#endif
