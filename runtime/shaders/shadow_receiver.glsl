#include "effect_config.glsl"
layout(location=5) in vec3 shadowClip;
layout(set=1, binding=0) uniform sampler2DShadow directionalShadowMap;
layout(set=1, binding=2) uniform sampler2D directionalShadowRaw;
float directional_shadow_visibility() {
    // The depth-only pass has a positive-height viewport with its own light-space Y.
    vec3 samplePos = shadowClip * 0.5 + 0.5;
    if (any(lessThan(samplePos, vec3(0.0))) || any(greaterThan(samplePos, vec3(1.0)))) return 1.0;
    vec2 texel = 1.0 / vec2(textureSize(directionalShadowMap, 0));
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
