// SPDX-License-Identifier: MIT
#version 450
#extension GL_GOOGLE_include_directive : require
/* DOMIRO_PARTICLE_DEFINES */
layout(local_size_x = 64) in;

struct Particle {
    mat4 transform;
    vec4 velocity_active;
    vec4 color;
    vec4 custom;
    vec4 userdata[6];
    uvec4 lifecycle; // birth tick, emission number, initialized, reserved
};
layout(std430, set = 0, binding = 0) buffer State { Particle particles[]; };
layout(std140, set = 0, binding = 1) uniform Values { uvec4 domiroUniformBits[16]; };
#include "godot_uniform_access.glsl"

struct ParticleField {
    vec4 position_shape; // xyz world position; w = 0 for sphere, 1 for box
    vec4 axis_x, axis_y, axis_z; // attractors store strength, attenuation and directionality in w
    vec4 half_extents;
};
layout(std140, set = 0, binding = 2) uniform Fields {
    vec4 settings; // collider count, particle radius, attractor count
    ParticleField colliders[32];
    ParticleField attractors[32];
    vec4 emitter_axes[3];
    vec4 emitter_ratio;
};

const uint DOMIRO_EMIT_POSITION = 1u;
const uint DOMIRO_EMIT_ROT_SCALE = 2u;
const uint DOMIRO_EMIT_VELOCITY = 4u;
const uint DOMIRO_EMIT_COLOR = 8u;
const uint DOMIRO_EMIT_CUSTOM = 16u;
struct Emission {
    mat4 transform;
    vec3 velocity;
    uint flags;
    vec4 color, custom;
};
layout(std430, set = 0, binding = 3) buffer SourceEmission {
    int count;
    Emission data[];
} incoming;
layout(std430, set = 0, binding = 4) buffer TargetEmission {
    int count;
    Emission data[];
} outgoing;

layout(push_constant) uniform Step {
    uvec4 step; // absolute tick, lifetime ticks, amount, flags
    vec4 position; // xyz emission origin, w sampled compositor time
    uvec4 seed; // random seed, outgoing capacity, has incoming queue, model-collider mask
    vec4 joint_axes[3]; // xyz composed emitter basis, w world velocity components
} host;

mat4 domiro_transform;
vec3 domiro_velocity;
vec4 domiro_color, domiro_custom, domiro_userdata[6];
bool domiro_active, domiro_restart;
bool domiro_restart_position, domiro_restart_rot_scale, domiro_restart_velocity;
bool domiro_restart_color, domiro_restart_custom;
float domiro_mass, domiro_time, domiro_delta, domiro_lifetime;
uint domiro_index, domiro_number, domiro_seed;
mat4 domiro_emission_transform;
vec3 domiro_emitter_velocity;
bool domiro_collided;
vec3 domiro_collision_normal;
float domiro_collision_depth;
vec3 domiro_attractor_force;

bool domiro_emit_subparticle(mat4 transform, vec3 velocity, vec4 color, vec4 custom, uint flags) {
    if (host.seed.y == 0u) return false;
    int index = atomicAdd(outgoing.count, 1);
    if (index >= int(host.seed.y)) {
        atomicAdd(outgoing.count, -1);
        return false;
    }
    outgoing.data[index] = Emission(transform, velocity, flags, color, custom);
    return true;
}

/* DOMIRO_PARTICLE_GLOBALS */
void domiro_start() {
    /* DOMIRO_PARTICLE_START */
}
void domiro_process() {
    /* DOMIRO_PARTICLE_PROCESS */
}

vec3 domiro_contact_direction(vec3 v, float magnitude) {
    return magnitude > 0.0 ? v / magnitude : vec3(0.0);
}

vec3 domiro_force_direction(vec3 v) {
    float magnitude = length(v);
    return magnitude < 0.001 ? vec3(0.0) : v / magnitude;
}

