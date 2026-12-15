// SPDX-License-Identifier: MIT
#version 450
#extension GL_GOOGLE_include_directive : require
#define DOMIRO_FOG_SET 0
#include "fog_integrate.glsl"
#ifdef DOMIRO_FOG_MSAA
layout(input_attachment_index=0, set=0, binding=2) uniform subpassInputMS scene_depth;
#else
layout(input_attachment_index=0, set=0, binding=2) uniform subpassInput scene_depth;
#endif
layout(location=0) out vec4 color;

void main() {
#ifdef DOMIRO_FOG_MSAA
    float depth = subpassLoad(scene_depth,gl_SampleID).r;
#else
    float depth = subpassLoad(scene_depth).r;
#endif
    if (depth <= 0.0 && fog.illumination_background.w == 0.0) discard;
    vec4 medium = fog_integrate(depth);
    color = vec4(medium.rgb, 1.0 - medium.a);
}
