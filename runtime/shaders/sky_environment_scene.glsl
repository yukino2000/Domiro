// SPDX-License-Identifier: MIT
#include "sky_environment_oct.glsl"
layout(set=2, binding=0) uniform sampler2D skyEnvironment;
#ifdef DOMIRO_ROOM_REFLECTION
layout(set=2, binding=1) uniform sampler2D roomReflection;
layout(set=2, binding=2, std140) uniform RoomReflectionState { vec4 roomReflectionState; };
#endif

vec3 domiroSceneEnvironment(vec3 worldDirection, float layer) {
    vec2 uv = skyEnvironmentOct(worldDirection, skyEnvironmentBorder(float(textureSize(skyEnvironment, 0).x)));
    float first = floor(layer);
    float second = min(first + 1.0, float(skyEnvironmentLayers - 1));
    vec2 a = vec2(uv.x, (uv.y + first) / float(skyEnvironmentLayers));
    vec2 b = vec2(uv.x, (uv.y + second) / float(skyEnvironmentLayers));
    return mix(textureLod(skyEnvironment, a, 0.0).rgb, textureLod(skyEnvironment, b, 0.0).rgb, fract(layer));
}

bool domiroHasRoomReflection() {
#ifdef DOMIRO_ROOM_REFLECTION
    return roomReflectionState.x != 0.0;
#else
    return false;
#endif
}
vec3 domiroSceneReflection(vec3 worldDirection, float layer, float skyAmount) {
#ifdef DOMIRO_ROOM_REFLECTION
    if (domiroHasRoomReflection()) {
        vec2 uv = skyEnvironmentOct(worldDirection,skyEnvironmentBorder(float(textureSize(roomReflection, 0).x)));
        float first = floor(layer);
        float second = min(first+1.0,float(skyEnvironmentLayers-1));
        return mix(textureLod(roomReflection,vec2(uv.x,(uv.y+first)/float(skyEnvironmentLayers)),0.0).rgb,
                   textureLod(roomReflection,vec2(uv.x,(uv.y+second)/float(skyEnvironmentLayers)),0.0).rgb,fract(layer));
    }
#endif
    return skyAmount * domiroSceneEnvironment(worldDirection,layer);
}
