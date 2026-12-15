// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"
#include "fixture_scene.hpp"
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro;
void require(bool yes,const char* why) { if (!yes) throw std::runtime_error(why); }
bool same(Pixel a,Pixel b) { return std::memcmp(&a,&b,sizeof(Pixel))==0; }
bool same(const Frame& a,const Frame& b) {
    return a.pixels.size()==b.pixels.size() && std::memcmp(a.pixels.data(),b.pixels.data(),a.pixels.size()*sizeof(Pixel))==0;
}
void color(const char* tag,Pixel p) { std::cout<<tag<<'='<<int(p.r)<<','<<int(p.g)<<','<<int(p.b)<<'\n'; }
}
int main(int argc,char** argv) try {
    require(argc==4,"usage: domiro-room-reflection-probe MANIFEST INITIAL_TGA NO_PROBES_MANIFEST");
    const auto manifest=std::filesystem::u8path(argv[1]);
    auto asset=read_shader_fixture(manifest);
    auto& s=asset.scene;
    require(s.reflection_probes.size()==2 && s.models.size()==2,"need two probes and two reflective cards");
    const auto base=s;
    const auto move=[&](float x) {
        for (std::size_t i=0;i<s.models.size();++i) s.models[i].world_from_model[3]=base.models[i].world_from_model[3]+x;
        for (std::size_t i=0;i<s.triangles.size();++i) for (std::size_t v=0;v<3;++v)
            s.triangles[i].vertices[v].position.x=base.triangles[i].vertices[v].position.x+x;
    };
    RenderOptions options; options.backend=RenderBackend::Vulkan;
    RenderSession retained(s,options);
    require(retained.device().backend==RenderBackend::Vulkan && !retained.device().known_software &&
            retained.device().fallback_reason.empty(),"expected hardware Vulkan without fallback");
    constexpr int w=128,h=128;
    const auto sample=[&](const Frame& f,int y) { return f.pixels.at(y*w+w/2); };
    const auto render=[&](float x) {
        move(x);
        auto c=asset.camera; c.eye.x+=x; c.target.x+=x;
        return retained.render_final(w,h,c);
    };
    const auto left=render(0);
    require(retained.stats().room_reflection_uploads==2,"each room must upload once");
    write_tga(std::filesystem::u8path(argv[2]),left);
    std::vector<std::uint32_t> owners;
    retained.read_mask_pick(owners);
    const auto right=render(6),edge=render(3),outside=render(10),replay=render(0);
    std::vector<std::uint32_t> replay_owners;
    retained.read_mask_pick(replay_owners);
    require(owners==replay_owners && sample(left,40).a==255,"reflection must not alter ownership or alpha");
    const auto l=sample(left,40),r=sample(right,40),e=sample(edge,40),o=sample(outside,40),rough=sample(left,88);
    color("left",l);color("rough",rough);color("boundary",e);color("right",r);color("outside",o);
    const auto pixel=[&](const Frame& f,int x,int y) { return f.pixels.at(y*w+x); };
    const auto lit=pixel(left,20,64);
    require(lit.r>60 && same(lit,pixel(right,20,64)) && same(lit,pixel(outside,20,64)),
            "room choice affected an independent directly lit object");
    require(l.r>145 && l.r>l.b+100 && r.b>145 && r.b>r.r+100,"separate real red/blue room capture not visible");
    require(rough.r+20<l.r,"roughness failed to broaden and attenuate narrow reflection");
    require(same(e,l),"first room must win shared closed boundary");
    require(same(left,replay) && retained.stats().room_reflection_uploads==2,"moving/replaying refreshed the static capture");
    const auto guard=s.triangles.back().material;
    for (auto& t:s.triangles) if(t.material==guard) for(auto& v:t.vertices) {
        v.position.x-=.3f;
        v.position.z-=.9f;
    }
    const auto person_moved=retained.render_final(w,h,asset.camera);
    require(!same(pixel(left,107,64),pixel(person_moved,107,64)) &&
        same(sample(left,40),sample(person_moved,40)) && same(sample(left,88),sample(person_moved,88)) &&
        retained.stats().room_reflection_uploads==2,"moving a visible person changed the baked reflection");
    const auto plain_manifest=std::filesystem::u8path(argv[3]);
    const auto plain=read_shader_fixture(plain_manifest);
    require(plain.scene.reflection_probes.empty(),"no-probes fixture unexpectedly declares a probe");
    RenderSession original(plain.scene,options);
    require(same(original.render_final(w,h,plain.camera),outside) && !original.stats().room_reflection_uploads,
            "outside differs from no-probe baseline or no-probe generated uploads");
    std::cout<<format_render_device(retained.device())<<"room reflection retained probe passed\n";
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
