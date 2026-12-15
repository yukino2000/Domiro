// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"

#include <iostream>
#include <stdexcept>

using namespace domiro;

namespace {
std::vector<std::uint32_t> owners(const char* path) {
    auto manifest=std::filesystem::canonical(std::filesystem::u8path(path));
    auto asset=read_shader_fixture(manifest);
    RenderOptions options;
    options.backend=RenderBackend::Vulkan;
    RenderSession session(asset.scene,options);
    const auto& gpu=session.device();
    if (gpu.backend!=RenderBackend::Vulkan || gpu.known_software || !gpu.fallback_reason.empty())
        throw std::runtime_error("expected hardware Vulkan ownership");
    session.render_final(240,144,asset.camera);
    std::vector<std::uint32_t> mask;
    session.read_mask_pick(mask);
    return mask;
}
} // namespace

int main(int argc,char** argv) try {
    if (argc!=3) throw std::invalid_argument("usage: material_fog MANIFEST CLEAN_MANIFEST");
    const auto fog=owners(argv[1]), clean=owners(argv[2]);
    if (fog!=clean) throw std::runtime_error("volume fog changed R32 ownership");
    auto at=[&](int x,int y){return fog.at(x+240*y);};
    const auto marked=at(70,38), standard=at(30,38), cover=at(190,82), behind=at(200,82);
    if (!marked || !standard || !cover || !behind || marked==standard || cover==behind || at(238,3))
        throw std::runtime_error("invalid R32 fog fixture: expected independent opaque owners, overlap and empty region");
    std::cout << "R32 entire fog/no-fog frames byte-identical; marked=" << marked << " ordinary=" << standard
              << " cover=" << cover << " underlying=" << behind << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
