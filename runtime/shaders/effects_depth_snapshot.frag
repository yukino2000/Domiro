// SPDX-License-Identifier: MIT
#version 450
#ifdef MULTISAMPLE_INPUT
layout(set=0,binding=0) uniform sampler2DMS opaque_depth;
#else
layout(set=0,binding=0) uniform sampler2D opaque_depth;
#endif
layout(location=0) out float viewport_depth;

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
#ifdef MULTISAMPLE_INPUT
    // Reverse Z: max selects the nearest covered sample. All-clear stays zero.
    float nearest_depth = 0.0;
    for (int sample_index = 0; sample_index < textureSamples(opaque_depth); ++sample_index)
        nearest_depth = max(nearest_depth, texelFetch(opaque_depth, pixel, sample_index).r);
    viewport_depth = nearest_depth;
#else
    viewport_depth = texelFetch(opaque_depth, pixel, 0).r;
#endif
}
