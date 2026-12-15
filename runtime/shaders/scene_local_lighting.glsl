// SPDX-License-Identifier: MIT
// Godot Mobile's finite-radius distance and cone factors (scene_forward_lights_inc.glsl).
// Position and derived L use camera view space; stored direction uses world space.
vec3 sceneLightVector(int slot) {
    return scene.lightPositionRange[slot].xyz - authoredViewPosition;
}

vec3 sceneLightUnit(vec3 delta, float distance) {
    return distance > 0.0 ? delta / distance : vec3(0.0);
}

float sceneLocalAttenuation(int slot, vec3 lightVector, float distance) {
    float radius = scene.lightPositionRange[slot].w;
    if (distance >= radius) return 0.0;
    float q = distance / radius;
    q *= q;
    float falloff = 1.0 - q*q;
    vec3 shape = scene.lightShape[slot].xyz;
    float distanceWeight = falloff*falloff * pow(max(distance, 0.0001), -shape.x);
    if (scene.lightDirection[slot].w != 2.0) return distanceWeight;
    vec3 spotAxis = mat3(godotViewMatrix()) * scene.lightDirection[slot].xyz;
    float scos = max(dot(-lightVector, spotAxis), shape.y);
    float rim = clamp((1.0 - scos) / (1.0 - shape.y), 0.0001, 1.0);
    return distanceWeight * (1.0 - pow(rim, shape.z));
}
