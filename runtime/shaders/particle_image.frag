// SPDX-License-Identifier: MIT
#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_coverage.glsl"

layout(location=1) in vec2 uv;
layout(location=7) flat in vec4 tint;
layout(location=0) out vec4 color;
#ifdef DOMIRO_TRANSLUCENT_FOG
#define DOMIRO_FOG_SET 3
#include "fog_integrate.glsl"
layout(early_fragment_tests) in;
#endif

void main() {
    vec4 image = sample_base_map(uv) * tint;
    if (!(image.a > 0.0)) discard;
#ifdef DOMIRO_TRANSLUCENT_FOG
    vec4 medium = fog_integrate(gl_FragCoord.z);
    image.rgb = medium.rgb + medium.a * image.rgb;
#endif
    color = vec4(image.rgb * image.a, image.a);
}
