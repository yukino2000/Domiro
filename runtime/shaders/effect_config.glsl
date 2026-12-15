#ifndef DOMIRO_EFFECT_CONFIG_GLSL
#define DOMIRO_EFFECT_CONFIG_GLSL
layout(set=1, binding=1, std140) uniform SceneEffects {
    vec4 temporalJitter; // GL NDC dx/dy; framebuffer width/height
    ivec4 effectFlags;   // directional light index (-1 disabled), motion stream enabled
    vec4 shadowDepthSpan;
};
#define directionalShadowLight effectFlags.x
#endif
