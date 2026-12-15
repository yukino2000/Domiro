// SPDX-License-Identifier: MIT
#include "playback.hpp"
#include "gpu.hpp"
#include "package_verification.hpp"
#include <iostream>

using namespace domiro;
using namespace domiro::player;

int main(int argc, char** argv) try {
    check(argc==4,"usage: domiro-shader-points-smoke MANIFEST BACKEND OUTPUT_DIR");
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    const auto output=std::filesystem::u8path(argv[3]);
    std::ifstream in(manifest,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in),{}};
    const auto package=package_verification::readShaderPackage(manifest,bytes);
    check(package.has_value(),"expected verified point shader programs");
    const auto doc=Json::parse(bytes);
    const auto dir=manifest.parent_path();
    PlaybackScene playback(dir,doc);
    auto asset=read_scene(dir/doc.at("renderScene").get<std::string>(),&package->programs,package->scene);
    playback.bindShaderModels(asset.scene);
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    RenderSession renderer(asset.scene,options);
    constexpr int width=240,height=200;
    const auto draw=[&](bool moved) {
        playback.syncDeformedPositions(asset.scene);
        const auto frame=renderer.render(width,height,asset.camera);
        std::vector<std::uint32_t> owners;
        renderer.read_mask_pick(owners);
        const auto owner=[&](int x,int y,std::uint32_t expected) {
            if (owners.at(y*width+x)!=expected)
                throw std::runtime_error("unexpected raster owner at "+std::to_string(x)+","+std::to_string(y));
        };
        owner(35,55,moved?0:1); // Old point coverage.
        owner(61,37,moved?1:0); // Skinned movement, not shader animation or CPU hit-testing.
        owner(49,69,0);        // POINT_COORD discard in both passes.
        owner(70,90,0);        // Empty triangle interior.
        owner(100,60,1);       // Small point.
        owner(108,60,0);       // Outside the small point.
        owner(100,120,3);      // Near ordinary face occludes a point.
        owner(35,115,2);       // Tail row contains one point only.
        owner(188,102,4);      // Nonpoint control still fills its interior.
        write_tga(output/(moved?"moved-native.tga":"rest-native.tga"),frame);
    };
    draw(false);
    const auto start=Clock::now();
    playback.play("posed","rise",false,start);
    playback.update(start+std::chrono::seconds(1));
    draw(true);
    std::cout << format_render_device(renderer.device());
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
