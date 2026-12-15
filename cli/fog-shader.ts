// SPDX-License-Identifier: MIT
import fogGrid from '../runtime/shaders/fog_grid.glsl' with { type: 'text' };
import { shaderUniformAccess, type ShaderModeWrapper } from './render-shader';

export const fogShaderWrapper: ShaderModeWrapper = {
  stages: ['fog'],
  globals: ['compute'],
  resource(codegen, where) {
    const usesSdf = codegen.flags.usesSdf;
    if (typeof usesSdf !== 'boolean') throw Error(`${where}: missing fog SDF usage from the shader compiler`);
    return { stages: [{ backend: 'vk', name: 'compute', variant: 1, kind: 'comp',
      source: fogComputeSource(codegen.globals.compute ?? '', codegen.stages.fog!, usesSdf) }] };
  },
};

// The body and globals come only from the shared Godot compiler; the wrapper
// binds the declared fog stage to the device's view-aligned density field.
function fogComputeSource(globals: string, body: string, usesSdf: boolean): string {
  return `#version 450
${fogGrid}
layout(local_size_x=4, local_size_y=4, local_size_z=4) in;
layout(std430, set=0, binding=1) buffer FogCells { FogCell cells[]; } field;
layout(std140, set=0, binding=2) uniform FogVolume {
    vec4 position_shape;
    vec4 size;
    uvec4 domiroUniformBits[16];
    vec4 rotation; // unit, local-to-world XYZW
};
${shaderUniformAccess}
vec3 domiro_world_position, domiro_object_position, domiro_uvw, domiro_size;
vec3 domiro_albedo, domiro_emission;
float domiro_sdf, domiro_density, domiro_time;
${globals}
void domiro_fog_body() {
${body}
}
float fog_sdf(int shape, vec3 p, vec3 half_size) {
    if (shape == 0) {
        float k0 = length(p / half_size);
        float k1 = length(p / (half_size * half_size));
        return k1 > 0.0 ? k0 * (k0 - 1.0) / k1 : -min(half_size.x, min(half_size.y, half_size.z));
    }
    if (shape == 1) {
        vec2 c = normalize(vec2(1.0 / max(0.001, min(half_size.x, half_size.z) * 0.5), 1.0 / max(0.001, half_size.y)));
        return max(dot(c, vec2(length(p.xz), p.y - half_size.y)), -half_size.y - p.y);
    }
    if (shape == 2) {
        vec2 d = vec2(length(p.xz), abs(p.y)) - vec2(min(half_size.x, half_size.z), half_size.y);
        return min(max(d.x,d.y), 0.0) + length(max(d,0.0));
    }
    if (shape == 3) {
        vec3 q = abs(p) - half_size;
        return length(max(q,0.0)) + min(max(q.x,max(q.y,q.z)),0.0);
    }
    return -1.0;
}
vec3 fog_inverse_rotate(vec3 p) {
    vec3 q = -rotation.xyz;
    return p + 2.0 * cross(q, rotation.w * p + cross(q, p));
}
void main() {
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, fog.grid.xyz))) return;
    vec3 cell = (vec3(p) + 0.5) / vec3(fog.grid.xyz);
    float z = fog_distance(cell.z);
    vec3 ray = fog_screen_vector(cell.xy);
    domiro_world_position = fog.eye_near.xyz + z * fog.forward_perspective.xyz + ray * mix(1.0,z,fog.forward_perspective.w);
    domiro_object_position = position_shape.xyz;
    domiro_size = size.xyz;
    domiro_time = fog.far_time_frame.y;
    int shape = int(position_shape.w);
    vec3 local = domiro_world_position - domiro_object_position;
    vec3 half_size = 0.5 * domiro_size;
    if (shape < 4) {
        if (any(notEqual(rotation.xyz, vec3(0.0)))) local = fog_inverse_rotate(local);
        if (any(greaterThan(abs(local),half_size))) return;
    }
    domiro_uvw = shape == 4 ? vec3(cell.xy,cell.z * cell.z) : clamp(local / domiro_size + 0.5,0.0,1.0);
    domiro_sdf = fog_sdf(shape, local, half_size);
    float mask = ${usesSdf ? '1.0' : '1.0 - smoothstep(-0.1,0.0,domiro_sdf)'};
    if (mask == 0.0) return;
    domiro_albedo = vec3(0.0);
    domiro_emission = vec3(0.0);
    domiro_density = 0.0;
    domiro_fog_body();
    if (isnan(domiro_density) || isinf(domiro_density) || any(isnan(domiro_albedo)) || any(isinf(domiro_albedo)) ||
        any(isnan(domiro_emission)) || any(isinf(domiro_emission))) return;
    float density = clamp(mask * domiro_density, -64.0, 64.0);
    if (abs(density) <= 0.001) return;
    uint i = fog_index(p);
    float positive = clamp(density,0.0,1.0);
    field.cells[i].scattering_density += vec4(clamp(domiro_albedo * positive, 0.0, 1.0), density);
    field.cells[i].emission.xyz += clamp(domiro_emission * positive,0.0,4.0);
}
`;
}
