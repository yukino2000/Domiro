// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene_stencil.hpp"
#include <cstring>
#include <iostream>

using namespace domiro;

int main(int argc,char** argv) try {
    if (argc!=5) throw std::invalid_argument("usage: probe MANIFEST BACKEND PROFILE TGA");
    constexpr int w=200,h=120;
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    RenderOptions options; options.backend=parse_render_backend(argv[2]);
    const std::string_view profile=argv[3];
    RenderSession session(asset.scene,options);
    const auto& device=session.device();
    if (device.backend!=options.backend || device.known_software || !device.fallback_reason.empty())
        throw std::runtime_error("expected explicit hardware backend");
    std::vector<std::uint32_t> owners;
    const auto render=[&](const Camera& camera) {
        auto frame=session.render_final(w,h,camera);
        session.read_mask_pick(owners);
        return frame;
    };
    const auto offset=[](int x,int y) { return std::size_t(y*w+x); };
    const auto check=[&](const Frame& f,int x,int y,std::array<int,4> rgba,int occurrence) {
        const auto p=f.pixels.at(offset(x,y));
        const auto id=owners.at(offset(x,y));
        if ((id?int(id-1)/2:-1)!=occurrence || std::array<int,4>{p.r,p.g,p.b,p.a}!=rgba)
            throw std::runtime_error("unexpected "+std::string(profile)+" probe x="+std::to_string(x)+" y="+std::to_string(y)+
                " RGBA="+std::to_string(p.r)+"/"+std::to_string(p.g)+"/"+std::to_string(p.b)+"/"+std::to_string(p.a)+
                " ID="+std::to_string(id));
    };
    constexpr std::array<int,4> red{255,0,0,255}, green{0,255,0,255}, blue{0,0,255,255}, gray{188,188,188,255}, clear{};
    const auto first=render(asset.camera);
    const auto first_owners=owners;
    if (profile=="markers" || profile=="wall") {
        check(first,76,60,profile=="markers"?red:gray,0);
        check(first,124,60,profile=="markers"?green:gray,0);
        check(first,76,42,clear,-1);
        check(first,124,42,clear,-1);
    } else if (profile=="intersection") {
        // A spans [-1.4,.2], B spans [-.2,1.4]; both masks move independently.
        check(first,76,60,blue,0); check(first,100,60,red,1); check(first,124,60,blue,0);
        ShaderParameterValue* a=nullptr; ShaderParameterValue* b=nullptr;
        for (auto& m:asset.scene.materials) {
            const auto mask=scene_stencil::state(m);
            if (mask.op==SpatialStencilOp::Write && m.shader && m.shader->uniforms.size()==1)
                (mask.reference==1?a:b)=&m.shader->uniforms[0].value;
        }
        if (!a || !b) throw std::runtime_error("missing independently mutable mask writers");
        a->set_real(0,.8f);
        auto moved=render(asset.camera);
        check(moved,117,60,red,1);
        b->set_real(0,-.8f);
        moved=render(asset.camera);
        check(moved,117,60,red,1); check(moved,124,60,blue,0); check(moved,88,60,red,1);
        a->set_real(0,0); b->set_real(0,0);
        auto other=asset.camera; other.cull_mask=3; // suppress B (layer 4)
        moved=render(other);
        check(moved,100,60,blue,0);
        const auto replay=render(asset.camera);
        if (owners!=first_owners || std::memcmp(replay.pixels.data(),first.pixels.data(),first.pixels.size()*sizeof(Pixel)))
            throw std::runtime_error("per-camera mask or replay leaked state");
    } else if (profile=="unmasked") {
        check(first,76,60,red,1); check(first,100,60,red,1); check(first,124,60,red,1);
    } else if (profile=="prepass" || profile=="gauze") {
        check(first,70,78,profile=="prepass"?red:std::array<int,4>{188,0,188,255},1);
        // Half-covered fringe still blends (red then blue over black), and remains physically nearest.
        check(first,58,78,{137,0,188,255},1);
        check(first,130,78,{188,0,188,255},2);
    } else throw std::invalid_argument("unknown profile");
    write_tga(std::filesystem::u8path(argv[4]),first);
    std::cout<<profile<<": exact color and occurrence-level R32 passed on "<<device.renderer<<'\n';
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
