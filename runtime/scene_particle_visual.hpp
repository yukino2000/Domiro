// SPDX-License-Identifier: MIT
#pragma once

#include "scene.hpp"
#include <bitset>

namespace domiro {
template<class Token, class Unsigned, class Real>
void read_particle_visual(RenderScene& scene, std::string_view tag, std::string_view& line,
                          std::size_t& triangle_count, Token token, Unsigned read_unsigned, Real read_real) {
    const auto require = [](bool valid, const char* error) { if (!valid) throw std::invalid_argument(error); };
    if (tag == "particle_draw_mesh" || tag == "particle_draw_tri") {
        const auto index = read_unsigned(line);
        if (tag == "particle_draw_mesh") {
            require(index == scene.particle_draw_meshes.size() && index < max_particle_draw_meshes,
                    "invalid particle draw mesh index or budget");
            scene.particle_draw_meshes.emplace_back();
            return;
        }
        require(index < scene.particle_draw_meshes.size(), "unknown particle draw mesh");
        auto& mesh = scene.particle_draw_meshes[index];
        require(mesh.triangles.size() < max_particle_mesh_triangles && triangle_count < max_particle_draw_triangles,
                "particle draw triangle budget exceeded");
        auto& triangle = mesh.triangles.emplace_back();
        triangle.material = read_unsigned(line);
        for (auto& vertex : triangle.vertices) {
            for (auto& n : vertex.position) n = read_real(line);
            for (auto& n : vertex.normal) n = read_real(line);
            for (auto& n : vertex.uv) n = read_real(line);
            for (auto& n : vertex.uv2) n = read_real(line);
        }
        ++triangle_count;
        return;
    }
    const auto id = token(line);
    const auto found = std::find_if(scene.particles.begin(),scene.particles.end(),[&](const auto& p){return p.id==id;});
    require(found != scene.particles.end(), "particle visual record references an undeclared emitter");
    auto& emitter = *found;
    if (tag == "particle_draw") {
        require(emitter.draw_mesh < 0 && emitter.draw_image < 0,"duplicate particle draw record");
        const auto kind = token(line);
        const auto id = read_unsigned(line);
        require(id < max_scene_materials && (kind == "model" || kind == "image"),"invalid particle draw record");
        (kind == "model" ? emitter.draw_mesh : emitter.draw_image) = static_cast<int>(id);
    } else if (tag == "particle_trail") {
        require(!emitter.trail,"duplicate particle trail record");
        const auto ticks = read_unsigned(line);
        const auto width = read_real(line);
        require(ticks >= 2 && ticks <= max_particle_trail_ticks && width >= .001f && width <= 100.f,
                "invalid particle trail length or width");
        emitter.trail = ParticleTrail{ticks,width};
    } else if (tag == "particle_trail_material") {
        require(emitter.trail && emitter.trail->material<0,"particle trail material requires a declared trail");
        const auto slot=read_unsigned(line);
        require(slot<scene.materials.size(),"invalid particle trail material index");
        emitter.trail->material=static_cast<int>(slot);
    } else {
        require(!emitter.params,"duplicate particle emitter parameters");
        const auto abi = emitter.program.code->metadata.find("particle_emitter_params");
        require(abi != emitter.program.code->metadata.end() && abi->second == "1","particle emitter parameters require a freshly exported program");
        ParticleEmitterParams params;
        for (auto& n : params.rotation) n = read_real(line);
        for (auto& n : params.scale) n = read_real(line);
        params.amount_ratio = read_real(line);
        params.interpolate_to_end = read_real(line);
        const auto [x,y,z,w] = params.rotation;
        require(std::abs(x*x+y*y+z*z+w*w-1.f) <= 1.e-5f &&
                std::all_of(params.scale.begin(),params.scale.end(),[](float n){return n>=.001f&&n<=100.f;}) &&
                params.amount_ratio>=0.f && params.amount_ratio<=1.f &&
                params.interpolate_to_end>=0.f && params.interpolate_to_end<=1.f,"invalid particle emitter parameters");
        emitter.params = params;
    }
}

inline void validate_particle_visuals(const RenderScene& scene,const std::vector<bool>& sealed) {
    const auto trail_material=[](const SceneMaterial& m){return m.shader && m.shader->code->spatial_particle_trails;};
    if (std::any_of(scene.materials.begin(),scene.materials.end(),trail_material))
        for (const auto& t:scene.triangles)
            if (t.material<scene.materials.size() && trail_material(scene.materials[t.material]))
                throw std::invalid_argument("particle_trails material cannot be assigned to scene geometry");
    if (scene.particles.empty() && scene.particle_draw_meshes.empty()) return;
    std::bitset<max_scene_textures> blit_targets;
    for (const auto& pass : scene.texture_blits) for (const auto target : pass.targets)
        if (target >= 0 && std::size_t(target)<sealed.size()) blit_targets.set(target);
    const auto validate_texture = [&](int i) {
        if (i < 0) return;
        const auto index = static_cast<std::size_t>(i);
        if (index >= sealed.size() || !sealed[index] || scene.textures[index].drawable || scene.textures[index].camera_capture)
            throw std::invalid_argument("particle draw material needs immutable sealed textures");
        if (blit_targets[index]) throw std::invalid_argument("particle draw texture cannot be a blit target");
    };
    std::bitset<max_scene_materials> checked;
    const auto validate_material = [&](std::uint32_t slot, bool image) {
        if (slot >= scene.materials.size()) throw std::invalid_argument("particle draw references an unknown material");
        const auto& m = scene.materials[slot];
        if (trail_material(m)) throw std::invalid_argument("particle_trails material requires an emitter trail");
        if (image && (!m.blend || m.base_texture < 0 || m.shader))
            throw std::invalid_argument("invalid particle image material");
        if (checked[slot]) return;
        if (shadow_composite(m) || m.toon_outline || m.toon_interior_ink || (m.shader &&
                (m.shader->code->uses_vertex || m.shader->code->reads_screen() || m.shader->code->reads_depth() ||
                 m.shader->code->spatial_wireframe || m.shader->code->spatial_depth_test_disabled ||
                 m.shader->code->spatial_fragment_depth || m.shader->code->spatial_depth_test_inverted ||
                 m.shader->code->spatial_depth_prepass_alpha)))
            throw std::invalid_argument("unsupported particle draw material features");
        for (const int i : {m.base_texture,m.lightmap,m.normal_texture}) validate_texture(i);
        if (m.shader) {
            for (std::size_t j=0;j<m.shader->code->spatial_samplers.size();++j) {
                const int i = m.shader->spatial_textures[j];
                if (i < 0) throw std::invalid_argument("particle draw spatial sampler needs an immutable sealed texture");
                validate_texture(i);
            }
        }
        checked.set(slot);
    };
    std::array<bool,max_particle_draw_meshes> assigned{};
    for (const auto& emitter : scene.particles) {
        if (emitter.trail && emitter.trail->material >= 0) {
            const auto slot=std::size_t(emitter.trail->material);
            if (slot>=scene.materials.size() || !trail_material(scene.materials[slot]))
                throw std::invalid_argument("particle trail requires an authorized particle_trails material");
            const auto& program=*scene.materials[slot].shader;
            for (std::size_t i=0;i<program.code->spatial_samplers.size();++i) {
                if (program.spatial_textures[i]<0) throw std::invalid_argument("particle trail needs immutable sealed textures");
                validate_texture(program.spatial_textures[i]);
            }
        }
        if (emitter.draw_image >= 0) validate_material(emitter.draw_image,true);
        if (emitter.draw_mesh < 0) continue;
        const auto index = static_cast<std::size_t>(emitter.draw_mesh);
        if (index >= scene.particle_draw_meshes.size()) throw std::invalid_argument("particle draw references an unknown mesh");
        assigned[index] = true;
    }
    for (std::size_t i=0; i<scene.particle_draw_meshes.size(); ++i) {
        const auto& mesh = scene.particle_draw_meshes[i];
        if (!assigned[i] || mesh.triangles.empty()) throw std::invalid_argument("unused or empty particle draw mesh");
        for (const auto& tri : mesh.triangles) validate_material(tri.material,false);
    }
}
} // namespace domiro
