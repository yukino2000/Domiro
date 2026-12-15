// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"
#include "fixture_scene.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro;
void require(bool pass,const char* reason) { if (!pass) throw std::runtime_error(reason); }
constexpr int width=360,height=120;
Pixel sample(const Frame& frame,int tile) { return frame.pixels.at((height/2)*width+(2*tile+1)*60); }
void print(const char* key,Pixel p) { std::cout<<key<<'='<<int(p.r)<<','<<int(p.g)<<','<<int(p.b)<<','<<int(p.a)<<'\n'; }
}
int main(int argc,char** argv) try {
    require(argc==4,"usage: domiro-vertex-lighting-probe MANIFEST BACKEND TGA");
    const auto manifest=std::filesystem::u8path(argv[1]);
    auto asset=read_shader_fixture(manifest);
    auto& s=asset.scene;
    require(s.additional_lights.size()==2 && s.light.kind==SceneLightKind::Directional &&
        s.additional_lights[0].kind==SceneLightKind::Omni && s.additional_lights[1].kind==SceneLightKind::Spot,
        "witness requires a directional, omni and moving spot");
    auto& omni=s.additional_lights[0];
    auto& spot=s.additional_lights[1];
    RenderOptions options;
    options.backend=std::string_view(argv[2])=="vulkan"?RenderBackend::Vulkan:RenderBackend::OpenGL;
    RenderSession retained(s,options);
    require(retained.device().backend==options.backend && !retained.device().known_software &&
        retained.device().fallback_reason.empty(),"not on requested hardware");
    const auto initial=retained.render_final(width,height,asset.camera);
    write_tga(std::filesystem::u8path(argv[3]),initial);
    std::vector<std::uint32_t> initial_owners,final_owners;
    retained.read_mask_pick(initial_owners);
    const auto coarse=sample(initial,0);
    spot.position.x=0;
    const auto fine=sample(retained.render_final(width,height,asset.camera),1);
    spot.position.x=2;
    const auto pixels=sample(retained.render_final(width,height,asset.camera),2);
    spot.direction.z=1;
    const auto reversed=sample(retained.render_final(width,height,asset.camera),2);
    omni.position.z=100;
    const auto retain_sun=sample(retained.render_final(width,height,asset.camera),1);
    s.light.intensity=0;
    const auto none=sample(retained.render_final(width,height,asset.camera),1);
    retained.read_mask_pick(final_owners);
    print("coarse_vertex",coarse); print("fine_vertex",fine); print("coarse_default",pixels);
    print("reversed_cone",reversed); print("range_excluded_omni",retain_sun); print("no_lights",none);
    require(coarse.g<4 && fine.g>130 && pixels.g>130 && reversed.g<4,"coarse vertex lighting must miss spot while fine/fragment catches it, then cone rejects it");
    require(coarse.r>50 && fine.r==coarse.r && pixels.r==coarse.r && retain_sun.r==coarse.r,
        "independent directional channel changed with punctual lights");
    require(fine.b>15 && retain_sun.b==0 && retain_sun.g==0,"independent omni channel did not disappear beyond range");
    require(initial_owners==final_owners && initial_owners.at((height/2)*width+60)>0 &&
        none.r==0 && none.g==0 && none.b==0 && none.a==255,"lighting changed ownership, coverage, or no-light result");
    std::cout<<format_render_device(retained.device());
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
