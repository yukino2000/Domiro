layout(set=0, binding=1) uniform sampler3D agxLut;
#include "effects_agx_constants.glsl"
vec3 applyAgx(vec3 scene) {
    vec3 wide = vec3(dot(agxMatrixR, scene), dot(agxMatrixG, scene), dot(agxMatrixB, scene));
    vec3 logCoord = clamp((log2(max(wide, vec3(exp2(agxMinEv)))) - agxMinEv) / agxEvSpan, 0.0, 1.0);
    int edge = textureSize(agxLut, 0).x - 1;
    vec3 p = logCoord * float(edge);
    ivec3 lo = min(ivec3(p), ivec3(edge - 1));
    vec3 f = p - vec3(lo);
    // Tetrahedral interpolation on the shared 57^3 OCIO LUT (R varies fastest).
    int a = f.x >= f.y ? (f.x >= f.z ? 0 : 2) : (f.y >= f.z ? 1 : 2);
    int c = f.x < f.y ? (f.x < f.z ? 0 : 2) : (f.y < f.z ? 1 : 2);
    if (a == c) c = 2;
    int b = 3 - a - c;
    ivec3 hi = lo + ivec3(1);
    ivec3 first = lo; first[a]++;
    ivec3 second = hi; second[c]--;
    vec3 code = texelFetch(agxLut, lo, 0).rgb * (1.0 - f[a])
              + texelFetch(agxLut, first, 0).rgb * (f[a] - f[b])
              + texelFetch(agxLut, second, 0).rgb * (f[b] - f[c])
              + texelFetch(agxLut, hi, 0).rgb * f[c];
    return pow(clamp(code, 0.0, 1.0), vec3(2.4));
}
