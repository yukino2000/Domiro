// SPDX-License-Identifier: MIT
#version 450
// Display-referred UNORM texels; mirror premultiply, canvas_restore_straight
// and canvas_over, including preservation of untouched low-alpha pixels.
layout(set=0,binding=0) uniform sampler2D source;
layout(set=0,binding=4) uniform sampler2D original;
layout(push_constant) uniform Operation { int mode; } op;
layout(location=0) out vec4 result;

uvec4 pixel(sampler2D image) {
    return uvec4(round(texelFetch(image,ivec2(gl_FragCoord.xy),0)*255.0));
}
uvec4 premultiply(uvec4 p) {
    return uvec4((p.rgb*p.a+127u)/255u,p.a);
}
uvec4 compose(uvec4 p) {
    if (op.mode==0) return premultiply(p);
    if (p.a==255u) return p;
    if (op.mode==1) {
        uvec4 base=pixel(original);
        if (p==premultiply(base)) return base;
    } else {
        uvec4 base=pixel(original);
        if (p.a==0u) return base;
        uint weight=base.a*(255u-p.a);
        uint alpha=p.a+(weight+127u)/255u;
        uvec3 sum=p.rgb*255u+(base.rgb*weight+127u)/255u;
        return uvec4(min((sum+alpha/2u)/alpha,uvec3(255u)),alpha);
    }
    if (p.a==0u) return uvec4(0u);
    return uvec4(min((p.rgb*255u+p.a/2u)/p.a,uvec3(255u)),p.a);
}
void main() {
    result=vec4(compose(pixel(source)))/255.0;
}
