// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"
#include "fixture_scene.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro;
constexpr int width=320,height=80;
void require(bool ok,const char* reason) { if (!ok) throw std::runtime_error(reason); }
std::size_t pixel(int card) { return (height/2)*width+20+40*card; }
std::vector<std::uint32_t> render(RenderSession& session,const Camera& camera,Frame& frame) {
    frame=session.render_final(width,height,camera);
    std::vector<std::uint32_t> owners;
    session.read_mask_pick(owners);
    return owners;
}
}

int main(int argc,char** argv) try {
    require(argc==4,"usage: domiro-spatial-light-inputs-probe MANIFEST BACKEND OUT_TGA");
    const auto manifest=std::filesystem::u8path(argv[1]);
    auto asset=read_shader_fixture(manifest);
    RenderOptions options;
    options.backend=std::string_view(argv[2])=="vulkan" ? RenderBackend::Vulkan : RenderBackend::OpenGL;
    RenderScene& scene=asset.scene;
    RenderSession directional(scene,options);
    const auto& device=directional.device();
    require(device.backend==options.backend && !device.known_software && device.fallback_reason.empty(),"hardware backend mismatch");
    Frame direct;
    const auto original=render(directional,asset.camera,direct);
    write_tga(std::filesystem::u8path(argv[3]),direct);
    const auto at=[&](const Frame& f,int card) { return f.pixels.at(pixel(card)); };
    const auto p0=at(direct,0), neutral=at(direct,1), tint=at(direct,2), back=at(direct,3), custom=at(direct,4), unlit=at(direct,5);
    require(p0.r==0 && p0.g==0 && p0.b==0 && p0.a==255,"zero initialized outputs must not illuminate the back-facing surface");
    require(neutral.r>65 && neutral.g>95 && neutral.b>120,"RIM did not add edge radiance with back-facing light");
    require(tint.r<neutral.r-20 && tint.g<neutral.g-20 && tint.b<neutral.b-8,"RIM_TINT did not tint the rim with ALBEDO");
    require(back.r>55 && back.g>35 && back.r>back.g && back.b==0,"BACKLIGHT did not apply only authored channels");
    require(custom.r==back.r && custom.g==back.g && custom.b==back.b,"light() did not read the authored BACKLIGHT value");
    scene.light.intensity=0;
    Frame off;
    require(render(directional,asset.camera,off)==original,"turning light off changed R32 ownership");
    for (int card=0;card<5;++card) require(at(off,card).r==0 && at(off,card).g==0 && at(off,card).b==0,"unlit scene invented direct light");
    require(at(off,5).r==unlit.r && at(off,5).g==unlit.g && at(off,5).b==unlit.b && unlit.r>95,"unshaded outputs consumed direct light");
    for (auto& m:scene.materials) if (m.shader) for (auto& u:m.shader->uniforms) if (u.name=="shift_enabled")
        require(u.value.real(0)==1,"archive failed to load the shift control");
    options.directional_shadows=true;
    bool rejected=false;
    try { RenderSession incompatible(scene,options); }
    catch(const std::invalid_argument& e) { rejected=std::string_view(e.what()).find("LIGHT_VERTEX")!=std::string_view::npos; }
    require(rejected,"directional receive combination did not fail closed");
    options.directional_shadows=false;
    for (const auto kind:{SceneLightKind::Omni,SceneLightKind::Spot}) {
        scene.light={};
        scene.light.kind=kind;
        scene.light.position={0,0,1};
        scene.light.direction={0,0,-1};
        scene.light.range=1.55f;
        scene.light.decay=1;
        scene.light.spot_angle_degrees=35;
        scene.light.spot_attenuation=1;
        scene.light.shadows=true;
        RenderSession local(scene,options);
        auto set_shift=[&](float value) {
            for (auto& m:scene.materials) if (m.shader) for (auto& u:m.shader->uniforms) if (u.name=="shift_enabled")
                u.value.set_real(0,value);
        };
        Frame shifted, resting, open;
        require(render(local,asset.camera,shifted)==original,"virtual lighting position moved raster ownership");
        set_shift(0);
        require(render(local,asset.camera,resting)==original,"disabling the offset changed R32 ownership");
        set_shift(1);
        scene.light.shadows=false;
        require(render(local,asset.camera,open)==original,"disabling local shadow changed R32 ownership");
        require(std::equal(shifted.pixels.begin(),shifted.pixels.end(),resting.pixels.begin(),[](Pixel a,Pixel b){return a.a==b.a;}),
                "virtual lighting position changed alpha or silhouette");
        const auto shadowed=at(shifted,6).r, clear=at(shifted,7).r, openLeft=at(open,6).r;
        require(at(resting,6).r==0 && at(resting,7).r==0,"geometry is supposed to be beyond normal punctual falloff");
        require(shadowed<8 && clear>40 && openLeft>40 && std::abs(int(openLeft)-int(clear))<=3,
                "LIGHT_VERTEX position not used for punctual range/cone and local shadow sampling");
        if (kind==SceneLightKind::Spot) {
            scene.light.direction={0,0,1};
            Frame reversed;
            require(render(local,asset.camera,reversed)==original && at(reversed,6).r==0 && at(reversed,7).r==0,
                    "LIGHT_VERTEX escaped the reversed spot cone or altered ownership");
        }
        std::cout<<(kind==SceneLightKind::Omni?"omni":"spot")<<" shifted shadow/open "<<int(shadowed)<<'/'<<int(clear)
            <<" with atlas disabled "<<int(openLeft)<<'\n';
    }
    std::cout<<format_render_device(device)<<"RIM, BACKLIGHT, LIGHT_VERTEX and exact R32 passed\n";
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