void domiro_sample_attractors() {
    // Godot 4.8 RD particles.glsl: the legacy disable_force define does not
    // gate this read-only input. The authored process(), not the host, applies it.
    domiro_attractor_force = vec3(0.0);
    uint count = uint(settings.z);
    for (uint i = 0u; i < count; ++i) {
        ParticleField a = attractors[i];
        vec3 rel = domiro_transform[3].xyz - a.position_shape.xyz;
        vec3 local = rel * mat3(a.axis_x.xyz, a.axis_y.xyz, a.axis_z.xyz);
        float distance;
        if (a.position_shape.w == 0.0) {
            distance = length(local) / a.half_extents.x;
        } else {
            vec3 d = abs(local / a.half_extents.xyz);
            distance = max(d.x, max(d.y, d.z));
        }
        if (distance > 1.0) continue;
        // Constant falloff includes the surface; avoid undefined GLSL pow(0,0).
        float amount = a.axis_y.w == 0.0 ? 1.0 : pow(max(0.0, 1.0 - distance), a.axis_y.w);
        vec3 dir = domiro_force_direction(mix(domiro_force_direction(rel), a.axis_z.xyz, a.axis_z.w));
        domiro_attractor_force -= domiro_mass * amount * dir * a.axis_x.w;
    }
}

#include "particle_model_collision.glsl"

void domiro_add_contact(vec3 n, float depth) {
    if (domiro_collided) {
        vec3 combined = domiro_collision_normal * domiro_collision_depth;
        combined += n * max(0.0, depth - dot(n, combined));
        domiro_collision_depth = length(combined);
        domiro_collision_normal = domiro_contact_direction(combined, domiro_collision_depth);
    } else {
        domiro_collided = true;
        domiro_collision_normal = n;
        domiro_collision_depth = depth;
    }
}

void domiro_collide() {
    // Godot 4.8 RD particles.glsl: test after start()/velocity integration,
    // then combine ordered contacts before process(). Never move the particle here.
    uint count = uint(settings.x);
    float radius = settings.y;
#ifdef DOMIRO_COLLISION_USE_SCALE
    radius *= dot(vec3(length(domiro_transform[0].xyz), length(domiro_transform[1].xyz),
                       length(domiro_transform[2].xyz)), vec3(1.0 / 3.0));
#endif
    for (uint i = 0u; i < count; ++i) {
        vec4 position_shape = colliders[i].position_shape;
        vec3 rel = domiro_transform[3].xyz - position_shape.xyz;
        vec3 n;
        float depth;
        if (position_shape.w == 0.0) {
            float distance = length(rel);
            n = domiro_contact_direction(rel, distance);
            depth = (radius + colliders[i].half_extents.x) - distance;
        } else {
            mat3 basis = mat3(colliders[i].axis_x.xyz, colliders[i].axis_y.xyz, colliders[i].axis_z.xyz);
            vec3 local = rel * basis;
            vec3 h = colliders[i].half_extents.xyz;
            vec3 to_face = h - abs(local);
            if (any(lessThan(to_face, vec3(0.0)))) {
                vec3 offset = local - clamp(local, -h, h);
                float distance = length(offset);
                n = domiro_contact_direction(offset, distance);
                depth = radius - distance;
            } else {
                n = vec3(0.0);
                int axis = to_face.x < to_face.y && to_face.x < to_face.z ? 0 :
                    (to_face.y < to_face.x && to_face.y < to_face.z ? 1 : 2);
                n[axis] = sign(local[axis]);
                depth = radius + to_face[axis];
            }
            n = basis * n;
        }
        if (!(depth >= -0.001)) continue;
        domiro_add_contact(n,depth);
    }
    uint models=host.seed.w;
    while (models!=0u) {
        uint slot=uint(findLSB(models));
        models&=models-1u;
        vec3 n;
        float depth;
        if (mesh_contact(slot,domiro_transform[3].xyz,domiro_velocity,radius,n,depth))
            domiro_add_contact(n,depth);
    }
}

