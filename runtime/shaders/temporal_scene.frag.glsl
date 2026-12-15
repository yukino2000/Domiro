#include "effect_config.glsl"
layout(location=6) in vec4 temporalOldClip;
layout(location=1) out vec4 temporalMotionOut;
void temporal_coverage(bool blend, float alpha) {
    if (blend) {
        if (alpha == 0.0) discard;
        temporalMotionOut = vec4(0.0, 0.0, 0.0, -1.0);
        return;
    }
    vec2 oldNdc = temporalOldClip.xy / temporalOldClip.w;
    vec2 oldPixel = ((oldNdc + temporalJitter.xy) * vec2(0.5, -0.5) + 0.5) * temporalJitter.zw;
    float oldDepth = temporalOldClip.z / temporalOldClip.w * 0.5 + 0.5;
    if (!(temporalOldClip.w > 0.0)) oldDepth = -1.0;
    temporalMotionOut = vec4(oldPixel - gl_FragCoord.xy, oldDepth, 1.0 + gl_FragCoord.z);
}
