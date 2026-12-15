#version 450
// SPDX-License-Identifier: MIT
#extension GL_GOOGLE_include_directive : require
#include "scene_config.glsl"
#include "scene_coverage.glsl"

layout(location=0) in vec3 normal;
layout(location=1) in vec2 uv;
layout(location=2) in vec2 uv2;
layout(location=3) in vec3 inkDistance;
layout(location=4) flat in float inkEdges;
layout(location=8) in vec3 authoredViewPosition;
#ifndef DOMIRO_GODOT_SHADER
layout(location=13) in vec4 vertexBaseColor;
#endif
#include "scene_local_lighting.glsl"
#include "scene_surface.glsl"
layout(location=0) out vec4 color;
#ifdef DOMIRO_MSAA_OWNERS
layout(location=6) flat in uint sceneOwner;
layout(location=1) out uvec2 sceneOwnerDepth;
void record_scene_owner() {
    sceneOwnerDepth = uvec2(sceneOwner, floatBitsToUint(gl_FragCoord.z));
}
#endif
#ifdef DOMIRO_OPAQUE_SURFACE
#include "scene_opaque_surface.glsl"
layout(location=2) out vec4 godotOpaqueSurface;
#endif
// Baked irradiance is already linear; use a UNORM view.
layout(set=0, binding=3) uniform sampler2D bakeMap;
#ifndef DOMIRO_GODOT_SHADER
#include "baked_diffuse.glsl"
#endif
layout(set=0, binding=9) uniform sampler2D sceneNormalMap;
#ifdef DOMIRO_DIRECTIONAL_SHADOW
#include "shadow_receiver.glsl"
#endif
#ifdef DOMIRO_TEMPORAL_AA
#include "temporal_scene.frag.glsl"
#endif
#ifdef DOMIRO_TRANSLUCENT_FOG
#define DOMIRO_FOG_SET 3
#include "fog_integrate.glsl"
layout(early_fragment_tests) in;

vec4 scene_surface_color(vec3 rgb, float alpha) {
    // Alpha covers the surface, not the whole ray. The destination already
    // contains the fog behind this fragment (with its own front segment).
    if (alpha > 0.0) {
        vec4 medium = fog_integrate(gl_FragCoord.z);
        rgb = medium.rgb + medium.a * rgb;
    }
    return vec4(rgb * alpha, alpha);
}
#else
#define scene_surface_color(rgb, alpha) vec4((rgb) * (alpha), (alpha))
#endif
#ifdef DOMIRO_SKY_ENVIRONMENT
#include "sky_environment_scene.glsl"
#endif
#ifdef DOMIRO_LOCAL_SHADOWS
#include "local_shadow.glsl"
#endif
float sceneShadowVisibility(int slot, vec3 positionView) {
#ifdef DOMIRO_DIRECTIONAL_SHADOW
    if (slot == directionalShadowLight) return directional_shadow_visibility();
#endif
#ifdef DOMIRO_LOCAL_SHADOWS
    return domiro_local_shadow_visibility(slot,positionView);
#else
    return 1.0;
#endif
}
float sceneShadowVisibility(int slot) { return sceneShadowVisibility(slot,authoredViewPosition); }
float sceneShadowSeparation(int slot, vec3 positionView) {
#ifdef DOMIRO_DIRECTIONAL_SHADOW
    if (slot == directionalShadowLight) return directional_shadow_depth_separation();
#endif
#ifdef DOMIRO_LOCAL_SHADOWS
    return domiro_local_shadow_depth_separation(slot,positionView);
#else
    return -1.0;
#endif
}
float sceneShadowSeparation(int slot) { return sceneShadowSeparation(slot,authoredViewPosition); }
#ifdef DOMIRO_GODOT_SHADER
#include "godot_uniforms.glsl"
#ifdef DOMIRO_GODOT_SPATIAL_VIEW1
int domiroSceneLightCount() {
    int count = 0;
    for (int i=0; i<scene.controls.x; ++i) if (scene.lightEnergy[i].w>0.0) ++count;
    return count;
}
bool domiroSceneLightIsDirectional(int i) { return scene.lightDirection[godotLightSlot(i)].w == 0.0; }
vec4 domiroSceneLightSample(int i, vec3 positionView) {
    int slot = godotLightSlot(i);
    if (scene.lightDirection[slot].w == 0.0) return vec4(mat3(godotViewMatrix()) * scene.lightDirection[slot].xyz, 1.0);
    vec3 delta = scene.lightPositionRange[slot].xyz - positionView;
    float distance = length(delta);
    vec3 direction = sceneLightUnit(delta, distance);
    return vec4(direction, sceneLocalAttenuation(slot, direction, distance));
}
vec4 domiroSceneLightSample(int i) { return domiroSceneLightSample(i,authoredViewPosition); }
vec3 domiroSceneLightEnergy(int i) { return scene.lightEnergy[godotLightSlot(i)].xyz; }
float domiroSceneShadow(int i) { return sceneShadowVisibility(godotLightSlot(i)); }
float domiroSceneShadowSeparation(int i) { return sceneShadowSeparation(godotLightSlot(i)); }
float domiroSceneShadow(int i,vec3 positionView) { return sceneShadowVisibility(godotLightSlot(i),positionView); }
float domiroSceneShadowSeparation(int i,vec3 positionView) { return sceneShadowSeparation(godotLightSlot(i),positionView); }
#endif
#include "godot_fragment.glsl"
#endif


