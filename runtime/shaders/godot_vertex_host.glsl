// SPDX-License-Identifier: MIT
layout(location=7) in vec3 localPosition;
layout(location=8) in vec3 localNormal;
#include "godot_uniforms.glsl"
#include "godot_vertex.glsl"
#ifdef DOMIRO_ALPHA_HASH
layout(location=15) out vec3 godotAlphaHashPosition;
#endif

vec4 godotLocalVertex(vec2 baseUv, vec2 bakeUv, out vec2 outUv, out vec2 outUv2,
                      out vec3 worldNormal, out vec3 viewPosition, out vec3 worldPosition) {
    vec3 p = localPosition, n = localNormal;
    mat4 view = godotViewMatrix();
    mat4 projection = godotProjectionMatrix();
    outUv = baseUv;
    outUv2 = bakeUv;
    vec4 position;
    bool writesPosition;
    domiro_godot_vertex(p,n,outUv,outUv2,draw.model,view,projection,position,writesPosition);
#ifdef DOMIRO_ALPHA_HASH
    godotAlphaHashPosition = p;
#endif
#ifdef DOMIRO_GODOT_POINT_SIZE
    gl_PointSize = isnan(domiro_point_size) ? 1.0 : clamp(domiro_point_size, 1.0, 64.0);
#endif
#ifdef DOMIRO_GODOT_MATRIX_WRITES
    viewPosition = (domiro_modelview_matrix * vec4(p,1.0)).xyz;
    worldPosition = (inverse(view) * vec4(viewPosition,1.0)).xyz;
    worldNormal = transpose(mat3(view)) * (domiro_modelview_normal_matrix * n);
    projection = domiro_projection_matrix;
#else
    worldPosition = (draw.model * vec4(p,1.0)).xyz;
    viewPosition = (view * vec4(worldPosition,1.0)).xyz;
    worldNormal = transpose(inverse(mat3(draw.model))) * n;
#endif
    vec4 rdClip = writesPosition ? position : projection * vec4(viewPosition,1.0);
    return vec4(rdClip.xy, 2.0 * rdClip.z - rdClip.w, rdClip.w);
}
