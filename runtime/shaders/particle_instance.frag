// SPDX-License-Identifier: MIT
#version 450
#ifdef DOMIRO_PARTICLE_FOG
#extension GL_GOOGLE_include_directive : require
#define DOMIRO_FOG_SET 1
#include "fog_integrate.glsl"
#endif
layout(location=0) flat in vec4 rgba;
layout(location=0) out vec4 color;
void main() {
    if (!(rgba.a > 0.0)) discard;
#ifdef DOMIRO_PARTICLE_FOG
    vec4 medium = fog_integrate(gl_FragCoord.z);
    color = vec4(rgba.a * (medium.rgb + medium.a * rgba.rgb), rgba.a);
#else
    color = vec4(rgba.rgb * rgba.a, rgba.a);
#endif
}
