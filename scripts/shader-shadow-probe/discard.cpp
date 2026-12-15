// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro;
constexpr int width=256,height=160;
constexpr float pixels_per_unit=height/4.f;
struct Sample { Frame frame; std::vector<std::uint32_t> owners; };
using Check=bool(*)(Pixel);
void require(bool value,const char* message) {
    if(!value) throw std::runtime_error(message);
}
bool lit(Pixel p) { return p.a==255 && p.r>180 && p.r==p.g && p.g==p.b; }
bool dark(Pixel p) { return p.a==255 && p.r<=3 && p.g<=3 && p.b<=3; }
bool paint(Pixel p) { return p.a==255 && p.r>=250 && p.g<=2 && p.b>=250; }
Sample draw(RenderSession& renderer,const Camera& camera) {
    Sample sample{renderer.render(width,height,camera),{}};
    renderer.read_mask_pick(sample.owners);
    require(sample.frame.width==width && sample.frame.height==height &&
        sample.owners.size()==sample.frame.pixels.size(),"missing rendered frame/R32 owner buffer");
    return sample;
}
void sample_patch(const Sample& sample,float x,float y,std::uint32_t owner,Check color,const char* label) {
    const int px=int(width/2+x*pixels_per_unit),py=int(height/2-y*pixels_per_unit);
    for (int dy=-2;dy<=2;++dy) for (int dx=-2;dx<=2;++dx) {
        const auto i=std::size_t((py+dy)*width+px+dx);
        const auto p=sample.frame.pixels.at(i);
        const auto id=sample.owners.at(i);
        if(id!=owner || !color(p)) {
            std::cerr<<label<<" world "<<x<<','<<y<<" actual RGBA "<<int(p.r)<<'/'<<int(p.g)<<'/'<<int(p.b)<<'/'
                     <<int(p.a)<<" R32="<<id<<" expected owner="<<owner<<'\n';
            throw std::runtime_error("incorrect discard coverage, owner or shadow");
        }
        if(!dx && !dy)
            std::cout<<label<<": rgba="<<int(p.r)<<'/'<<int(p.g)<<'/'<<int(p.b)<<'/'<<int(p.a)<<" id="<<id<<'\n';
    }
}
void verify(const Sample& sample,bool shadow,bool left_survives) {
    for (const unsigned row:{0u,1u}) {
        const float y=row?-0.95f:0.95f;
        std::cout<<(row?".gdshader":".shader")<<"\n";
        for (const unsigned side:{0u,1u}) {
            const float center=1.f+side;
            const bool survives=(side==0)==left_survives;
            const std::uint32_t owner=2+2*row+side;
            sample_patch(sample,center,y,survives?owner:1,survives?paint:lit,
                survives?"camera survivor":"camera discard shows behind geometry");
            sample_patch(sample,center-2,y,1,survives && shadow?dark:lit,
                survives && shadow?"detached shadow":"lit detached receiver");
            if (survives) {
                sample_patch(sample,center-.38f,y,1,lit,"unshifted caster center is no longer covered");
                sample_patch(sample,center-2.38f,y,1,lit,"unshifted shadow center is not dark");
            }
        }
    }
}
void hardware(const RenderDevice& d,RenderBackend expected) {
    require(d.backend==expected && !d.known_software && d.fallback_reason.empty(),"explicit hardware request fell back");
}
} // namespace

int main(int argc,char** argv) try {
    require(argc==4,"usage: domiro-spatial-discard-probe MANIFEST BACKEND TGA_OUTPUT");
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    auto& scene=asset.scene;
    require(scene.triangles.size()==5,"expected one ordinary receiver and two triangles per shader suffix");
    require(!scene.materials.at(scene.triangles[0].material).shader,"receiver must be ordinary lit geometry");
    std::array<ShaderUniform*,2> uniforms{};
    for (const unsigned i:{0u,1u}) {
        const auto a=scene.triangles[1+2*i].material,b=scene.triangles[2+2*i].material;
        require(a==b,"both mask halves must use the same authored material");
        auto& m=scene.materials.at(a);
        require(m.shader && m.shader->code->uses_vertex && m.shader->code->uses_discard &&
            !m.shader->code->uses_alpha && !m.blend,
            "discard shader is a model vertex material that must stay in the opaque pass");
        auto& u=m.shader->uniforms.at(0);
        require(u.name=="shift_uv" && u.components==1 && u.value.real(0)==.5f,"wrong default UV-shift uniform");
        uniforms[i]=&u;
    }
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    require(options.backend==RenderBackend::Vulkan || options.backend==RenderBackend::OpenGL,"hardware backend must be explicit");
    const auto plain=[&] {
        RenderSession renderer(scene,options);
        hardware(renderer.device(),options.backend);
        return draw(renderer,asset.camera);
    }();
    options.directional_shadows=true;
    RenderSession renderer(scene,options);
    hardware(renderer.device(),options.backend);
    std::cout<<format_render_device(renderer.device())<<"\nshadow disabled control\n";
    verify(plain,false,true);
    std::cout<<"directional shadows, shifted UV\n";
    const auto first=draw(renderer,asset.camera);
    verify(first,true,true);
    require(first.owners==plain.owners,"shadow rendering changed camera ownership");
    write_tga(std::filesystem::u8path(argv[3]),first.frame);
    for (auto* u:uniforms) u->value.set_real(0,0.f);
    std::cout<<"retained uniform removes UV shift\n";
    verify(draw(renderer,asset.camera),true,false);
    for (auto* u:uniforms) u->value.set_real(0,.5f);
    const auto replay=draw(renderer,asset.camera);
    require(replay.owners==first.owners && std::memcmp(replay.frame.pixels.data(),first.frame.pixels.data(),
        first.frame.pixels.size()*sizeof(Pixel))==0,"restored uniform did not restore whole frame/owner map");
    std::cout<<"sampler discard color, cutout shadow and exact R32 replay passed\n";
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
