// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <string_view>

namespace domiro::detail {

// Compiled after the version directive and optionally the authored vertex library.
inline constexpr std::string_view directional_shadow_depth_vertex = R"GLSL(
layout(location=5) in vec3 shadowClipPosition;
layout(location=2) in vec2 texCoord;
layout(location=3) in vec2 bakeCoord;
out vec2 shadowUv, shadowUv2;
out float vertexBaseAlpha;
void main() {
    gl_Position = vec4(shadowClipPosition, 1.0);
    shadowUv = texCoord;
    shadowUv2 = bakeCoord;
    vertexBaseAlpha = godotMesh0.a;
#ifdef DOMIRO_GODOT_VERTEX
    // The shared dispatcher updates UV/UV2 using the render camera. LightFit
    // already supplies the clip position of the displaced world-space caster.
    vec4 unusedClip = vec4(0.0);
    vec3 unusedNormal = vec3(0.0), viewPosition, worldPosition;
    godotVertex(shadowUv, shadowUv2, unusedClip, unusedNormal, viewPosition, worldPosition);
#endif
}
)GLSL";

// Compiled with the shared MASK fragment utility, after the version directive.
inline constexpr std::string_view directional_shadow_depth_body = R"GLSL(
in vec2 shadowUv, shadowUv2;
in float vertexBaseAlpha;
uniform sampler2D casterBaseMap;
uniform bool casterHasBase;
uniform vec4 casterMask; // cutoff, factor alpha, vertex color opt-in
#ifdef DOMIRO_GODOT_SHADER
uniform int godotShaderId;
#endif
void main() {
#ifdef DOMIRO_GODOT_SHADER
    if (godotShaderId != 0) godotFragment(godotShaderId, shadowUv, shadowUv2, gl_FrontFacing);
#endif
    if (casterMask.x >= 0.0) {
        float alpha = casterHasBase ? texture(casterBaseMap, shadowUv).a : 1.0;
        if (casterMask.z != 0.0) alpha *= vertexBaseAlpha;
        if (mask_cutout_rejected(casterMask.y, alpha, casterMask.x)) discard;
    }
}
)GLSL";

inline constexpr std::string_view directional_shadow_receiver_glsl = R"GLSL(
in vec3 shadowClip;
uniform sampler2DShadow directionalShadowMap;
uniform int directionalShadowLight; // -1 for no shadow map this frame.
uniform sampler2D directionalShadowRaw;
uniform vec4 shadowDepthSpan;
float directional_shadow_visibility() {
    vec3 samplePos = shadowClip * 0.5 + 0.5;
    if (any(lessThan(samplePos, vec3(0.0))) || any(greaterThan(samplePos, vec3(1.0)))) return 1.0;
    vec2 texel = 1.0 / vec2(textureSize(directionalShadowMap, 0));
    // Reverse Z: a small positive receiver bias complements the caster slope bias.
    float reference = min(samplePos.z + 0.000004, 1.0);
    float visibility = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            visibility += texture(directionalShadowMap, vec3(samplePos.xy + vec2(x, y) * texel, reference));
    return visibility / 9.0;
}
float directional_shadow_depth_separation() {
    vec3 at = shadowClip * 0.5 + 0.5;
    if (any(lessThan(at,vec3(0.0))) || any(greaterThan(at,vec3(1.0)))) return -1.0;
    float depth = textureLod(directionalShadowRaw,at.xy,0.0).r;
    if (!(depth > 0.0)) return -1.0;
    return abs(depth-at.z) * shadowDepthSpan.x;
}
)GLSL";

inline std::string directional_shadow_scene_source(std::string_view source, bool fragment) {
    const auto after_version = source.find('\n') + 1;
    std::string result(source.substr(0, after_version));
    result += "#define DOMIRO_DIRECTIONAL_SHADOW\n";
    if (fragment) result += directional_shadow_receiver_glsl;
    result += source.substr(after_version);
    return result;
}

} // namespace domiro::detail
