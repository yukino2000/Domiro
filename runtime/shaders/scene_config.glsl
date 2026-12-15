// SPDX-License-Identifier: MIT
#ifndef DOMIRO_SCENE_CONFIG_GLSL
#define DOMIRO_SCENE_CONFIG_GLSL

layout(std140, set=0, binding=0) uniform SceneBlock {
    vec4 lightDirection[8]; // world direction XYZ, 0 directional / 1 omni / 2 spot
    vec4 lightEnergy[8];
    vec4 outlineDelta[3]; // homogeneous GL clip directions for the three world axes
    ivec4 controls; // lightCount, unclipped scene radiance, world projection, compute view position
    vec4 cameraRows[5]; // CameraView::projection_rows() in the same order
    vec4 viewportTime; // physical width, height, Run seconds, reserved
    vec4 ambient; // solid irradiance RGB; signed sky intensity (negative = legacy authored spatial only)
    vec4 lightPositionRange[8]; // view-space position and world radius
    vec4 lightShape[8]; // distance decay, cosine half-angle, reciprocal spot exponent
    uvec4 cameraLayers;
} scene;

#ifndef DOMIRO_PARTICLE_MATERIAL_VERTEX
layout(push_constant) uniform DrawBlock {
    int pass;
#ifdef DOMIRO_SHADOW_CAPTURE
    layout(offset=4) int captureWidth;
    layout(offset=8) int captureHeight;
#endif
#ifdef DOMIRO_LOCAL_SHADOW_DEPTH
    layout(offset=4) int localShadowSlot;
    layout(offset=8) int localShadowFace;
#endif
#ifdef DOMIRO_LOCAL_SHADOWS
    layout(offset=12) int localShadowReceiver;
#endif
#if defined(DOMIRO_GODOT_VERTEX) || defined(DOMIRO_GODOT_FRAGMENT_MODEL)
    layout(offset=16) mat4 model;
#endif
#ifdef DOMIRO_GODOT_INSTANCE_CUSTOM
    layout(offset=80) vec4 instanceCustom;
#endif
} draw;
#endif

#ifdef DOMIRO_PARTICLE_FRAGMENT_MODEL
layout(location=9) flat in mat4 particleModel;
#define DOMIRO_SPATIAL_MODEL particleModel
#else
#define DOMIRO_SPATIAL_MODEL draw.model
#endif

#ifndef DOMIRO_SPATIAL_SHADOW_PASS
#define DOMIRO_SPATIAL_SHADOW_PASS false
#endif

const int passOutline = 1;
const int passFlat = 4;

vec4 scene_camera_position(vec4 position) {
    if (scene.controls.z == 0) return position;
    vec3 delta = position.xyz - scene.cameraRows[0].xyz;
    float depth = dot(delta, scene.cameraRows[3].xyz);
    return vec4(dot(delta, scene.cameraRows[1].xyz) / scene.cameraRows[1].w,
                dot(delta, scene.cameraRows[2].xyz) / scene.cameraRows[2].w,
                depth * scene.cameraRows[4].x + scene.cameraRows[4].y,
                scene.cameraRows[3].w != 0.0 ? depth : 1.0);
}

vec3 godotViewPosition(vec4 clip) {
    float depth = scene.cameraRows[3].w != 0.0 ? clip.w :
        (clip.z - scene.cameraRows[4].y) / scene.cameraRows[4].x;
    return vec3(clip.xy * vec2(scene.cameraRows[1].w, scene.cameraRows[2].w), -depth);
}

mat4 godotViewMatrix() {
    vec3 r = scene.cameraRows[1].xyz, u = scene.cameraRows[2].xyz, b = -scene.cameraRows[3].xyz;
    vec3 eye = scene.cameraRows[0].xyz;
    return mat4(vec4(r.x,u.x,b.x,0), vec4(r.y,u.y,b.y,0), vec4(r.z,u.z,b.z,0),
                vec4(-dot(r,eye),-dot(u,eye),-dot(b,eye),1));
}

mat4 godotProjectionMatrix() {
    // Godot RenderingDevice projection: reversed-Z in [0,w], Y up in shader space.
    float p = scene.cameraRows[3].w;
    return mat4(vec4(1.0/scene.cameraRows[1].w,0,0,0), vec4(0,1.0/scene.cameraRows[2].w,0,0),
                vec4(0,0,-(scene.cameraRows[4].x+p)*0.5,-p),
                vec4(0,0,(scene.cameraRows[4].y+1.0-p)*0.5,1.0-p));
}

int godotLightSlot(int index) {
    for (int slot=0;slot<scene.controls.x;++slot)
        if (scene.lightEnergy[slot].w>0.0 && index--==0) return slot;
    return 0;
}
const int passBlend = 2;

#endif
