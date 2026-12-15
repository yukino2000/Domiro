// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"
#include "scene_stencil.hpp"

#include <cstring>
#include <iostream>

using namespace domiro;

int main(int argc,char** argv) try {
    if (argc!=4) throw std::invalid_argument("usage: domiro-spatial-stencil-probe MANIFEST BACKEND FRAME");
    constexpr int width=180,height=120;
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    RenderOptions options; options.backend=parse_render_backend(argv[2]);
    RenderSession session(asset.scene,options);
    const auto& device=session.device();
    if (device.backend!=options.backend || device.known_software || !device.fallback_reason.empty())
        throw std::runtime_error("expected selected hardware backend");
    auto writer=std::find_if(asset.scene.materials.begin(),asset.scene.materials.end(),[](const auto& m) {
        return scene_stencil::state(m).op==SpatialStencilOp::Write;
    });
    if (writer==asset.scene.materials.end() || !writer->shader || writer->shader->uniforms.size()!=1)
        throw std::runtime_error("missing writer movement uniform");
    auto& shift=writer->shader->uniforms[0].value;
    const auto pixel=[](int x,int y) { return std::size_t(y*width+x); };
    std::vector<std::uint32_t> owners;
    const auto render=[&](const Camera& c) {
        auto frame=session.render_final(width,height,c);
        session.read_mask_pick(owners);
        return frame;
    };
    const Pixel blue{255,0,0,255}, red{0,0,255,255}, green{0,255,0,255}, cyan{255,255,0,255};
    const int left=52,right=127,center=60;
    const auto check=[&](const Frame& f,int x,int y,Pixel expected,bool reader) {
        const auto i=pixel(x,y);
        const auto owner=owners.at(i);
        const auto p=f.pixels.at(i);
        if (!owner || owner>asset.scene.triangles.size() || std::memcmp(&expected,&p,sizeof(Pixel)))
            throw std::runtime_error("unexpected color/owner at "+std::to_string(x)+","+std::to_string(y)+
                " rgba="+std::to_string(p.r)+"/"+std::to_string(p.g)+"/"+std::to_string(p.b)+"/"+
                std::to_string(p.a)+" owner="+std::to_string(owner));
        const auto& m=asset.scene.materials[asset.scene.triangles[owner-1].material];
        if (scene_stencil::state(m).op!=(reader?SpatialStencilOp::Read:SpatialStencilOp::None))
            throw std::runtime_error("unexpected material owns stencil-tested pixel");
    };
    const auto first=render(asset.camera);
    const auto first_owners=owners;
    check(first,left,center,red,true); check(first,right,center,blue,false);
    check(first,161,center,green,false); check(first,left,53,cyan,false);
#ifdef _WIN32
    if (device.backend==RenderBackend::Vulkan) {
        std::vector<std::uint32_t> region;
        session.read_mask_pick_region({left-1,center-1,3,3},region);
        for (int y=0;y<3;++y) for (int x=0;x<3;++x)
            if (region.at(y*3+x)!=first_owners.at(pixel(left-1+x,center-1+y)))
                throw std::runtime_error("stencil ROI ownership differs from full pick");
    }
#endif
    write_tga(std::filesystem::u8path(argv[3]),first);
    shift.set_real(0,2.5f);
    const auto moved=render(asset.camera);
    check(moved,left,center,blue,false); check(moved,right,center,red,true);
    check(moved,161,center,green,false); check(moved,left,53,cyan,false);
    auto second=asset.camera;
    second.eye.x+=.5f; second.target.x+=.5f; second.cull_mask=1;
    const auto other=render(second);
    check(other,right-15,center,blue,false); check(other,161-15,center,green,false);
    const auto returned=render(asset.camera);
    check(returned,right,center,red,true); check(returned,left,center,blue,false);
    shift.set_real(0,0);
    const auto replay=render(asset.camera);
    if (owners!=first_owners || std::memcmp(replay.pixels.data(),first.pixels.data(),first.pixels.size()*sizeof(Pixel)))
        throw std::runtime_error("camera and motion replay must restore exact color and R32");
    std::cout<<"star x52 -> x127, old center cleared; masked camera isolated; opaque blocker, independent actor and R32 passed\n";
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
