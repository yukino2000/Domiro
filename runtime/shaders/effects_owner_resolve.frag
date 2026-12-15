// SPDX-License-Identifier: MIT
#version 450
layout(set=0,binding=0) uniform usampler2DMS owners;
layout(location=0) out uint owner;

void main() {
    ivec2 pixel=ivec2(gl_FragCoord.xy);
    uvec2 closest=uvec2(0);
    for (int i=0; i<textureSamples(owners); ++i) {
        uvec2 candidate=texelFetch(owners,pixel,i).rg;
        if (candidate.x!=0u && (closest.x==0u || candidate.y>closest.y))
            closest=candidate;
    }
    owner=closest.x;
}
