// SPDX-License-Identifier: MIT
// Generated from scene_surface.glsl by embed-scene-surface.ts.
#pragma once
#include <string_view>
namespace domiro::detail {
inline constexpr std::string_view scene_surface_glsl = R"GLSL(
// SPDX-License-Identifier: MIT
// Godot Mobile normal reconstruction and anisotropic GGX/Smith terms.
// Domiro meshes carry UV and normals, not a baked tangent stream. Derive the
// triangle's UV basis from its rendered, perspective-correct view position.
mat3 sceneSurfaceFrame(vec3 position, vec2 uv, vec3 N) {
    vec3 dx = dFdx(position), dy = dFdy(position);
    vec2 ux = dFdx(uv), uy = dFdy(uv);
    float determinant = ux.x*uy.y - ux.y*uy.x;
    if (!(abs(determinant) > 1e-15)) return mat3(vec3(0), vec3(0), N);
    vec3 T = (dx*uy.y-dy*ux.y)*sign(determinant);
    vec3 B = (dy*ux.x-dx*uy.x)*sign(determinant);
    T -= N*dot(N,T);
    float t2 = dot(T,T);
    if (!(t2 > 1e-20)) return mat3(vec3(0), vec3(0), N);
    T *= inversesqrt(t2);
    vec3 crossT = cross(N,T);
    return mat3(T, crossT*(dot(crossT,B)<0.0 ? -1.0 : 1.0), N);
}

vec3 sceneMappedNormal(mat3 basis, vec2 encoded, float depth) {
    vec2 xy = encoded*2.0 - 1.0;
    vec3 tangentNormal = vec3(xy, sqrt(max(0.0, 1.0-dot(xy,xy))));
    vec3 result = mix(basis[2], basis*tangentNormal, depth);
    float s = dot(result,result);
    return s > 0.0 ? result*inversesqrt(s) : basis[2];
}

mat3 sceneAnisotropyFrame(mat3 frame, vec2 flow, vec3 N) {
    float largest = max(abs(flow.x),abs(flow.y));
    flow = largest > 0.0 ? normalize(flow/largest) : vec2(1,0);
    vec3 T = frame[0]*flow.x + frame[1]*flow.y;
    vec3 B = -frame[0]*flow.y + frame[1]*flow.x;
    return mat3(T,B,N);
}

float sceneAnisotropicDV(mat3 frame, float anisotropy, float roughness, vec3 V, vec3 L, vec3 H, float nv, float nl) {
    float alpha = roughness*roughness;
    float aspect = sqrt(1.0 - 0.9*clamp(anisotropy,-1.0,1.0));
    float ax = alpha/aspect, ay = alpha*aspect;
    float product = ax*ay;
    const float invPi = 0.3183098861837907;
    vec3 q = vec3(ay*dot(frame[0],H), ax*dot(frame[1],H), product*max(dot(frame[2],H),0.0));
    float d = product/max(dot(q,q), 1e-30);
    float lambdaV = nl*length(vec3(ax*dot(frame[0],V), ay*dot(frame[1],V), nv));
    float lambdaL = nv*length(vec3(ax*dot(frame[0],L), ay*dot(frame[1],L), nl));
    return invPi * product*d*d * (0.5/max(lambdaV+lambdaL, 1e-12));
}

// Standard/legacy materials keep their diffuse ramp. This optional dielectric
// highlight is an additional Godot anisotropic term (specular default 0.5).
float sceneAnisotropicHighlight(mat3 frame, float anisotropy, float roughness, vec3 V, vec3 L) {
    vec3 N = frame[2];
    float nl = dot(N,L), nv = max(dot(N,V), 0.0001);
    vec3 sum = L+V;
    float h2 = dot(sum,sum);
    if (!(nl > 0.0 && roughness > 0.0 && h2 > 0.0 && dot(frame[0],frame[0]) > 0.0)) return 0.0;
    vec3 H = sum*inversesqrt(h2);
    float m = 1.0-clamp(dot(L,H),0.0,1.0);
    float m2 = m*m;
    return (0.04 + 0.96*m2*m2*m) * nl * sceneAnisotropicDV(frame, anisotropy, roughness, V,L,H,nv,nl) * 3.14159265358979323846;
}

float sceneCoatFresnel(float cosAngle, float amount) {
    float m = 1.0-clamp(cosAngle,0.0,1.0), m2=m*m;
    return mix(0.04,1.0,m2*m2*m) * clamp(amount,0.0,1.0);
}

float sceneCoatAlpha(float roughness) { return mix(0.001,0.1,clamp(roughness,0.0,1.0)); }

// Godot Mobile: isotropic GGX coat with Kelemen visibility, on geometric N.
// Unlike the mapped/anisotropic substrate, the coat is a separate upper lobe.
vec2 sceneCoatDirect(vec3 N, vec3 V, vec3 L, float amount, float roughness) {
    if (amount <= 0.0) return vec2(0.0,1.0);
    float nl = max(dot(N,L),0.0);
    vec3 sum = L+V;
    float h2 = dot(sum,sum);
    if (!(nl>0.0 && h2>0.0)) return vec2(0.0,1.0);
    vec3 H = sum*inversesqrt(h2);
    float nh=clamp(dot(N,H),0.0,1.0), lh=clamp(dot(L,H),0.0,1.0);
    float a=sceneCoatAlpha(roughness), k=a/max(1.0-nh*nh+(a*nh)*(a*nh),1e-30);
    float fresnel = sceneCoatFresnel(lh,amount);
    return vec2(nl * fresnel * k*k * (0.25/(lh*lh+0.0001)) * 0.3183098861837907, 1.0-fresnel);
}

// Godot Forward+ generic (non-skin LUT) transmission. Receiver/caster separation
// is in world units. With no depth sample, Godot falls back to the material depth.
vec3 sceneSurfaceTransmission(vec4 tint, float absorptionDepth, float boost, float separation,
                              float attenuation, float ndotl, vec3 lightEnergy) {
    if (!(tint.a > 0.0 && absorptionDepth > 0.0 && attenuation > 0.0)) return vec3(0.0);
    float d = separation < 0.0 ? 8.25 : 8.25*abs(separation)/absorptionDepth;
    return exp(-d*d)*tint.rgb*tint.a*lightEnergy*attenuation*clamp(boost-min(ndotl,1.0),0.0,1.0);
}
)GLSL";
}
