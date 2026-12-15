// SPDX-License-Identifier: MIT
// Godot 4.8 RC Mobile direct lighting, adapted from scene_forward_lights_inc.glsl
// and forward_mobile/scene_forward_mobile.glsl (see runtime/THIRD_PARTY_NOTICES).
// Intentionally GLSL 330 and 450, with no Vulkan bindings or scene globals.
#ifndef DOMIRO_GODOT_SPATIAL_LIGHTING_GLSL
#define DOMIRO_GODOT_SPATIAL_LIGHTING_GLSL

struct DomiroGodotSurface {
    vec3 albedo;
    vec3 emission;
    float alpha;
    float roughness;
    float metallic;
    float specular;
    vec3 geometricNormal;
    mat3 tangentFrame;
    float anisotropy;
    float coatAmount;
    float coatRoughness;
};

const int domiro_godot_lambert = 0;
const int domiro_godot_burley = 1;
const int domiro_godot_lambert_wrap = 2;
const int domiro_godot_diffuse_toon = 3;
const int domiro_godot_schlick_ggx = 0;
const int domiro_godot_specular_disabled = 1;
const int domiro_godot_specular_toon = 2;
const float domiro_godot_pi = 3.14159265358979323846;
// Defaults: directional light_specular=1; local light_specular=0.5, packed x2.
const float domiro_godot_directional_specular_amount = 1.0;

vec3 domiro_godot_light_color(vec3 sceneEnergy) {
    // Godot nonphysical directional, omni and spot energy use PI; this is
    // also what an authored light() sees (before distance and shadow factors).
    return sceneEnergy * domiro_godot_pi;
}

vec3 domiro_godot_surface_f0(DomiroGodotSurface surface) {
    vec3 f = mix(vec3(0.16 * surface.specular * surface.specular), surface.albedo, surface.metallic);
    vec3 coated = clamp(f*(f*(0.941892-0.263008*f)+0.346479)-0.0285998,0.0,1.0);
    return mix(f,coated,surface.coatAmount);
}

float domiro_godot_schlick(float u) {
    float m = 1.0 - u;
    float m2 = m * m;
    return m2 * m2 * m;
}

// Directions are normalized, in a single frame. lightColor is LIGHT_COLOR
// (already PI-scaled); attenuation is the receiver's visibility for this light.
// Zero angular radius, no indirect light, and the Mobile BRDF's unit DFG compensation.
void domiro_godot_direct(DomiroGodotSurface surface, vec3 N, vec3 V, vec3 L,
        vec3 lightColor, float attenuation, float distanceWeight, vec2 rim, vec3 backlight,
        int diffuseMode, int specularMode, inout vec3 diffuse, inout vec3 specular) {
    float ndl = min(dot(N, L), 1.0);
    float nl = max(ndl, 0.0);
    float nv = max(dot(N, V), 1e-4);
    float r = surface.roughness;
    // Mobile's rim is view-dependent and respects punctual falloff, but does
    // not use the light-normal dot product or the shadow comparison. Authored light() replaces it.
    if (rim.x != 0.0) {
        float edge=pow(max(1e-4,1.0-nv),max(0.0,(1.0-r)*16.0));
        diffuse += lightColor * (edge * rim.x * distanceWeight) * mix(vec3(1.0),surface.albedo,rim.y);
    }
    vec3 energy = lightColor * attenuation;
    vec3 H = V + L;
    float h2 = dot(H, H);
    // Degenerate opposite directions have no unique halfway vector.
    H = h2 > 0.0 ? H * inversesqrt(h2) : vec3(0.0);
    float lh = clamp(dot(L, H), 0.0, 1.0);
    vec2 coat = sceneCoatDirect(surface.geometricNormal,V,L,surface.coatAmount,surface.coatRoughness);
    specular += energy * coat.x * domiro_godot_directional_specular_amount;
    energy *= coat.y;

    if (surface.metallic < 1.0) {
        float term = nl;
        if (diffuseMode == domiro_godot_burley) {
            float fd90Minus1 = 2.0 * lh * lh * r - 0.5;
            term *= (1.0 + fd90Minus1 * domiro_godot_schlick(nv)) *
                    (1.0 + fd90Minus1 * domiro_godot_schlick(nl));
        } else if (diffuseMode == domiro_godot_lambert_wrap) {
            term = max(0.0, (ndl + r) / ((1.0 + r) * (1.0 + r)));
        } else if (diffuseMode == domiro_godot_diffuse_toon) {
            term = smoothstep(-r, max(r, 0.01), ndl);
        }
        diffuse += energy * (term / domiro_godot_pi);
        // Backlight uses the selected diffuse curve's complement, including
        // shadow visibility but not the upper coat's substrate attenuation.
        diffuse += (lightColor * attenuation) * ((1.0-term)/domiro_godot_pi) * backlight;
    }

    // The upstream direct specular path deliberately skips roughness == 0.
    if (r <= 0.0) return;
    if (specularMode == domiro_godot_specular_toon) {
        float mid = (1.0 - r) * (1.0 - r);
        float rv = dot(-reflect(L, N), V);
        float intensity = smoothstep(mid - r * 0.5, mid + r * 0.5, rv) * mid;
        // Godot writes toon highlights to diffuse before the albedo/metallic modulate.
        diffuse += energy * (intensity * domiro_godot_directional_specular_amount);
    } else if (specularMode == domiro_godot_schlick_ggx && nl > 0.0) {
        float nh = clamp(dot(N, H), 0.0, 1.0);
        float alpha = r * r;
        float a = nh * alpha;
        // max protects the exact mirror-angle denominator at subnormal roughness.
        float k = alpha / max(1.0 - nh * nh + a * a, 1e-30);
        float d = k * k / domiro_godot_pi;
        float g = 0.5 / mix(2.0 * nl * nv, nl + nv, alpha);
        if (surface.anisotropy != 0.0 && dot(surface.tangentFrame[0],surface.tangentFrame[0]) > 0.0) {
            d = sceneAnisotropicDV(surface.tangentFrame,surface.anisotropy,r,V,L,H,nv,nl);
            g = 1.0;
        }
        vec3 f0 = domiro_godot_surface_f0(surface);
        float f90 = clamp(dot(f0, vec3(50.0 * 0.33)), surface.metallic, 1.0);
        vec3 f = f0 + (f90 - f0) * domiro_godot_schlick(lh);
        specular += energy * f * (nl * d * g * domiro_godot_directional_specular_amount);
    }
}

// Godot Mobile's environment split sum (Lazarov 2013). `specular_disabled`
// gates the direct-light BRDF, not this reflection term.
vec3 domiro_godot_environment_brdf(DomiroGodotSurface surface, float nv, int diffuseMode) {
    if (diffuseMode == domiro_godot_diffuse_toon)
        return surface.specular * surface.metallic * surface.albedo * 2.0;
    vec3 f0 = domiro_godot_surface_f0(surface);
    vec4 p = clamp(surface.roughness, 0.0, 1.0) * vec4(-1.0, -0.0275, -0.572, 0.022)
             + vec4(1.0, 0.0425, 1.04, -0.04);
    float a004 = min(p.x * p.x, exp2(-9.28 * nv)) * p.x + p.y;
    vec2 env = vec2(-1.04, 1.04) * a004 + p.zw;
    return env.x * f0 + env.y * clamp(50.0 * f0.g, surface.metallic, 1.0);
}

vec3 domiro_godot_finish(DomiroGodotSurface surface, vec3 diffuse, vec3 specular) {
    return surface.emission + diffuse * surface.albedo * (1.0 - surface.metallic) + specular;
}
#endif