void main() {
    domiro_index = gl_GlobalInvocationID.x;
    if (domiro_index >= host.step.z) return;
    const uint tick = host.step.x;
    const uint life = host.step.y;
    const uint phase = tick % life;
    const uint cycle = tick / life;
    const bool clear = (host.step.w & 4u) != 0u;
    const bool emit = (host.step.w & 1u) != 0u && ((host.step.w & 2u) == 0u || cycle == 0u);
    Particle old;
    if (!clear) old = particles[domiro_index];
    const bool alive = !clear && old.lifecycle.z != 0u && old.velocity_active.w == 1.0 &&
        tick - old.lifecycle.x < life;
    // Children consume the current tick's queue only into inactive slots.
    int emission = -1;
    if (!alive && host.seed.z != 0u) emission = atomicAdd(incoming.count, -1) - 1;
    domiro_restart = emission >= 0 || (emit && phase == (domiro_index * life) / host.step.z);
    if (!domiro_restart && !alive) {
        if (clear) {
            particles[domiro_index].lifecycle = uvec4(0);
            particles[domiro_index].velocity_active = vec4(0);
        } else {
            particles[domiro_index].velocity_active.w = 0.0;
        }
        return;
    }
    domiro_active = true;
    const bool attached = (host.step.w & 8u) != 0u;
    const vec4 origin = vec4(host.position.xyz, 1.0);
    domiro_emission_transform = attached
        ? mat4(vec4(host.joint_axes[0].xyz, 0.0), vec4(host.joint_axes[1].xyz, 0.0),
               vec4(host.joint_axes[2].xyz, 0.0), origin)
        : mat4(emitter_axes[0],emitter_axes[1],emitter_axes[2],origin);
    domiro_emitter_velocity = attached
        ? vec3(host.joint_axes[0].w,host.joint_axes[1].w,host.joint_axes[2].w) : vec3(0.0);
    domiro_delta = tick == 0u ? 0.0 : 1.0 / 60.0;
    domiro_time = host.position.w;
    domiro_lifetime = float(life) / 60.0;
    domiro_seed = host.seed.x;
    domiro_mass = 1.0;
    uint birth;
    if (domiro_restart) {
        birth = tick;
        domiro_number = (cycle & 0xffffu) * host.step.z + domiro_index;
        if (emission < 0 && !clear && old.lifecycle.z != 0u) {
            // Ordinary restart flags request authored initialization; they do not clear the slot.
            domiro_transform = old.transform;
            domiro_velocity = old.velocity_active.xyz;
            domiro_color = old.color;
            domiro_custom = old.custom;
            domiro_userdata = old.userdata;
#ifndef DOMIRO_DISABLE_VELOCITY
            if (old.velocity_active.w == 1.0) domiro_transform[3].xyz += domiro_velocity * domiro_delta;
#endif
        } else {
            domiro_transform = mat4(1.0);
            domiro_velocity = vec3(0.0);
            domiro_color = vec4(1.0);
            domiro_custom = vec4(0.0);
            for (int i=0; i<6; ++i) domiro_userdata[i] = vec4(0.0);
        }
        uint inherited = 0u;
        if (emission >= 0) {
            Emission input_record = incoming.data[emission];
            inherited = input_record.flags;
            if ((inherited & DOMIRO_EMIT_POSITION) != 0u) domiro_transform[3] = input_record.transform[3];
            if ((inherited & DOMIRO_EMIT_ROT_SCALE) != 0u) {
                domiro_transform[0] = input_record.transform[0];
                domiro_transform[1] = input_record.transform[1];
                domiro_transform[2] = input_record.transform[2];
            }
            if ((inherited & DOMIRO_EMIT_VELOCITY) != 0u) domiro_velocity = input_record.velocity;
            if ((inherited & DOMIRO_EMIT_COLOR) != 0u) domiro_color = input_record.color;
            if ((inherited & DOMIRO_EMIT_CUSTOM) != 0u) domiro_custom = input_record.custom;
        }
        domiro_restart_position = (inherited & DOMIRO_EMIT_POSITION) == 0u;
        domiro_restart_rot_scale = (inherited & DOMIRO_EMIT_ROT_SCALE) == 0u;
        domiro_restart_velocity = (inherited & DOMIRO_EMIT_VELOCITY) == 0u;
        domiro_restart_color = (inherited & DOMIRO_EMIT_COLOR) == 0u;
        domiro_restart_custom = (inherited & DOMIRO_EMIT_CUSTOM) == 0u;
        domiro_start();
    } else {
        birth = old.lifecycle.x;
        domiro_number = old.lifecycle.y;
        domiro_transform = old.transform;
        domiro_velocity = old.velocity_active.xyz;
        domiro_color = old.color;
        domiro_custom = old.custom;
        domiro_userdata = old.userdata;
#ifndef DOMIRO_DISABLE_VELOCITY
        // Godot integrates the prior velocity before process(); new births do not advance here.
        domiro_transform[3].xyz += domiro_velocity * domiro_delta;
#endif
    }
    if (domiro_active) {
        domiro_sample_attractors();
        domiro_collided = false;
        domiro_collision_normal = vec3(0.0);
        domiro_collision_depth = 0.0;
        domiro_collide();
        domiro_process();
    }
    particles[domiro_index] = Particle(domiro_transform, vec4(domiro_velocity, float(domiro_active)),
        domiro_color, domiro_custom, domiro_userdata, uvec4(birth, domiro_number, 1u, 0u));
}
