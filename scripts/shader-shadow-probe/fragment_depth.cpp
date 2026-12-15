// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"

#include <cstring>

#include <iostream>
#include <stdexcept>

using namespace domiro;

int main(int argc,char** argv) try {
    if (argc!=5) throw std::invalid_argument("usage: domiro-fragment-depth-probe MANIFEST BACKEND CASE OUTPUT");
    constexpr int width=240,height=160;
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    const std::string_view test(argv[3]);
    const bool curved=test=="rod-first" || test=="card-first";
    const bool card_first=test=="card-first" || test=="flat-card-first";
    if (!(curved || test=="flat" || test=="flat-card-first") || asset.scene.triangles.size()!=10)
        throw std::invalid_argument("unexpected fragment depth fixture");
    RenderOptions options; options.backend=parse_render_backend(argv[2]);
    RenderSession session(asset.scene,options);
    const auto& device=session.device();
    if (device.backend!=options.backend || device.known_software || !device.fallback_reason.empty())
        throw std::runtime_error("unexpected software/fallback");
    std::vector<std::uint32_t> owners;
    const auto verify=[&](const Camera& camera,int delta) {
        const auto f=session.render_final(width,height,camera);
        session.read_mask_pick(owners);
        const auto check=[&](int x,int y,std::array<unsigned,4> rgba,unsigned occurrence) {
            const auto i=std::size_t(y*width+x+delta);
            const auto p=f.pixels.at(i);
            const auto o=owners.at(i);
            if (std::array<unsigned,4>{p.r,p.g,p.b,p.a}!=rgba || !o || (o-1)/2!=occurrence)
                throw std::runtime_error("unexpected depth/color at "+std::to_string(x)+","+std::to_string(y)+
                    " rgb="+std::to_string(p.r)+"/"+std::to_string(p.g)+"/"+std::to_string(p.b)+
                    " owner="+std::to_string(o));
        };
        constexpr std::array<unsigned,4> red{255,0,0,255}, green{0,255,0,255}, blue{0,0,255,255};
        for (unsigned row:{0u,1u}) {
            const int y=48+64*int(row);
            const unsigned card=(card_first?0:3)+row, rod=(card_first?3:1)+row, backing=card_first?2:0;
            check(120,y,curved?red:green,curved?card:rod);
            check(66,y,green,rod); check(174,y,green,rod);
            check(120,y-9,red,card);
            check(43,y-9,curved?blue:red,curved?backing:card);
            check(195,y-9,curved?blue:red,curved?backing:card);
        }
        return f;
    };
    const auto initial=verify(asset.camera,0);
    const auto initial_owners=owners;
    auto second=asset.camera;
    second.eye.x+=.35f; second.target.x+=.35f;
    verify(second,-14);
    const auto replay=verify(asset.camera,0);
    if (owners!=initial_owners || replay.pixels.size()!=initial.pixels.size() ||
        std::memcmp(replay.pixels.data(),initial.pixels.data(),initial.pixels.size()*sizeof(Pixel)))
        throw std::runtime_error("view change contaminated color or depth ownership replay");
    write_tga(std::filesystem::u8path(argv[4]),initial);
    std::cout<<argv[3]<<": rod ends, card center, holes and R32 agree; independent camera exact replay\n";
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
