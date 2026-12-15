// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"

#include <cstring>
#include <iostream>
#include <stdexcept>

using namespace domiro;

int main(int argc,char** argv) try {
    if (argc!=4) throw std::invalid_argument("usage: domiro-spatial-bindings-probe MANIFEST BACKEND TGA_OUTPUT");
    constexpr int width=241,height=201;
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    RenderSession renderer(asset.scene,options);
    const auto& device=renderer.device();
    if (device.backend!=options.backend || device.known_software || !device.fallback_reason.empty())
        throw std::runtime_error("hardware backend mismatch");
    std::vector<std::uint32_t> owners;
    const auto render=[&] {
        auto frame=renderer.render_final(width,height,asset.camera);
        renderer.read_mask_pick(owners);
        return frame;
    };
    const auto pixel=[](int x,int y) { return std::size_t(y*width+x); };
    const auto placed=pixel(143,150), rest=pixel(55,150), mv_only=pixel(96,150), sample=pixel(55,49);
    const auto initial=render();
    const auto first_owners=owners;
    const auto object=owners.at(placed);
    if (object!=5 && object!=6) throw std::runtime_error("matrix relocation did not move R32 ownership");
    if (owners.at(rest) || owners.at(mv_only)) throw std::runtime_error("old R32 locations did not vacate");
    write_tga(std::filesystem::u8path(argv[3]),initial);
    asset.scene.shader_time=.75f;
    const auto advanced=render();
    const auto p=advanced.pixels.at(sample);
    const auto next=owners.at(pixel(100,150));
    if (p.r!=255 || p.g!=0 || p.b!=255 || p.a!=255 || owners.at(placed)!=0 || (next!=5 && next!=6))
        throw std::runtime_error("retained TIME did not affect color, vertex and ownership together");
    asset.scene.shader_time=0;
    const auto replay=render();
    if (owners!=first_owners || std::memcmp(replay.pixels.data(),initial.pixels.data(),initial.pixels.size()*sizeof(Pixel)))
        throw std::runtime_error("retained TIME reset did not reproduce the frame and R32");
    auto shadow_options=options;
    shadow_options.directional_shadows=true;
    bool rejected=false;
    try {
        RenderSession unsupported(asset.scene,shadow_options);
        unsupported.render_final(width,height,asset.camera);
    } catch (const std::invalid_argument& e) {
        rejected=std::string_view(e.what()).find("vertex matrix overrides")!=std::string_view::npos;
    }
    if (!rejected) throw std::runtime_error("native renderer did not reject matrix overrides with directional shadows");
    std::cout<<"retained TIME 0 -> .75 -> 0 and exact R32 relocation; owner="<<object<<'\n';
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
