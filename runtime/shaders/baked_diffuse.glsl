// SPDX-License-Identifier: MIT
// Decode each RGBE tap before filtering. Interpolating encoded exponents is invalid.
vec3 giTexel(ivec2 p) {
    vec4 raw = round(texelFetch(bakeMap,p,0)*255.0);
    return raw.a == 0.0 ? vec3(0.0) : raw.rgb * exp2(raw.a-136.0);
}
vec3 giLightmap(vec2 uv) {
    ivec2 last = textureSize(bakeMap,0)-1;
    vec2 p = clamp(uv*vec2(last+1)-0.5,vec2(0.0),vec2(last));
    ivec2 a=ivec2(floor(p)), b=min(a+1,last);
    vec2 t=fract(p);
    return mix(mix(giTexel(a),giTexel(ivec2(b.x,a.y)),t.x),
        mix(giTexel(ivec2(a.x,b.y)),giTexel(b),t.x),t.y);
}
vec3 giProbe(ivec3 p, ivec3 dims, vec3 normal) {
    vec3 cosine=normal*normal;
    int col=p.x+dims.x*p.y, row=p.z*6;
    vec3 x=giTexel(ivec2(col,row+(normal.x<0.0?1:0)));
    vec3 y=giTexel(ivec2(col,row+(normal.y<0.0?3:2)));
    vec3 z=giTexel(ivec2(col,row+(normal.z<0.0?5:4)));
    return x*cosine.x+y*cosine.y+z*cosine.z;
}
vec3 giVolume(vec3 normal,vec3 worldPosition) {
    vec3 q=(worldPosition-material.diffuseMin.xyz)/(material.diffuseMax.xyz-material.diffuseMin.xyz);
    if (any(lessThan(q,vec3(0.0))) || any(greaterThan(q,vec3(1.0)))) return vec3(0.0);
    ivec3 dims=material.diffuseMode.yzw;
    vec3 p=q*vec3(dims-1);
    ivec3 a=ivec3(floor(p)), b=min(a+1,dims-1);
    vec3 t=fract(p);
    return mix(
      mix(mix(giProbe(a,dims,normal),giProbe(ivec3(b.x,a.y,a.z),dims,normal),t.x),
          mix(giProbe(ivec3(a.x,b.y,a.z),dims,normal),giProbe(ivec3(b.xy,a.z),dims,normal),t.x),t.y),
      mix(mix(giProbe(ivec3(a.xy,b.z),dims,normal),giProbe(ivec3(b.x,a.y,b.z),dims,normal),t.x),
          mix(giProbe(ivec3(a.x,b.y,b.z),dims,normal),giProbe(b,dims,normal),t.x),t.y),t.z);
}
