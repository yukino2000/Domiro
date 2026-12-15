#version 450
// SPDX-License-Identifier: MIT
#extension GL_GOOGLE_include_directive : require
#define DOMIRO_GODOT_VERTEX
#define DOMIRO_SHADOW_CAPTURE
#define DOMIRO_SPATIAL_SHADOW_PASS (draw.pass != 0)
#include "scene_config.glsl"
#include "godot_vertex_host.glsl"
layout(location=2) in vec2 baseUv;
layout(location=3) in vec2 bakeUv;
layout(location=0) flat out vec3 worldPosition;
void main() {
    vec2 uv, uv2;
    vec3 normal, viewPosition;
    godotLocalVertex(baseUv,bakeUv,uv,uv2,normal,viewPosition,worldPosition);
    ivec2 cell=ivec2(gl_VertexIndex % draw.captureWidth,gl_VertexIndex / draw.captureWidth);
    vec2 ndc=(vec2(cell)+0.5)*2.0/vec2(draw.captureWidth,draw.captureHeight)-1.0;
    gl_Position=vec4(ndc,0.0,1.0);
    gl_PointSize=1.0;
}
