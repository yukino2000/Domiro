// SPDX-License-Identifier: MIT
#version 450
layout(set=0,binding=0) uniform sampler2DMS opaque_depth;
layout(set=0,binding=1) uniform sampler2DMS opaque_surface;
layout(location=0) out vec4 normal_roughness;

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    // Reverse Z: preserve the first sample on ties. Do not average the
    // encoded normal or select the roughness from a different surface.
    int selected = 0;
    float nearest_depth = texelFetch(opaque_depth, pixel, 0).r;
    for (int i = 1; i < textureSamples(opaque_depth); ++i) {
        float depth = texelFetch(opaque_depth, pixel, i).r;
        if (depth > nearest_depth) {
            nearest_depth = depth;
            selected = i;
        }
    }
    normal_roughness = texelFetch(opaque_surface, pixel, selected);
}
