// SPDX-License-Identifier: MIT
#ifndef DOMIRO_SCENE_MATERIAL_GLSL
#define DOMIRO_SCENE_MATERIAL_GLSL

layout(std140, set=0, binding=1) uniform MaterialBlock {
    vec4 baseFactor;
    vec4 outlineStyle; // unlit linear RGB, world-space width
    vec4 inkStyle; // unlit linear RGB, viewport-pixel width
    ivec4 controls; // hasBase, hasBake, toonCount, fragmentCount
    vec4 alphaCutoffPad; // cutoff (-1 disables), use painted COLOR, opt-in blend pick
    vec4 toonBands[8]; // minDot, then RGB
    vec4 fragmentRows[16]; // opcode, then operand indices or linear RGB
    vec4 surfaceStyle; // normal-map strength, anisotropy, substrate roughness, coat amount
    vec4 surfaceFlowCoat; // UV-space flow XY, coat roughness, visibility-only shadow receiver
    vec4 transmissionTint; // Linear RGB, amount.
    vec4 transmissionParams; // Absorption depth, boost.
    ivec4 diffuseMode; // 0 legacy, 1 UV2, 2 spatial grid; xyz dimensions in yzw
    vec4 diffuseMin, diffuseMax;
} material;

#endif
