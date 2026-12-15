// SPDX-License-Identifier: MIT
// Generated from local_shadow.glsl by embed-scene-surface.ts.
#pragma once
#include <string_view>
namespace domiro::detail {
inline constexpr std::string_view local_shadow_glsl = R"GLSL(
// SPDX-License-Identifier: MIT
#ifndef DOMIRO_LOCAL_SHADOW_GLSL
#define DOMIRO_LOCAL_SHADOW_GLSL

#if defined(DOMIRO_LOCAL_SHADOWS) || defined(DOMIRO_LOCAL_SHADOW_DEPTH)
#ifdef VULKAN
layout(std140, set=4, binding=1) uniform DomiroLocalShadowBlock {
    vec4 originWorld[8];
    vec4 originView[8];
    vec4 params[8];
    vec4 axes[24];
    vec4 viewToWorld[3];
} domiroLocalShadow;
#define domiroLocalOriginView domiroLocalShadow.originView
#define domiroLocalParams domiroLocalShadow.params
#define domiroLocalAxes domiroLocalShadow.axes
#define domiroLocalViewToWorld domiroLocalShadow.viewToWorld
#else
uniform vec4 domiroLocalOriginView[8];
uniform vec4 domiroLocalParams[8];
uniform vec4 domiroLocalAxes[24];
uniform vec4 domiroLocalViewToWorld[3];
#endif

// Right, up, forward for +X, -X, +Y, -Y, +Z, -Z, or the Spot cone.
mat3 domiroLocalShadowBasis(int slot, int face) {
    if (face < 0) return mat3(domiroLocalAxes[3*slot].xyz, domiroLocalAxes[3*slot+1].xyz, domiroLocalAxes[3*slot+2].xyz);
    if (face == 0) return mat3(0,0,1, 0,1,0, 1,0,0);
    if (face == 1) return mat3(0,0,-1, 0,1,0, -1,0,0);
    if (face == 2) return mat3(1,0,0, 0,0,1, 0,1,0);
    if (face == 3) return mat3(-1,0,0, 0,0,1, 0,-1,0);
    if (face == 4) return mat3(-1,0,0, 0,1,0, 0,0,1);
    return mat3(1,0,0, 0,1,0, 0,0,-1);
}

#ifdef DOMIRO_LOCAL_SHADOW_DEPTH
vec4 domiro_local_shadow_caster_clip(vec3 worldPosition) {
    int slot = draw.localShadowSlot;
    mat3 basis = domiroLocalShadowBasis(slot, draw.localShadowFace);
    vec3 p = (worldPosition - domiroLocalShadow.originWorld[slot].xyz) * basis;
    vec4 params = domiroLocalParams[slot];
    return vec4(p.xy * params.w, params.y + params.z * p.z, p.z);
}
#endif

#ifdef DOMIRO_LOCAL_SHADOWS
#ifdef VULKAN
layout(set=4, binding=0) uniform sampler2D domiroLocalShadowAtlas;
#define domiroLocalShadowReceiver draw.localShadowReceiver
#else
uniform sampler2D domiroLocalShadowAtlas;
uniform int domiroLocalShadowReceiver;
#endif

const int domiroLocalTileSize = 512;
vec3 domiroLocalWorldDirection(vec3 direction) {
    return mat3(domiroLocalViewToWorld[0].xyz, domiroLocalViewToWorld[1].xyz,
        domiroLocalViewToWorld[2].xyz) * direction;
}
struct DomiroLocalSample {
    ivec2 tile, pixel;
    vec3 worldRay;
    mat3 basis;
    float forwardDepth, radialFactor;
    vec3 projection;
};
bool domiroLocalSample(int slot, vec3 viewPosition, out DomiroLocalSample samplePoint) {
    if (domiroLocalShadowReceiver == 0 || slot < 0 || slot >= 8) return false;
    vec4 params = domiroLocalParams[slot];
    if (params.x == 0.0) return false;
    vec4 origin = domiroLocalOriginView[slot];
    vec3 viewRay = viewPosition - origin.xyz;
    float fraction = length(viewRay / origin.w);
    if (!(fraction > 0.0 && fraction < 1.0)) return false;
    vec3 worldRay = domiroLocalWorldDirection(viewRay);
    // Only Spot has a custom basis; Omni ties use X, then Y, then Z.
    int face = -1;
    if (dot(domiroLocalAxes[3*slot+2].xyz, domiroLocalAxes[3*slot+2].xyz) == 0.0) {
        vec3 a = abs(worldRay);
        face = a.x >= a.y && a.x >= a.z ? (worldRay.x >= 0.0 ? 0 : 1) :
               a.y >= a.z ? (worldRay.y >= 0.0 ? 2 : 3) : (worldRay.z >= 0.0 ? 4 : 5);
    }
    mat3 basis = domiroLocalShadowBasis(slot, face);
    vec3 p = worldRay * basis;
    if (!(p.z > 0.0) || (face < 0 && p.z / origin.w <= fraction * domiroLocalAxes[3*slot+2].w)) return false;
    float z = params.z + params.y / p.z;
    vec2 ndc = p.xy * (params.w / p.z);
    if (z > 1.0 || any(greaterThan(abs(ndc), vec2(1.0)))) return false;
    int columns = textureSize(domiroLocalShadowAtlas, 0).x / domiroLocalTileSize;
    int tileIndex = int(params.x) - 1 + max(face, 0);
    samplePoint.tile = ivec2(tileIndex % columns, tileIndex / columns) * domiroLocalTileSize;
    samplePoint.pixel = clamp(ivec2((ndc * 0.5 + 0.5) * float(domiroLocalTileSize)),
        ivec2(0), ivec2(domiroLocalTileSize - 1));
    samplePoint.worldRay = worldRay;
    samplePoint.basis = basis;
    samplePoint.forwardDepth = p.z;
    samplePoint.radialFactor = fraction / (p.z / origin.w);
    samplePoint.projection = params.yzw;
    return true;
}
float domiroLocalFetch(DomiroLocalSample samplePoint, ivec2 pixel) {
    return texelFetch(domiroLocalShadowAtlas, samplePoint.tile + pixel, 0).r;
}
float domiro_local_shadow_depth_separation(int sceneLightSlot, vec3 viewPosition) {
    DomiroLocalSample p;
    if (!domiroLocalSample(sceneLightSlot, viewPosition, p)) return -1.0;
    float z = domiroLocalFetch(p, p.pixel);
    if (z <= 0.0) return -1.0;
    float casterForward = p.projection.x / (z - p.projection.y);
    return max(p.forwardDepth - casterForward, 0.0) * p.radialFactor;
}
float domiro_local_shadow_visibility(int sceneLightSlot, vec3 viewPosition) {
    // Receiver-plane PCF: compare at the texel ray, not at the center ray's
    // depth. This avoids self-shadow on slanted surfaces without moving the
    // stored caster (its true depth is also consumed by thin transmission).
    vec3 viewNormal = cross(dFdx(viewPosition), dFdy(viewPosition));
    DomiroLocalSample p;
    if (!domiroLocalSample(sceneLightSlot, viewPosition, p)) return 1.0;
    vec3 normal = domiroLocalWorldDirection(viewNormal) * p.basis;
    vec3 receiver = p.worldRay * p.basis;
    float plane = dot(normal, receiver);
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
        ivec2 pixel = clamp(p.pixel + ivec2(x, y), ivec2(0), ivec2(domiroLocalTileSize - 1));
        float z = domiroLocalFetch(p, pixel);
        vec2 xy = ((vec2(pixel) + 0.5) * (2.0 / float(domiroLocalTileSize)) - 1.0) / p.projection.z;
        float denom = dot(normal, vec3(xy, 1.0));
        float forward = p.forwardDepth;
        if (denom != 0.0) {
            float onPlane = plane / denom;
            if (onPlane > 0.98 * forward && onPlane < 1.02 * forward) forward = onPlane;
        }
        float caster = p.projection.x / (z - p.projection.y);
        sum += (z <= 0.0 || caster >= forward * 0.9995) ? 1.0 : 0.0;
    }
    return sum / 9.0;
}
#endif
#endif
#endif
)GLSL";
}
