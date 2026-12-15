// SPDX-License-Identifier: MIT
// Godot 4.8 RD Mobile scene_forward_vertex_lights_inc.glsl and
// scene_forward_mobile.glsl (see THIRD_PARTY_NOTICES). Colors from Domiro's
// scene ABI use linear nonphysical energy; Godot multiplies by PI before BRDF.
void domiro_vertex_light_lobe(vec3 n, vec3 v, vec3 l, vec3 energy, float roughness,
    bool wrap, bool useSpecular, out vec3 diffuse, out vec3 specular) {
    float nl=clamp(dot(n,l),0.0,1.0);
    float width=1.0+roughness;
    diffuse=energy*(wrap ? (nl+roughness)/(width*width) : nl);
    specular=vec3(0.0);
    if (useSpecular && nl>0.0) {
        vec3 halfSum=v+l;
        float hn=length(halfSum);
        float nh=hn>0.0 ? clamp(dot(n,halfSum/hn),0.0,1.0) : 0.0;
        float r=1.2-roughness, r2=r*r;
        float shininess=2000.0*r*r2*r2;
        specular=energy*(pow(nh,shininess)*(shininess+2.0)*(nl/8.0));
    }
}

void domiro_vertex_lights(vec3 position, vec3 n, mat3 worldToView, float roughness,
    bool wrap, bool useSpecular, out vec4 diffuse, out vec4 specular) {
    float distanceToEye=length(position);
    vec3 v=distanceToEye>0.0 ? -position/distanceToEye : vec3(0.0);
    vec3 d=vec3(0.0), s=vec3(0.0), sunD=vec3(0.0), sunS=vec3(0.0);
    bool firstSun=false;
    float r=clamp(roughness,0.0,1.0);
    for (int i=0;i<DOMIRO_VERTEX_LIGHT_COUNT;++i) {
        vec4 energy=DOMIRO_VERTEX_LIGHT_ENERGY[i];
        if (energy.w<=0.0) continue;
        vec4 axis=DOMIRO_VERTEX_LIGHT_DIRECTION[i];
        vec3 l;
        float weight=1.0;
        if (axis.w==0.0) l=worldToView*axis.xyz;
        else {
            vec4 sphere=DOMIRO_VERTEX_LIGHT_RANGE[i];
            vec3 delta=sphere.xyz-position;
            float distance=length(delta);
            if (distance>=sphere.w) continue;
            l=distance>0.0 ? delta/distance : vec3(0.0);
            vec3 shape=DOMIRO_VERTEX_LIGHT_SHAPE[i].xyz;
            float q=distance/sphere.w;
            q*=q;
            float bound=1.0-q*q;
            weight=bound*bound*pow(max(distance,0.0001),-shape.x);
            if (axis.w==2.0) {
                float scos=max(dot(-l,worldToView*axis.xyz),shape.y);
                float rim=clamp((1.0-scos)/(1.0-shape.y),0.0001,1.0);
                weight*=1.0-pow(rim,shape.z);
            }
        }
        vec3 ld,ls;
        domiro_vertex_light_lobe(n,v,l,energy.rgb*weight,r,wrap,useSpecular,ld,ls);
        if (axis.w==0.0 && !firstSun) {
            sunD=ld;sunS=ls;firstSun=true;
        } else {
            d+=ld;s+=ls;
        }
    }
    // Match Mobile: retain the first directional light's share as a smooth
    // varying so the regular directional shadow map still resolves per pixel.
    float sd=dot(sunD,vec3(1.0)), ss=dot(sunS,vec3(1.0));
    diffuse=vec4(d+sunD,firstSun ? (dot(d,vec3(1.0))>0.0 ? sd / (dot(d,vec3(1.0))+sd) : 1.0) : 0.0);
    specular=vec4(s+sunS,firstSun ? (dot(s,vec3(1.0))>0.0 ? ss / (dot(s,vec3(1.0))+ss) : 1.0) : 0.0);
}
