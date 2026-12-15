// SPDX-License-Identifier: MIT
#pragma once

#include "scene_shader_asset.hpp"
#include <charconv>
#include <optional>
#include <cmath>

namespace domiro {
inline constexpr std::size_t max_fog_volumes = 8;
inline constexpr float max_fog_dimension = 4096;
inline constexpr float min_fog_size = 0.01f;

enum class FogShape : std::uint32_t { Ellipsoid, Cone, Cylinder, Box, World };
struct FogVolume {
    std::string id;
    FogShape shape;
    std::array<float, 3> position, size;
    ShaderProgram shader;
    std::array<float, 4> rotation{0,0,0,1}; // local-to-world XYZW
};
struct FogScene { std::vector<FogVolume> volumes; };

inline const ShaderStageArtifact* fog_compute_stage(const ShaderBytecode& code) {
    const auto* oriented=code.find_stage(ShaderBackend::Vk,"compute",1);
    return oriented ? oriented : code.find_stage(ShaderBackend::Vk,"compute",0);
}

// Consume exactly one volume from the authenticated scene stream. The program
// resolver shares the scene's used-program inventory and verifies the host mode.
template<class Resolve>
void read_fog_record(std::optional<FogScene>& scene, std::string_view& line, Resolve&& resolve) {
    using shader_asset::require;
    if (!scene) scene.emplace();
    auto& volumes = scene->volumes;
    require(volumes.size() < max_fog_volumes,"too many fog volumes");
    const auto id = shader_asset::token(line);
    require(!id.empty() && id.size() <= 96 && std::all_of(id.begin(),id.end(),[](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '.' || c == '_' || c == ':' || c == '-';
    }),"invalid fog volume ID");
    require(std::none_of(volumes.begin(),volumes.end(),[&](const auto& other) { return other.id == id; }),
            "duplicate fog volume ID");
    const auto name = shader_asset::token(line);
    constexpr std::array<std::string_view,5> shapes{"ellipsoid","cone","cylinder","box","world"};
    const auto shape = std::find(shapes.begin(),shapes.end(),name);
    require(shape != shapes.end(),"invalid fog volume shape");
    FogVolume volume{std::string(id),static_cast<FogShape>(shape-shapes.begin()),{},{},{}};
    for (auto& x : volume.position) {
        x = shader_asset::number<float>(line);
        require(std::isfinite(x) && std::abs(x) <= max_fog_dimension,"fog position exceeds world bounds");
    }
    for (auto& x : volume.size) {
        x = shader_asset::number<float>(line);
        require(std::isfinite(x) && x >= min_fog_size && x <= max_fog_dimension,"fog size outside supported bounds");
    }
    volume.shader = resolve(shader_asset::token(line),ShaderMode::Fog);
    require(volume.shader.code && volume.shader.code->mode == ShaderMode::Fog &&
            fog_compute_stage(*volume.shader.code),"fog volume requires a Vulkan fog compute program");
    const auto count = shader_asset::number<unsigned>(line);
    require(count == volume.shader.uniforms.size(),"fog uniform count differs from reflection");
    for (auto& uniform : volume.shader.uniforms) {
        require(uniform.scope != ShaderUniformScope::Instance,"fog has no instance uniforms");
        if (uniform.scope != ShaderUniformScope::Global) uniform.value=shader_asset::uniform_value(line,uniform);
    }
    if (line.find_first_not_of(" \t") != line.npos) {
        require(shader_asset::token(line)=="rotation","unexpected trailing fog volume fields");
        require(volume.shape != FogShape::World,"world fog volumes cannot rotate");
        double length_squared=0;
        for (auto& axis : volume.rotation) {
            axis=shader_asset::number<float>(line);
            length_squared+=double(axis)*axis;
        }
        const double length=std::sqrt(length_squared);
        require(std::isfinite(length) && std::abs(length-1) <= 1e-5,"fog rotation requires a unit XYZW quaternion");
        require(volume.shader.code->find_stage(ShaderBackend::Vk,"compute",1),
                "fog rotation requires oriented Vulkan fog compute stage; rebuild the shader package");
        for (auto& axis : volume.rotation) axis=float(axis/length);
    }
    require(line.find_first_not_of(" \t") == line.npos,"unexpected trailing fog volume fields");
    volumes.push_back(std::move(volume));
}
} // namespace domiro
