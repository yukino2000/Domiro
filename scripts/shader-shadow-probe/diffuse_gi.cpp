// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"
#include <iostream>
#include <stdexcept>

int main(int argc,char** argv) try {
    using namespace domiro;
    if (argc!=2) throw std::runtime_error("usage: domiro-diffuse-gi-probe PACKED_SCENE");
    auto asset=read_scene(std::filesystem::u8path(argv[1]));
    RenderOptions options;
    options.backend=RenderBackend::Vulkan;
    options.directional_shadows=true;
    RenderSession gpu(asset.scene,options);
    if (gpu.device().known_software) throw std::runtime_error("hardware Vulkan required");
    constexpr int width=256,height=192;
    const auto sample=[](const Frame& frame,float y){return frame.pixels.at(std::size_t(int(std::lround(96.f-y*48.f))*width+128));};
    const auto initial=sample(gpu.render_final(width,height,asset.camera),.9f);
    auto move=[&](float dy){
        bool changed=false;
        for (auto& t:asset.scene.triangles) if (asset.scene.materials.at(t.material).diffuse_dims[0]) {
            changed=true;
            for (auto& vertex:t.vertices) vertex.position.y+=dy;
        }
        if (!changed) throw std::runtime_error("expected a packed movable receiver");
    };
    move(-1.8f);
    const auto outside=sample(gpu.render_final(width,height,asset.camera),-.9f);
    move(1.8f);
    const auto back=sample(gpu.render_final(width,height,asset.camera),.9f);
    if (initial.r<30 || initial.g || initial.b || initial.a!=255 || outside.r || outside.g || outside.b || outside.a!=255 ||
        std::abs(int(initial.r)-int(back.r))>1 || back.g || back.b || back.a!=255)
        throw std::runtime_error("retained scene did not resample rendered movable geometry against bounded GI");
    std::cout<<format_render_device(gpu.device())<<" GI move inside/outside/inside "<<int(initial.r)<<'/'<<int(outside.r)<<'/'<<int(back.r)<<'\n';
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
