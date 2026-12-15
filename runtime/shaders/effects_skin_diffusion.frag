// SPDX-License-Identifier: MIT
// 11-sample RGB skin profile: Godot 4.8 RD subsurface_scattering.glsl,
// Copyright (c) 2014-present Godot Engine contributors (MIT).
#version 450
layout(set=0,binding=0) uniform sampler2D signal_image;
layout(set=0,binding=1) uniform sampler2D scene_depth;
layout(set=0,binding=2) uniform sampler2D opaque_signal;
layout(push_constant) uniform SkinCamera { float z_near, z_far, unit_size, perspective; } camera;
layout(location=0) out vec4 result;

const vec4 kernel[] = vec4[](
    vec4(0.560479,0.669086,0.784728,0.0),
    vec4(0.0771802,0.113491,0.0793803,0.08),
    vec4(0.0821904,0.0358608,0.0209261,0.32),
    vec4(0.03639,0.0130999,0.00643685,0.72),
    vec4(0.0192831,0.00282018,0.00084214,1.28),
    vec4(0.00471691,0.000184771,0.0000507565,2.0));

float view_depth(ivec2 p) {
    float z = texelFetch(scene_depth,p,0).r;
    float n=camera.z_near, f=camera.z_far;
    return camera.perspective != 0.0 ? n / (z+(1.0-z)*n/f) : mix(f,n,z);
}

// Explicit masked bilinear interpolation: an ordinary opaque or background
// texel is never a contributor, even at a fractional sample near its edge.
bool tap(vec2 position, ivec2 size, float depth, out vec3 signal) {
    ivec2 first=ivec2(floor(position));
    vec2 ratio=fract(position);
    float coverage=0.0;
    signal=vec3(0.0);
    for(int y=0;y<2;++y) for(int x=0;x<2;++x) {
        ivec2 p=first+ivec2(x,y);
        if(any(lessThan(p,ivec2(0)))||any(greaterThanEqual(p,size))) continue;
        vec4 value=texelFetch(signal_image,p,0);
        if(value.a>=-0.001) continue;
        float range=max(depth*0.015,0.005);
        float w=(x==0?1.0-ratio.x:ratio.x)*(y==0?1.0-ratio.y:ratio.y);
        w*=1.0-smoothstep(range*0.5,range,abs(view_depth(p)-depth));
        coverage+=w;
        signal+=value.rgb*w;
    }
    if(coverage<=0.001) return false;
    signal/=coverage;
    return true;
}

void main() {
    ivec2 p=ivec2(gl_FragCoord.xy);
    vec4 original=texelFetch(opaque_signal,p,0);
    if(original.a>=-0.001) {
#ifdef DOMIRO_SKIN_VERTICAL
        discard; // Preserve exact non-skin color and alpha on the loaded target.
#else
        result=vec4(0.0);
        return;
#endif
    }
    ivec2 size=textureSize(signal_image,0);
    float depth=view_depth(p);
    float unit=camera.unit_size/(camera.perspective!=0.0?depth:1.0);
    float step_uv=mix(0.05,unit,0.01)*(-original.a)/3.0;
#ifdef DOMIRO_SKIN_VERTICAL
    vec2 step=vec2(0.0,float(size.y)*step_uv);
#else
    vec2 step=vec2(float(size.x)*step_uv,0.0);
#endif
    vec3 center=texelFetch(signal_image,p,0).rgb;
    vec3 divisor=kernel[0].rgb;
    vec3 sum=center*divisor;
    for(int direction=-1;direction<=1;direction+=2) {
        for(int i=1;i<kernel.length();++i) {
            vec3 signal;
            if(!tap(vec2(p)+float(direction)*step*kernel[i].a,size,depth,signal)) break;
            sum+=signal*kernel[i].rgb;
            divisor+=kernel[i].rgb;
        }
    }
#ifdef DOMIRO_SKIN_VERTICAL
    result=vec4(sum/divisor-original.rgb,0.0); // Only replace diffuse; alpha is write-masked.
#else
    result=vec4(sum/divisor,original.a);
#endif
}
