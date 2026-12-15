// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"
#include <iostream>
#include <string_view>

int main(int argc, char** argv) try {
    using namespace domiro;
    if (argc < 3 || argc > 4) throw std::invalid_argument("expected BACKEND SCENE [directional|local|cpu-project]");
    const auto backend=std::string_view(argv[1]);
    RenderOptions options;
    if (backend=="opengl") options.backend=RenderBackend::OpenGL;
    else if (backend=="vulkan") options.backend=RenderBackend::Vulkan;
    else throw std::invalid_argument("expected explicit opengl or vulkan");
    const auto mode=argc==4?std::string_view(argv[3]):std::string_view{};
    options.directional_shadows=mode=="directional";
    auto asset=read_scene(argv[2]);
    if (mode=="cpu-project") {
        // Shared screen-space ink forces CPU projection in both backends.
        // The sample centers are far from the marked material boundaries.
        auto& material=asset.scene.materials.at(asset.scene.triangles.at(0).material);
        material.toon_interior_ink=ToonInteriorInk{.5f,{0,0,0},0,true};
    }
    RenderSession session(asset.scene,options);
    const auto& device=session.device();
    if (device.backend!=options.backend || device.known_software || !device.fallback_reason.empty())
        throw std::runtime_error("expected selected hardware backend without fallback");
    std::cerr << format_render_device(device);
    constexpr int width=256,height=64;
    const auto image=session.render(width,height,asset.camera);
    if (mode=="cpu-project" && session.stats().scene_gpu_projection_frames)
        throw std::runtime_error("expected CPU-projected vertex positions");
    std::vector<std::uint32_t> owners;
    session.read_mask_pick(owners);
    if (image.width!=width || image.height!=height || owners.size()!=image.pixels.size())
        throw std::runtime_error("incomplete offscreen render");
    for (int x=16; x<width; x+=32) {
        const auto i=35*width+x;
        const auto p=image.pixels.at(i);
        std::cout << +p.r << ' ' << +p.g << ' ' << +p.b << ' ' << +p.a << ' ' << owners.at(i) << '\n';
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
