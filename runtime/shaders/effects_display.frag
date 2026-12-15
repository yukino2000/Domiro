#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef MULTISAMPLE_INPUT
layout(set=0, binding=0) uniform sampler2DMS sceneColors;
#else
layout(set=0, binding=0) uniform sampler2D sceneColors;
#endif
#ifdef AGX_VIEW
#include "effects_agx.glsl"
#endif
layout(push_constant) uniform Display {
    int sampleCount;
    int outputMode; // 0: straight SRGB; 2: alpha ROI
    float exposure;
};
layout(location=0) out vec4 color;

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
#ifdef MULTISAMPLE_INPUT
    vec4 scene = vec4(0.0);
    for (int i = 0; i < sampleCount; ++i) scene += texelFetch(sceneColors, p, i);
    scene /= float(sampleCount);
#else
    vec4 scene = texelFetch(sceneColors, p, 0);
#endif
    float alpha = floor(clamp(scene.a, 0.0, 1.0) * 255.0 + 0.5) / 255.0;
    if (outputMode == 2) {
        color = vec4(alpha, 0.0, 0.0, 1.0);
        return;
    }
    if (alpha == 0.0) {
        color = vec4(0.0);
        return;
    }
    // Resolve coverage in premultiplied linear light, then apply the nonlinear
    // view transform to straight RGB. The SRGB attachment encodes offline output.
    vec3 rgb = (scene.rgb / scene.a) * exposure;
#ifdef AGX_VIEW
    rgb = applyAgx(rgb);
#endif
    color = vec4(rgb, alpha);
}
