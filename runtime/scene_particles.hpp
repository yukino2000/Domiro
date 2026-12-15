// SPDX-License-Identifier: MIT
#pragma once

#include "scene_shader.hpp"
#include "render.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

namespace domiro {
inline constexpr std::uint32_t particle_hz = 60;
inline constexpr std::uint32_t max_particle_emitters = 8;
inline constexpr std::uint32_t max_particles_per_emitter = 512;
inline constexpr std::uint32_t max_particle_lifetime_ticks = 3600;
inline constexpr std::uint32_t max_particle_colliders = 32;
inline constexpr std::uint32_t max_particle_attractors = 32;
inline constexpr float default_particle_collision_radius = .01f;
inline constexpr std::uint32_t max_particle_collision_models = 16;
inline constexpr std::uint32_t max_particle_collision_triangles = 16384;

struct ParticleModelSelection {
    std::string instance;
    bool deformed = false;
};
using ParticleModelAffine = std::array<double,12>;
inline constexpr ParticleModelAffine particle_identity{1,0,0,0,0,1,0,0,0,0,1,0};
struct ParticleCollisionModel {
    std::string instance;
    std::uint32_t first = 0, count = 0;
    bool deformed = false;
    ParticleModelAffine bind = particle_identity;
    std::shared_ptr<const std::vector<Triangle>> local;
};
struct ParticleCollisionPose {
    ParticleModelAffine world = particle_identity;
    bool active = true;
};

struct ParticleFieldBounds {
    enum class Shape { Sphere, Box };
    Shape shape{};
    Vec3 position{};
    std::array<float,4> rotation{0,0,0,1}; // XYZW, normalized
    Vec3 half_extents{}; // scale baked using Godot's shape-specific convention
};

struct ParticleAttractor {
    ParticleFieldBounds bounds;
    float strength = 1.f, attenuation = 1.f, directionality = 0.f;
};

inline constexpr unsigned max_particle_draw_meshes = 8, max_particle_mesh_triangles = 8192,
    max_particle_draw_triangles = 32768, max_particle_trail_ticks = 64;
struct ParticleDrawVertex {
    std::array<float,3> position, normal;
    std::array<float,2> uv, uv2;
};
struct ParticleDrawTriangle {
    std::uint32_t material;
    std::array<ParticleDrawVertex,3> vertices;
};
struct ParticleDrawMesh { std::vector<ParticleDrawTriangle> triangles; };
struct ParticleEmitterParams {
    std::array<float,4> rotation{0,0,0,1};
    std::array<float,3> scale{1,1,1};
    float amount_ratio = 1, interpolate_to_end = 0;
};
struct ParticleTrail { std::uint32_t ticks; float width; int material = -1; };
struct ParticleSource { std::string instance, mesh, joint; };
struct ParticleSourceFrame {
    std::array<std::array<float,3>,3> axes{};
    Vec3 origin{}, velocity{};
    bool active = false;
};

struct ParticleEmitter {
    std::string id;
    ShaderProgram program;
    Vec3 position{};
    float size = .1f;
    std::uint32_t amount = 0, lifetime_ticks = 0, seed = 1;
    bool emitting = true, one_shot = false;
    std::optional<float> collision_radius;
    std::vector<ParticleFieldBounds> colliders;
    std::vector<ParticleModelSelection> model_colliders;
    std::vector<ParticleAttractor> attractors;
    std::string sub_emitter;
    std::optional<ParticleEmitterParams> params;
    std::optional<ParticleTrail> trail;
    std::optional<ParticleSource> source;
    std::optional<ParticleSourceFrame> source_frame; // Committed world sample, never stored in scene bytes.
    int draw_mesh = -1, draw_image = -1;
};

inline bool valid_particle_field(const ParticleFieldBounds& collider) {
    const auto& p = collider.position;
    const auto& h = collider.half_extents;
    // Author extents and scale axes each lie in [.001,100] before baking.
    const auto valid_extent = [](float v) {
        constexpr float min_extent = .001f * .001f, max_extent = 100.f * 100.f;
        return v >= min_extent && v <= max_extent;
    };
    if (!(std::abs(p.x) <= 65536.f && std::abs(p.y) <= 65536.f && std::abs(p.z) <= 65536.f) ||
        !(valid_extent(h.x) && valid_extent(h.y) && valid_extent(h.z)))
        return false;
    switch (collider.shape) {
        case ParticleFieldBounds::Shape::Sphere: if (h.x != h.y || h.x != h.z) return false; break;
        case ParticleFieldBounds::Shape::Box: break;
        default: return false;
    }
    const auto [x,y,z,w] = collider.rotation;
    return std::abs(x*x + y*y + z*z + w*w - 1.f) <= 1.e-5f;
}

inline bool valid_particle_attractor(const ParticleAttractor& a) {
    return valid_particle_field(a.bounds) && a.strength >= -128.f && a.strength <= 128.f &&
        a.attenuation >= 0.f && a.attenuation <= 8.f && a.directionality >= 0.f && a.directionality <= 1.f;
}

inline bool particle_collision_program(const ShaderBytecode& code) {
    const auto abi = code.metadata.find("particle_collision");
    if (abi == code.metadata.end()) return false;
    if (abi->second != "1") throw std::invalid_argument("unsupported particle collision shader ABI");
    return true;
}

inline bool particle_model_collision_program(const ShaderBytecode& code) {
    const auto abi=code.metadata.find("particle_model_collision");
    if (abi==code.metadata.end()) return false;
    if (abi->second!="1") throw std::invalid_argument("unsupported particle model collision shader ABI");
    return true;
}

inline unsigned particle_compute_variant(const ShaderBytecode& code) {
    const bool model = particle_model_collision_program(code);
    const auto source = code.metadata.find("particle_source");
    if (source == code.metadata.end()) return model ? 1u : 0u;
    if (!model || source->second != "1") throw std::invalid_argument("unsupported particle source shader ABI");
    return 2u;
}

inline void validate_particle_emitter(const ParticleEmitter& p) {
    if (p.id.empty() || p.id.size() > 96 || p.id.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._:-") != std::string::npos ||
        p.amount == 0 || p.amount > max_particles_per_emitter || p.lifetime_ticks == 0 || p.lifetime_ticks > max_particle_lifetime_ticks ||
        !(p.size >= .001f && p.size <= 100.f) ||
        !(std::abs(p.position.x) <= 65536.f && std::abs(p.position.y) <= 65536.f && std::abs(p.position.z) <= 65536.f))
        throw std::invalid_argument("invalid particle emitter: " + p.id);
    if (!p.program.code || p.program.code->mode != ShaderMode::Particles || p.program.uniforms.size() > max_shader_uniforms)
        throw std::invalid_argument("particle emitter requires an authorized particles program");
    if (p.source && particle_compute_variant(*p.program.code) != 2)
        throw std::invalid_argument("particle source requires a moving-emitter compute program");
    const auto sub_abi = p.program.code->metadata.find("particle_subemitter");
    if (sub_abi == p.program.code->metadata.end() || sub_abi->second != "1")
        throw std::invalid_argument("unsupported particle subemitter shader ABI; re-export the package");
    const auto force_abi = p.program.code->metadata.find("particle_attractor");
    if (force_abi == p.program.code->metadata.end() || force_abi->second != "1")
        throw std::invalid_argument("unsupported particle attractor shader ABI; re-export the package");
    const bool collision_program = particle_collision_program(*p.program.code);
    if (p.collision_radius && (!collision_program || !(*p.collision_radius >= 0.f && *p.collision_radius <= 128.f)))
        throw std::invalid_argument("particle collision requires a collision-capable program and valid radius");
    const auto model_abi=particle_model_collision_program(*p.program.code);
    if (p.colliders.size()+p.model_colliders.size() > max_particle_colliders ||
        ((!p.colliders.empty() || !p.model_colliders.empty()) && !p.collision_radius) ||
        (!model_abi && !p.model_colliders.empty()))
        throw std::invalid_argument("invalid particle collider inventory or missing model collision shader ABI");
    for (const auto& collider : p.colliders)
        if (!valid_particle_field(collider)) throw std::invalid_argument("invalid particle collider transform or extents");
    if (p.attractors.size() > max_particle_attractors)
        throw std::invalid_argument("invalid particle attractor inventory");
    for (const auto& a : p.attractors)
        if (!valid_particle_attractor(a)) throw std::invalid_argument("invalid particle attractor transform or parameters");
    for (const auto& uniform : p.program.uniforms) {
        if (!valid_shader_value(uniform,uniform.value))
            throw std::invalid_argument("invalid reflected particle uniform");
    }
}

// One target per producer. Stable Kahn ordering retains scene order wherever
// dependencies allow, without changing the authored draw order.
struct ParticleGraph {
    std::array<int,max_particle_emitters> target{};
    std::array<unsigned,max_particle_emitters> incoming{}, order{};
    bool linked = false;
};

inline ParticleGraph particle_graph(const std::vector<ParticleEmitter>& emitters) {
    if (emitters.size() > max_particle_emitters) throw std::invalid_argument("too many particle emitters");
    ParticleGraph graph;
    graph.target.fill(-1);
    for (std::size_t i=0; i<emitters.size(); ++i) {
        const auto& name = emitters[i].sub_emitter;
        if (name.empty()) continue;
        const auto child = std::find_if(emitters.begin(),emitters.end(),[&](const auto& p) { return p.id == name; });
        if (child == emitters.end()) throw std::invalid_argument("unknown particle subEmitter: " + name);
        if (child->emitting) throw std::invalid_argument("particle subEmitter requires emitting:false: " + name);
        const auto at = static_cast<int>(child - emitters.begin());
        graph.target[i] = at;
        ++graph.incoming[at];
        graph.linked = true;
    }
    auto indegree = graph.incoming;
    for (std::size_t i=0; i<emitters.size(); ++i) {
        const auto ready = std::find(indegree.begin(),indegree.begin()+emitters.size(),0u);
        if (ready == indegree.begin()+emitters.size()) throw std::invalid_argument("particle subEmitter cycle");
        const auto node = static_cast<unsigned>(ready - indegree.begin());
        graph.order[i] = node;
        *ready = max_particle_emitters + 1;
        if (graph.target[node] >= 0) --indegree[graph.target[node]];
    }
    return graph;
}
} // namespace domiro
