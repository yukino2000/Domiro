// SPDX-License-Identifier: MIT
#include "playback.hpp"
#include "gpu.hpp"
#include "package_verification.hpp"
#include <cmath>
#include <iostream>

using namespace domiro;
using namespace domiro::player;

int main(int argc,char** argv) try {
    if (argc!=3) throw std::invalid_argument("usage: domiro-shader-channels-smoke MANIFEST BACKEND");
    const auto path=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    std::ifstream input(path,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input),{}};
    const auto package=package_verification::readShaderPackage(path,bytes);
    check(package.has_value(),"shader fixture did not contain verified programs");
    const auto manifest=Json::parse(bytes);
    const auto root=path.parent_path();
    PlaybackScene playback(root,manifest);
    auto asset=read_scene(root/manifest.at("renderScene").get<std::string>(),&package->programs,package->scene);
    auto& scene=asset.scene;
    playback.bindShaderModels(scene);
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    check(options.backend!=RenderBackend::Auto,"hardware backend must be explicit");
    RenderSession renderer(scene,options);
    check(renderer.device().backend==options.backend && !renderer.device().known_software && renderer.device().fallback_reason.empty(),"requested hardware backend was not selected");
    constexpr int width=240,height=160;
    struct Witness { Frame frame; std::vector<std::uint32_t> owners; };
    const auto draw=[&] {
        playback.syncDeformedPositions(scene);
        Witness w{renderer.render(width,height,asset.camera),{}};
        renderer.read_mask_pick(w.owners);
        return w;
    };
    const auto slot=[](int x,int y){return std::size_t(y*width+x);};
    const auto verify=[&](const Witness& w,int x,int y,Pixel color,std::uint32_t owner) {
        const auto actual=w.frame.pixels.at(slot(x,y));
        check(actual.r==color.r && actual.g==color.g && actual.b==color.b && actual.a==color.a &&
              w.owners.at(slot(x,y))==owner,"painted corner color/coverage lost its posed R32 owner");
    };
    const auto first=draw();
    constexpr int x=54;
    for (const int dy:{-10,10}) {
        const auto color=first.frame.pixels.at(slot(x,108+dy));
        check(color.a==255 && color.g>=187 && color.g<=189 &&
            (dy<0 ? (color.b>=224 && color.b<=226) : (color.b>=136 && color.b<=138)),"bind-pose channel values not rendered");
        verify(first,x,108+dy,color,dy<0?2:1);
        verify(first,x,68+dy,{},0);
    }
    verify(first,186,44,{},0);
    check(first.owners.at(slot(186,24))==12,"fragment-only COLOR surviving pixel has wrong R32 owner");
    const auto start=Clock::now();
    playback.play("tail","rise",false,start);
    playback.update(start+std::chrono::seconds(1));
    const auto posed=draw();
    for (const int dy:{-10,10}) {
        verify(posed,x,108+dy,{},0);
        verify(posed,x,68+dy,first.frame.pixels.at(slot(x,108+dy)),dy<0?2:1);
    }
    const auto replay=start+std::chrono::seconds(2);
    playback.play("tail","rise",false,replay);
    playback.update(replay);
    const auto replayed=draw();
    check(first.owners==replayed.owners,"clip replay changed exact rest ownership");
    for (const int dy:{-10,10}) verify(replayed,x,108+dy,first.frame.pixels.at(slot(x,108+dy)),dy<0?2:1);
    // Exercise a genuinely bufferless lane on GL and a zero-stride Vulkan
    // default, not just defaults filled into a scene with painted corners.
    auto defaults=scene;
    defaults.vertex_channels={};
    defaults.skin_channels={};
    RenderSession default_renderer(defaults,options);
    const auto white=default_renderer.render(width,height,asset.camera).pixels.at(slot(186,108));
    check(white.r==255 && white.g==0 && white.b==0 && white.a==255,
          "absent channel buffers did not provide white COLOR and zero CUSTOMn");
    std::cout<<format_render_device(renderer.device())<<": exact R32 and painted seam colors follow a sampled skeletal clip and replay; fragment-only COLOR alpha agrees with pick\n";
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
