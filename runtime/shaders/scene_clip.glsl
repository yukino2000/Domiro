// SPDX-License-Identifier: MIT
#ifndef DOMIRO_SCENE_CLIP_GLSL
#define DOMIRO_SCENE_CLIP_GLSL

// The scene and outline displacement use GL clip coordinates and reverse Z.
// Keep a positive Vulkan viewport; preserve W for perspective interpolation.
vec4 scene_vulkan_clip(vec4 clip) {
    return vec4(clip.x, -clip.y, 0.5 * clip.z + 0.5 * clip.w, clip.w);
}

#endif