vec3 authoredRgb(vec3 base, vec3 direct, vec3 baked, vec3 n) {
    vec3 values[16];
    const vec3 limit = vec3(65536.0);
    for (int i = 0; i < material.controls.w; ++i) {
        vec4 row = material.fragmentRows[i];
        ivec3 ref = ivec3(row.yzw);
        vec3 value = vec3(0.0);
        switch (int(row.x)) { // FragmentOp tags; references point to earlier rows.
        case 0: value = base; break;
        case 1: value = min(direct, limit); break;
        case 2: value = baked; break;
        case 3: value = n; break;
        case 4: value = row.yzw; break;
        case 5: value = values[ref.x] + values[ref.y]; break;
        case 6: value = values[ref.x] * values[ref.y]; break;
        case 7: value = mix(values[ref.x], values[ref.y], clamp(values[ref.z], 0.0, 1.0)); break;
        case 8: value = clamp(values[ref.x], 0.0, 1.0); break;
        }
        values[i] = clamp(value, -limit, limit);
    }
    return values[material.controls.w - 1];
}

vec3 directBand(float ndotl) {
    if (material.controls.z == 0) return vec3(ndotl >= 0.70 ? 1.0 : ndotl >= 0.35 ? 0.65 : 0.30);
    ndotl = clamp(ndotl, -1.0, 1.0);
    vec3 band = material.toonBands[0].yzw;
    for (int i = 1; i < material.controls.z; ++i) {
        if (ndotl < material.toonBands[i].x) break;
        band = material.toonBands[i].yzw;
    }
    return band;
}

vec3 interiorInkRgb(vec3 rgb) {
    int edges = int(inkEdges);
    vec4 style = material.inkStyle;
    if (edges == 0 || style.w <= 0.0) return rgb;
    vec3 dist = inkDistance * gl_FragCoord.w;
    float closest = style.w + 1.0;
    if ((edges & 1) != 0) closest = min(closest, dist.x);
    if ((edges & 2) != 0) closest = min(closest, dist.y);
    if ((edges & 4) != 0) closest = min(closest, dist.z);
    return mix(rgb, style.rgb, clamp(style.w + 0.5 - closest, 0.0, 1.0));
}

vec3 flatRgb() {
    float light = dot(normalize(normal), vec3(-0.4, 0.3, 0.8660254038));
    vec3 srgb = (light >= 0.70 ? vec3(100, 192, 240) :
                 light >= 0.35 ? vec3(63, 125, 179) : vec3(37, 70, 111)) / 255.0;
    // Legacy flat triangles use a display-encoded palette. Feed the linear
    // attachment so ordinary resolve/coverage produces the same final bytes.
    return pow((srgb + 0.055) / 1.055, vec3(2.4));
}

