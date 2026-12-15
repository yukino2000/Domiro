// SPDX-License-Identifier: MIT
#pragma once

#ifdef DOMIRO_RENDER_VULKAN
#include "gpu_vulkan.hpp"
#include <charconv>
#include <fstream>

namespace domiro::player {
inline void bake_reflection_cube(const RenderScene& scene,RenderOptions options,std::string_view at,
                                 const std::filesystem::path& output) {
    if (!scene.reflection_probes.empty() || !scene.particles.empty() || !scene.texture_blits.empty() ||
        !scene.camera_textures.empty() || has_camera_resident_textures(scene))
        throw std::invalid_argument("reflection capture requires a static source scene without probes, particles, texture blits, camera textures, or residency");
    const auto read_component=[&] {
        float v=0;
        const auto comma=at.find(',');
        const auto value=at.substr(0,comma);
        const auto parsed=std::from_chars(value.data(),value.data()+value.size(),v);
        if (parsed.ec!=std::errc{} || parsed.ptr!=value.data()+value.size() || !std::isfinite(v))
            throw std::invalid_argument("reflection capture origin must be finite X,Y,Z");
        at=comma==at.npos?std::string_view{}:at.substr(comma+1);
        return v;
    };
    if (std::count(at.begin(),at.end(),',')!=2) throw std::invalid_argument("reflection capture origin requires three components");
    const Vec3 origin{read_component(),read_component(),read_component()};
    options.author_linear_capture=true;
    options.backend=RenderBackend::Vulkan;
    options.agx=true; // Retain linear radiance; capture bypasses the display transform.
    options.msaa_samples=1;
    options.temporal_aa=false;
    VulkanRenderSession render(scene,options);
    constexpr std::array<Vec3,6> forward{{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}}};
    constexpr std::array<Vec3,6> up{{{0,1,0},{0,1,0},{0,0,-1},{0,0,1},{0,1,0},{0,1,0}}};
    std::ofstream out(output,std::ios::binary);
    if (!out) throw std::runtime_error("could not open cube capture output");
    for (std::size_t i=0;i<forward.size();++i) {
        Camera camera;
        camera.eye=origin;
        camera.target={origin.x+forward[i].x,origin.y+forward[i].y,origin.z+forward[i].z};
        camera.up=up[i];
        camera.projection=ProjectionKind::perspective;
        camera.fov_y_degrees=90;
        camera.near_plane=.02;
        camera.far_plane=1000;
        const auto pixels=render.bake_linear_rgba16(128,camera);
        out.write(reinterpret_cast<const char*>(pixels.data()),pixels.size()*sizeof(std::uint16_t));
        if (!out) throw std::runtime_error("could not write cube capture");
    }
}
}
#endif
