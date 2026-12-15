// SPDX-License-Identifier: MIT
#pragma once
#include <string_view>

namespace domiro {
inline constexpr std::string_view mask_pick_vertex = R"GLSL(
layout(location=0) in vec4 position;
layout(location=2) in vec2 baseUv;
layout(location=3) in vec2 bakeUv;
out vec2 uv, uv2;
out float vertexBaseAlpha;
flat out uint owner;
void main() {
    gl_PointSize = 1.0;
    gl_Position = scene_camera_position(position);
    uv = baseUv;
    uv2 = bakeUv;
    vertexBaseAlpha = godotMesh0.a;
#ifdef DOMIRO_GODOT_VERTEX
    vec3 normal, viewPosition, worldPosition;
    godotVertex(uv,uv2,gl_Position,normal,viewPosition,worldPosition);
#endif
    owner = uint(gl_VertexID / 3) + 1u;
}
)GLSL";
inline constexpr std::string_view mask_pick_fragment = R"GLSL(
in vec2 uv, uv2;
in float vertexBaseAlpha;
flat in uint owner;
layout(location=0) out uint triangleId;
uniform sampler2D baseMap;
uniform bool hasBase;
uniform bool vertexColorAsAlbedo, alphaBlendPick;
uniform float baseAlpha, alphaCutoff;
#ifdef DOMIRO_GODOT_SHADER
uniform int godotShaderId;
#endif
void main() {
#ifdef DOMIRO_GODOT_FRAGMENT_DEPTH
    gl_FragDepth = gl_FragCoord.z;
#endif
#ifdef DOMIRO_GODOT_SHADER
    // An opaque authored wrapper returns alpha 1; only its discard can kill
    // the fragment. The same expression retains the existing ALPHA cutout.
    if (godotShaderId != 0 && !(godotFragment(godotShaderId, uv, uv2, gl_FrontFacing).a > 0.0)) discard;
#endif
    if (alphaCutoff >= 0.0 || alphaBlendPick) {
        float sampledAlpha = hasBase ? texture(baseMap, uv).a : 1.0;
        if (vertexColorAsAlbedo) sampledAlpha *= vertexBaseAlpha;
        if (alphaBlendPick && !(baseAlpha * sampledAlpha > 0.0)) discard;
        if (mask_cutout_rejected(baseAlpha, sampledAlpha, alphaCutoff)) discard;
    }
    triangleId = owner;
}
)GLSL";
}
