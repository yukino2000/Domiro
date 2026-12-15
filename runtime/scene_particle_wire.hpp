// SPDX-License-Identifier: MIT
#pragma once

#include "scene_shader_asset.hpp"
#include "scene_particles.hpp"
#include <string_view>

namespace domiro {
// Caller shares the scene decoder's authenticated inventory, numeric parser and
// trailing-field check; this host only owns the positional emitter schema.
template<class Token, class Load, class Unsigned, class Real>
ParticleEmitter read_particle_emitter(std::string_view& line, Token token, Load load_shader,
                                     Unsigned read_unsigned, Real read_real) {
    ParticleEmitter p;
    p.id = token(line);
    p.program = load_shader(token(line), ShaderMode::Particles);
    p.amount = read_unsigned(line);
    p.lifetime_ticks = read_unsigned(line);
    p.seed = read_unsigned(line);
    const auto flags = read_unsigned(line);
    // Bits 2/3 identify the queue and expanded field-layout ABIs.
    if (flags < 12 || flags > 15) throw std::invalid_argument("invalid particle emitter flags or obsolete particle ABI");
    p.emitting = (flags & 1u) != 0;
    p.one_shot = (flags & 2u) != 0;
    p.size = read_real(line);
    p.position = {read_real(line), read_real(line), read_real(line)};
    if (read_unsigned(line) != p.program.uniforms.size())
        throw std::invalid_argument("particle uniform value count differs from reflection");
    for (auto& uniform : p.program.uniforms)
        if (uniform.scope!=ShaderUniformScope::Global) uniform.value=shader_asset::uniform_value(line,uniform);
    validate_particle_emitter(p);
    return p;
}

template<class Token, class Real>
ParticleFieldBounds read_particle_field(std::string_view& line, Token token, Real read_real) {
    ParticleFieldBounds c;
    const auto shape = token(line);
    if (shape == "sphere") c.shape = ParticleFieldBounds::Shape::Sphere;
    else if (shape == "box") c.shape = ParticleFieldBounds::Shape::Box;
    else throw std::invalid_argument("unsupported particle field shape");
    c.position = {read_real(line), read_real(line), read_real(line)};
    for (auto& component : c.rotation) component = read_real(line);
    c.half_extents = {read_real(line), read_real(line), read_real(line)};
    return c;
}

template<class Token, class Real>
void read_particle_field_record(ParticleEmitter& p, std::string_view tag, std::string_view& line,
                                Token token, Real read_real) {
    if (tag == "particle_collision") {
        if (p.collision_radius) throw std::invalid_argument("duplicate particle collision settings");
        const float radius = read_real(line);
        if (!particle_collision_program(*p.program.code) || !(radius >= 0.f && radius <= 128.f))
            throw std::invalid_argument("particle collision requires a collision-capable program and valid radius");
        p.collision_radius = radius;
        return;
    }
    if (tag == "particle_attractor") {
        if (p.attractors.size() == max_particle_attractors)
            throw std::invalid_argument("particle_attractor supports at most 32 attractors");
        const ParticleAttractor a{read_particle_field(line,token,read_real),read_real(line),read_real(line),read_real(line)};
        if (!valid_particle_attractor(a)) throw std::invalid_argument("invalid particle attractor transform or parameters");
        p.attractors.push_back(a);
        return;
    }
    if (!p.collision_radius || p.colliders.size() == max_particle_colliders)
        throw std::invalid_argument("particle_collider requires particle_collision and supports at most 32 colliders");
    const auto c = read_particle_field(line,token,read_real);
    if (!valid_particle_field(c)) throw std::invalid_argument("invalid particle collider transform or extents");
    p.colliders.push_back(c);
}
} // namespace domiro
