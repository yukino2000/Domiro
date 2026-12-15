// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"

#include <cstring>
#include <iostream>

using namespace domiro;

int main(int argc,char** argv) try {
    if (argc!=4) throw std::invalid_argument("usage: domiro-shadow-shape-probe MANIFEST BACKEND FRAME");
    constexpr int width=240,height=160;
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    auto& scene=asset.scene;
    RenderOptions options; options.backend=parse_render_backend(argv[2]);
    const bool directional=scene.light.kind==SceneLightKind::Directional;
    options.directional_shadows=directional;
    RenderSession renderer(scene,options);
    if (renderer.device().known_software || !renderer.device().fallback_reason.empty() || renderer.device().backend!=options.backend)
        throw std::runtime_error("expected explicit hardware backend");
    std::vector<std::uint32_t> owners;
    auto draw=[&](const Camera& camera) {
        auto frame=renderer.render_final(width,height,camera);
        renderer.read_mask_pick(owners);
        return frame;
    };
    const auto at=[](float x,float y) { return std::size_t(int(80-y*40)*width+int(120+x*40)); };
    const auto light=directional?1.f:2.f;
    const auto y=.55f*light;
    const auto start=at(.28f,y), hole=at(-.28f,y), end=at(1.28f*light,y), start2=at(.28f,-y);
    const auto widened=at(.52f*light,y), time_only=at(.78f*light,y);
    const auto visible=at(-1.5f,.55f);
    const auto first=draw(asset.camera);
    const auto first_owners=owners;
    const auto visible_pixel=[&](const Frame& frame) {
        const auto p=frame.pixels.at(visible);
        const auto id=owners.at(visible);
        if (p.r!=255 || p.g!=0 || p.b!=255 || !id ||
            !scene.materials[scene.triangles[id-1].material].shader)
            throw std::runtime_error("shadow state leaked into ordinary camera visibility or click ownership");
    };
    visible_pixel(first);
    write_tga(std::filesystem::u8path(argv[3]),first);
    auto& slots=scene.materials;
    scene.shader_time=.5f;
    const auto timed=draw(asset.camera);
    visible_pixel(timed);
    if (owners!=first_owners) throw std::runtime_error("shadow-only TIME changed R32");
    for (auto& material:slots) if (material.shader)
        material.shader->uniforms.at(0).value.set_real(0,.75f);
    const auto moved=draw(asset.camera);
    visible_pixel(moved);
    if (owners!=first_owners) throw std::runtime_error("shader shadow geometry contaminated full R32 ownership");
    auto second=asset.camera;
    second.eye.x=-.5f; second.target.x=-.5f;
    draw(second);
    const auto second_moved=owners;
    for (auto& material:slots) if (material.shader) material.shader->uniforms.at(0).value.set_real(0,0);
    scene.shader_time=0;
    draw(second);
    if (owners!=second_moved) throw std::runtime_error("second camera sees shadow shape in R32");
    const auto replay=draw(asset.camera);
    if (owners!=first_owners || std::memcmp(replay.pixels.data(),first.pixels.data(),first.pixels.size()*sizeof(Pixel)))
        throw std::runtime_error("shadow geometry did not replay exactly");
    for (auto& tri:scene.triangles) tri.casts_shadow=false;
    const auto off=draw(asset.camera);
    if (owners!=first_owners) throw std::runtime_error("disabling cast changed R32");
    for (auto& tri:scene.triangles) if (scene.materials[tri.material].shader) tri.casts_shadow=true;
    for (auto& tri:scene.triangles) tri.receives_shadow=false;
    const auto no_receiver=draw(asset.camera);
    if (owners!=first_owners || std::memcmp(no_receiver.pixels.data(),off.pixels.data(),off.pixels.size()*sizeof(Pixel)))
        throw std::runtime_error("independent receive opt-out failed");
    const auto r=[](const Frame& f,std::size_t i){ return int(f.pixels.at(i).r); };
    std::cout<<"shadow/holes/move/cast-off: "<<r(first,start)<<'/'<<r(first,hole)<<'/'<<r(first,start2)<<" -> "
        <<r(moved,start)<<'/'<<r(moved,end)<<" off "<<r(off,start)<<'/'<<r(off,end)<<'\n';
    if (r(first,start)+50>=r(off,start) || r(first,start2)+50>=r(off,start2) ||
        r(first,widened)+50>=r(off,widened) || r(first,time_only)!=r(off,time_only) ||
        r(timed,time_only)+50>=r(off,time_only) || r(first,hole)!=r(off,hole) ||
        r(moved,start)!=r(off,start) || r(moved,end)+50>=r(off,end))
        throw std::runtime_error("off-camera shadow-only silhouette, UV/discard or retained motion did not affect real receiver samples");
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
