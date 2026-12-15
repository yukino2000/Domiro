#include "effect_config.glsl"
layout(location=6) in vec4 temporalPreviousClip;
layout(location=6) out vec4 temporalOldClip;
vec4 temporal_position(vec4 clip, bool outline) {
    temporalOldClip = effectFlags.y != 0 && !outline ? temporalPreviousClip : clip;
    clip.xy += temporalJitter.xy * clip.w;
    return clip;
}
