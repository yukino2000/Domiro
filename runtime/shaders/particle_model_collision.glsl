// SPDX-License-Identifier: MIT
// Binding 5 contains 16 seven-vec4 roots, followed by stackless BVH nodes and
// triangle vertices. Node escape/triangle offsets are exact integers encoded in w.
layout(std430, set=0, binding=5) readonly buffer ModelCollision { vec4 mesh_data[]; };

vec3 mesh_point(uint row, vec3 p) {
    vec4 q = vec4(p, 1.0);
    return vec3(dot(mesh_data[row],q),dot(mesh_data[row+1u],q),dot(mesh_data[row+2u],q));
}
vec3 mesh_segment(vec3 p, vec3 a, vec3 b) {
    vec3 edge = b-a;
    return a + edge * clamp(dot(p-a,edge)/max(dot(edge,edge),1e-30),0.0,1.0);
}

bool mesh_triangle(uint row, uint world, vec3 p, vec3 velocity, float radius, out vec3 n, out float depth) {
    vec3 a=mesh_point(world,mesh_data[row].xyz), b=mesh_point(world,mesh_data[row+1u].xyz),
         c=mesh_point(world,mesh_data[row+2u].xyz);
    vec3 face=cross(b-a,c-a);
    float face_size=length(face);
    if (!(face_size>1e-12)) return false;
    face/=face_size;
    vec3 nearest=p-face*dot(p-a,face);
    if (dot(cross(b-a,nearest-a),face)<0.0 || dot(cross(c-b,nearest-b),face)<0.0 ||
        dot(cross(a-c,nearest-c),face)<0.0) {
        nearest=mesh_segment(p,a,b);
        vec3 candidate=mesh_segment(p,b,c);
        if (dot(candidate-p,candidate-p)<dot(nearest-p,nearest-p)) nearest=candidate;
        candidate=mesh_segment(p,c,a);
        if (dot(candidate-p,candidate-p)<dot(nearest-p,nearest-p)) nearest=candidate;
    }
    vec3 delta=p-nearest;
    float distance=length(delta);
    depth=radius-distance;
    if (!(depth>=-0.001)) return false;
    n=distance>1e-7 ? delta/distance : (dot(face,velocity)>0.0 ? -face : face);
    return true;
}

bool mesh_contact(uint model, vec3 p, vec3 velocity, float radius, out vec3 normal, out float depth) {
    const uint root=model*7u;
    const uint end=uint(mesh_data[root].y);
    uint node=uint(mesh_data[root].x);
    if (node>=end) return false;
    const uint local=root+1u, world=root+4u;
    const vec3 center=mesh_point(local,p);
    const vec3 half_width=(radius+0.001)*vec3(length(mesh_data[local].xyz),
        length(mesh_data[local+1u].xyz),length(mesh_data[local+2u].xyz));
    bool hit=false;
    depth=-1.0;
    while (node<end) {
        const vec4 low=mesh_data[node], high=mesh_data[node+1u];
        if (any(lessThan(center+half_width,low.xyz)) || any(greaterThan(center-half_width,high.xyz))) {
            node=uint(low.w);
            continue;
        }
        if (high.w!=0.0) {
            vec3 n;
            float d;
            if (mesh_triangle(uint(high.w),world,p,velocity,radius,n,d) && d>depth) {
                normal=n;
                depth=d;
                hit=true;
            }
        }
        node+=2u;
    }
    return hit;
}
