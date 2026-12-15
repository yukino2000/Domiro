// SPDX-License-Identifier: MIT
#include "playback.hpp"
#include "gpu.hpp"
#include "package_verification.hpp"
#include <cmath>
#include <iostream>

using namespace domiro;
using namespace domiro::player;

int main(int argc,char** argv) try {
    check(argc==3,"usage: domiro-shader-instance_custom-smoke MANIFEST BACKEND");
    const auto path=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    std::ifstream input(path,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input),{}};
    const auto package=package_verification::readShaderPackage(path,bytes);
    check(package.has_value(),"expected verified occurrence shader package");
    const auto manifest=Json::parse(bytes);
    PlaybackScene playback(path.parent_path(),manifest);
    auto asset=read_scene(path.parent_path()/manifest.at("renderScene").get<std::string>(),&package->programs,package->scene);
    auto& scene=asset.scene;
    playback.bindShaderModels(scene);
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    check(options.backend!=RenderBackend::Auto,"hardware backend must be explicit");
    RenderSession renderer(scene,options);
    const auto& device=renderer.device();
    check(device.backend==options.backend && !device.known_software && device.fallback_reason.empty(),"unexpected device fallback");
    constexpr int width=240,height=160;
    const auto srgb=[](double n){return int(std::lround(255*(n<=.0031308?12.92*n:1.055*std::pow(n,1/2.4)-.055)));};
    const auto draw=[&](const Camera& camera,int shift,bool moved,double shader_time) {
        scene.shader_time=shader_time;
        playback.syncDeformedPositions(scene);
        const auto frame=renderer.render(width,height,camera);
        std::vector<std::uint32_t> owners;
        renderer.read_mask_pick(owners);
        const auto verify=[&](int x,int y,std::uint32_t owner,double r,double b) {
            const auto index=std::size_t(y*width+x-shift);
            const auto p=frame.pixels.at(index);
            const auto id=owners.at(index);
            if (p.a!=(owner?255:0) || id!=owner || (owner && (std::abs(int(p.r)-srgb(r))>1 ||
                    std::abs(int(p.g)-srgb(.25))>1 || std::abs(int(p.b)-srgb(b))>1))) {
                std::cerr<<"sample "<<x-shift<<','<<y<<" owner="<<id<<" rgba="<<int(p.r)<<','<<int(p.g)<<','<<int(p.b)<<','<<int(p.a)<<'\n';
                throw std::runtime_error("occurrence/pose passed the wrong value or ownership");
            }
        };
        verify(66,moved?78:118,1,.375+shader_time*.125,.25);
        verify(114,118,3,.625+shader_time*.125,.5);
        verify(180,118,5,.125+shader_time*.125,0);
        verify(66,moved?118:78,0,0,0);
    };
    auto alternate=asset.camera;
    alternate.eye.x+=.75f;
    alternate.target.x+=.75f;
    const auto start=Clock::now();
    draw(asset.camera,0,false,0);
    playback.play("left","rise",false,start);
    playback.update(start+std::chrono::seconds(1));
    draw(asset.camera,0,true,1);
    draw(alternate,30,true,2);
    const auto replay=start+std::chrono::seconds(2);
    playback.play("left","rise",false,replay);
    playback.update(replay);
    draw(asset.camera,0,false,0);
    std::cout<<format_render_device(device)<<"independent occurrence values, retained TIME/skin/camera/replay and exact R32 owners passed\n";
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
