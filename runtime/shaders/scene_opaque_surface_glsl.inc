// SPDX-License-Identifier: MIT
// Generated from scene_opaque_surface.glsl by embed-scene-surface.ts.
#pragma once
#include <string_view>
namespace domiro::detail {
inline constexpr std::string_view scene_opaque_surface_glsl = R"GLSL(
// SPDX-License-Identifier: MIT
// Shader-visible Forward+ normal/roughness payload. Domiro uses FP16 storage
// rather than Godot's private best-fit UNORM8 encoding and dynamic-object bit.
vec4 godotPackOpaqueSurface(vec3 normalView, float roughness) {
    float len2 = dot(normalView, normalView);
    vec3 n = len2 > 0.0 ? normalView * inversesqrt(len2) : vec3(0.0, 0.0, 1.0);
    return vec4(n * 0.5 + 0.5, clamp(roughness, 0.0, 1.0) * (127.0 / 255.0));
}
)GLSL";
}
