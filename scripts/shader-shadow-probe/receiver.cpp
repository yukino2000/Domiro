// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* text) { if (!value) throw std::runtime_error(text); }
constexpr int width=240, height=160;
std::size_t pixel(float x, float y=0) {
    return std::size_t(int(80-y*40)*width+int(120+x*40));
}
}
int main(int argc,char** argv) try {
    using namespace domiro;
    require(argc==2,"usage: domiro-shadow-receiver-probe PACKED_SCENE");
    auto asset=read_scene(std::filesystem::u8path(argv[1]));
    RenderOptions options;
    options.backend=RenderBackend::Vulkan;
    options.directional_shadows=true;
    RenderSession session(asset.scene,options);
    require(!session.device().known_software && session.device().backend==RenderBackend::Vulkan,"hardware Vulkan required");
    const auto take=[&](float shadow, float clear) {
        const auto frame=session.render_final(width,height,asset.camera);
        std::vector<std::uint32_t> owners;
        session.read_mask_pick(owners);
        const auto lit=frame.pixels.at(pixel(clear)), dark=frame.pixels.at(pixel(shadow));
        require(lit.a==0 && lit.r==0 && lit.g==0 && lit.b==0,"unshadowed receiver must be clear RGBA");
        require(dark.a>240 && dark.r==0 && dark.g==0 && dark.b==0,"receiver did not composite a real black shadow");
        require(owners.at(pixel(clear))==0 && owners.at(pixel(shadow))==0,"compositor plane acquired R32 ownership");
        const auto unrelated=frame.pixels.at(pixel(0,1));
        require(unrelated.g>200 && unrelated.a==255 && owners.at(pixel(0,1))>4,"receiver occluded unrelated opaque geometry or its R32 owner");
    };
    take(-.8f,.8f);
    bool moved=false;
    for (auto& triangle:asset.scene.triangles) if (triangle.casts_shadow) {
        moved=true;
        for (auto& v:triangle.vertices) v.position.x+=1.6f;
    }
    require(moved,"packed fixture has no castShadow geometry");
    take(.8f,-.8f); // Same scene, immutable material, and retained GPU session.
    std::cout<<format_render_device(session.device())<<"motion and R32 ownership passed\n";
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
