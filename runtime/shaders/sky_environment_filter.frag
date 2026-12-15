// SPDX-License-Identifier: MIT
// Adapted from Godot 4.8 RC RD's octmap_roughness_raster.glsl.
#version 450
#extension GL_GOOGLE_include_directive : require
#include "sky_environment_oct.glsl"

layout(set=0, binding=0) uniform sampler2D skySource;
layout(push_constant) uniform Filter { vec2 sourceBorder; float tileSize; } filterState;
layout(location=0) out vec4 outputColor;

void main() {
    float tile = floor(gl_FragCoord.y / filterState.tileSize);
    vec2 uv = gl_FragCoord.xy / filterState.tileSize - vec2(0.0, tile);
    vec3 N = skyEnvironmentDirection(uv, skyEnvironmentBorder(filterState.tileSize).y);
    if (tile == 0.0) {
        outputColor = vec4(textureLod(skySource, skyEnvironmentOct(N, filterState.sourceBorder), 0.0).rgb, 1.0);
        return;
    }

    // Inverse of the material's sqrt(roughness) layer selection. At roughness 1
    // reflected L is uniform on the sphere, and normalized N.L gives diffuse
    // irradiance / PI. Do not substitute a box-filtered small mip for it.
    float t = tile / float(skyEnvironmentLayers - 1);
    float alpha = t * t * t * t;
    float alpha2 = alpha * alpha;
    vec3 tangent = normalize(cross(abs(N.y) < 0.999 ? vec3(0,1,0) : vec3(0,0,1), N));
    mat3 basis = mat3(tangent, cross(N, tangent), N);
    const uint samples = 64u;
    const float inverseUintRange = 2.3283064365386963e-10;
    float side = float(textureSize(skySource, 0).x);
    float texelSolidAngle = 4.0 * skyEnvironmentPi / (side * side);
    vec4 sum = vec4(0.0);
    for (uint i = 0; i < samples; ++i) {
        float x = float(i) / float(samples);
        float y = float(bitfieldReverse(i)) * inverseUintRange;
        float phi = 2.0 * skyEnvironmentPi * x;
        float cosTheta = sqrt((1.0-y) / (1.0 + (alpha2-1.0)*y));
        float sinTheta = sqrt(max(0.0, 1.0 - cosTheta*cosTheta));
        vec3 H = basis * vec3(vec2(cos(phi), sin(phi)) * sinTheta, cosTheta);
        vec3 L = 2.0 * cosTheta * H - N;
        float nl = clamp(dot(N, L), 0.0, 1.0);
        if (nl > 0.0) {
            float denom = max(1.0 - cosTheta*cosTheta + cosTheta*cosTheta*alpha2, 1e-8);
            float pdf = alpha2 / (4.0 * skyEnvironmentPi * denom*denom) + 1e-4;
            float sampleSolidAngle = 1.0 / (float(samples) * pdf + 1e-4);
            // Avoid using mips where the source's mirrored border becomes subtexel.
            float lod = clamp(0.5 * log2(sampleSolidAngle / texelSolidAngle), 0.0, 2.0);
            vec3 rgb = textureLod(skySource, skyEnvironmentOct(L, filterState.sourceBorder), lod).rgb;
            sum += vec4(rgb, 1.0) * nl;
        }
    }
    outputColor = vec4(sum.rgb / sum.a, 1.0);
}
