// SPDX-License-Identifier: MIT
// Wrapped octahedral projection, as used by Godot RD (see THIRD_PARTY_NOTICES).
const int skyEnvironmentLayers = 8; // Also vulkan_sky.cpp: environment_layers.
const float skyEnvironmentPi = 3.14159265358979323846;

vec2 skyEnvironmentOct(vec3 direction, vec2 border) {
    float l1 = dot(abs(direction), vec3(1.0));
    if (l1 == 0.0) return vec2(0.5);
    vec3 n = direction / l1;
    vec2 s = mix(vec2(-1.0), vec2(1.0), greaterThanEqual(n.xy, vec2(0.0)));
    vec2 oct = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * s;
    return (oct * 0.5 + 0.5) * border.y + border.x;
}

vec3 skyEnvironmentDirection(vec2 uv, float scale) {
    uv = (uv - 0.5) * (2.0 / scale);
    vec2 mirrored = step(vec2(1.0), abs(uv));
    uv = 2.0 * clamp(uv, -1.0, 1.0) - uv;
    uv = mix(uv, -uv, mirrored.yx);
    vec3 n = vec3(uv, 1.0 - abs(uv.x) - abs(uv.y));
    vec2 s = mix(vec2(-1.0), vec2(1.0), greaterThanEqual(n.xy, vec2(0.0)));
    n.xy -= max(-n.z, 0.0) * s;
    return normalize(n);
}

vec2 skyEnvironmentBorder(float tileSize) {
    // Two mirrored texels on each side, including within each vertical tile.
    float padding = 2.0 / tileSize;
    return vec2(padding, 1.0 - 2.0 * padding);
}