void main() {
    if (draw.pass == passOutline || draw.pass == passFlat) {
        color = vec4(draw.pass == passOutline ? material.outlineStyle.rgb : flatRgb(), 1.0);
#ifdef DOMIRO_TEMPORAL_AA
        temporal_coverage(false, 1.0);
#endif
        return;
    }
    vec4 texel = sample_base_map(uv);
#ifndef DOMIRO_GODOT_SHADER
    if (material.alphaCutoffPad.y != 0.0) texel *= vertexBaseColor;
#endif
    if (material_mask_rejected(texel.a)) discard;
#ifdef DOMIRO_GODOT_SHADER
    // Authored spatial unshaded fragment code does not receive the Domiro
    // diffuse ramp or material-factor multiplication. Resolve/tone mapping
    // still works on linear radiance.
#ifdef DOMIRO_GODOT_SPATIAL_VIEW1
    mat4 viewMatrix = godotViewMatrix();
    vec4 authored_rgba = domiro_godot_view_fragment(uv, uv2, gl_FrontFacing, authoredViewPosition,
        mat3(viewMatrix)*normal, viewMatrix, godotProjectionMatrix());
#else
    vec4 authored_rgba = domiro_godot_fragment(uv, uv2, gl_FrontFacing);
#endif
    bool hdr = scene.controls.y != 0;
    bool shader_blend = draw.pass == passBlend;
    float shader_alpha = shader_blend ? clamp(authored_rgba.a, 0.0, 1.0) : 1.0;
#ifndef DOMIRO_GODOT_BLEND_ZERO_VISIBLE
    if (!(shader_alpha > 0.0)) discard;
#endif
#ifdef DOMIRO_GODOT_BLEND_STRAIGHT
    color = vec4(clamp(authored_rgba.rgb, vec3(hdr ? -65504.0 : 0.0), vec3(hdr ? 65504.0 : 1.0)), shader_alpha);
#else
    color = scene_surface_color(clamp(authored_rgba.rgb, vec3(hdr ? -65504.0 : 0.0), vec3(hdr ? 65504.0 : 1.0)), shader_alpha);
#endif
#ifdef DOMIRO_MSAA_OWNERS
    record_scene_owner();
#endif
#ifdef DOMIRO_SKIN_DIFFUSION
    // Preserve non-diffuse energy even on a clamped display-linear target.
    godotOpaqueSurface.rgb = color.rgb - clamp(authored_rgba.rgb - godotOpaqueSurface.rgb,
        vec3(hdr ? -65504.0 : 0.0), vec3(hdr ? 65504.0 : 1.0));
#endif
#ifdef DOMIRO_TEMPORAL_AA
    temporal_coverage(shader_blend, shader_alpha);
#endif
    return;
#endif
    if (material.surfaceFlowCoat.w != 0.0) {
        float alpha = 0.0;
        for (int i = 0; i < scene.controls.x; ++i)
            if (scene.lightEnergy[i].w > 0.0)
                alpha = max(alpha, 1.0 - sceneShadowVisibility(i));
        if (!(alpha > 0.0)) discard;
        color = scene_surface_color(vec3(0.0), alpha);
#ifdef DOMIRO_TEMPORAL_AA
        temporal_coverage(true, alpha);
#endif
        return;
    }
    vec4 base = material.baseFactor * texel;
    vec3 baked = material.controls.y != 0 ? texture(bakeMap, uv2).rgb : vec3(0.0);
    float len = length(normal);
    vec3 n = len > 0.0 ? normal / len : vec3(0.0);
    vec4 surfaceStyle = material.surfaceStyle;
    bool styled = len > 0.0 && (surfaceStyle.x>0.0 || surfaceStyle.y!=0.0 || surfaceStyle.w>0.0);
    mat3 viewBasis = mat3(godotViewMatrix());
    vec3 geometricNormal = viewBasis * n;
#ifndef DOMIRO_GODOT_SHADER
    if (material.diffuseMode.x == 1)
        baked = giLightmap(uv2);
    else if (material.diffuseMode.x == 2)
        baked = giVolume(n,scene.cameraRows[0].xyz+transpose(viewBasis)*authoredViewPosition);
#endif
    vec3 V = vec3(0.0,0.0,1.0);
    mat3 surfaceBasis;
    if (styled) {
        V = normalize(-authoredViewPosition);
        surfaceBasis = sceneSurfaceFrame(authoredViewPosition, uv, geometricNormal);
        if (surfaceStyle.x>0.0)
            n = transpose(viewBasis)*sceneMappedNormal(surfaceBasis,texture(sceneNormalMap,uv).rg,surfaceStyle.x);
        surfaceBasis = sceneAnisotropyFrame(surfaceBasis,material.surfaceFlowCoat.xy,viewBasis*n);
    }
#ifdef DOMIRO_OPAQUE_SURFACE
    godotOpaqueSurface = godotPackOpaqueSurface(viewBasis * n, surfaceStyle.z);
#endif
    vec3 specular = vec3(0.0);
    bool authored = material.controls.w != 0;
    vec3 irradiance = authored ? vec3(0.0) : baked;
    if (!authored) {
        irradiance += scene.ambient.rgb;
#ifdef DOMIRO_SKY_ENVIRONMENT
        if (scene.ambient.w > 0.0 && len > 0.0)
            irradiance += scene.ambient.w * domiroSceneEnvironment(n, float(skyEnvironmentLayers - 1));
#endif
    }
    for (int i = 0; i < scene.controls.x; ++i) {
        bool local = scene.lightDirection[i].w != 0.0;
        vec3 direction = scene.lightDirection[i].xyz;
        float attenuation = 1.0;
        if (local) {
            vec3 delta = sceneLightVector(i);
            float distance = length(delta);
            vec3 inView = sceneLightUnit(delta, distance);
            attenuation = sceneLocalAttenuation(i, inView, distance);
            direction = transpose(mat3(godotViewMatrix())) * inView;
        }
        vec3 energy = scene.lightEnergy[i].xyz * (attenuation*sceneShadowVisibility(i));
        vec2 coat = vec2(0.0,1.0);
        if (styled && (surfaceStyle.y != 0.0 || surfaceStyle.w > 0.0)) {
            vec3 L = viewBasis*direction;
            coat = sceneCoatDirect(geometricNormal,V,L,surfaceStyle.w,material.surfaceFlowCoat.z);
            float substrate = surfaceStyle.y != 0.0 ?
                sceneAnisotropicHighlight(surfaceBasis,surfaceStyle.y,surfaceStyle.z,V,L) : 0.0;
            specular += energy * (substrate*coat.y + 3.14159265358979323846*coat.x);
        }
        irradiance += energy * directBand(dot(n, direction)) * coat.y;
        if (material.transmissionTint.a>0.0 && attenuation>0.0)
            irradiance += sceneSurfaceTransmission(material.transmissionTint,material.transmissionParams.x,material.transmissionParams.y,
                sceneShadowSeparation(i),attenuation,dot(n,direction),scene.lightEnergy[i].xyz);
    }
    bool blend = draw.pass == passBlend;
    float alpha = blend ? base.a : 1.0;
    if (material.alphaCutoffPad.z != 0.0 && !(alpha > 0.0)) discard;
#ifdef DOMIRO_MSAA_OWNERS
    if (!(alpha > 0.0)) discard;
    record_scene_owner();
#endif
    vec3 rgb = authored ? authoredRgb(base.rgb, irradiance, baked, n) : base.rgb * min(irradiance, vec3(1.0e30));
    rgb += specular;
    // Standard clamps each material before blending; AgX receives finite HDR.
    bool radiance = scene.controls.y != 0;
    rgb = clamp(rgb, vec3(radiance ? -65504.0 : 0.0), vec3(radiance ? 65504.0 : 1.0));
    color = scene_surface_color(interiorInkRgb(rgb), alpha);
#ifdef DOMIRO_TEMPORAL_AA
    temporal_coverage(blend, alpha);
#endif
}
