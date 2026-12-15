// SPDX-License-Identifier: MIT
#include "playback.hpp"
#include "gpu.hpp"
#include "package_verification.hpp"
#include <algorithm>
#include <cstring>
#include <iostream>

using namespace domiro;
using namespace domiro::player;

int main(int argc, char** argv) try {
    if (argc != 3) throw std::invalid_argument("usage: domiro-shader-model-smoke MANIFEST BACKEND");
    const auto manifest = std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    std::ifstream input(manifest,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input),{}};
    const auto package = package_verification::readShaderPackage(manifest,bytes);
    check(package.has_value(),"shader fixture did not contain verified programs");
    auto doc = Json::parse(bytes);
    const auto dir = manifest.parent_path();
    PlaybackScene playback(dir, doc);
    auto asset = read_scene(dir / doc.at("renderScene").get<std::string>(), &package->programs, package->scene);
    auto& scene = asset.scene;
    check(scene.triangles.size()==2 && scene.triangles.size()==playback.triangles().size(), "unexpected fixture geometry");
    playback.bindShaderModels(scene);
    RenderOptions options;
    options.backend = parse_render_backend(argv[2]);
    options.temporal_aa = doc.value("renderQuality",Json::object()).value("temporalAA",false);
    RenderSession renderer(scene,options);
    constexpr int extent = 200;
    const CameraView view(asset.camera,{extent,extent});
    const auto draw = [&](Vec3 static_point, Vec3 posed_old_point, Vec3 posed_new_point, bool animated) {
        playback.syncDeformedPositions(scene);
        const auto frame = renderer.render(extent,extent,asset.camera);
        if (options.temporal_aa && animated) {
            RenderSession fresh(scene,options);
            const auto center=fresh.render(extent,extent,asset.camera);
            check(std::memcmp(center.pixels.data(),frame.pixels.data(),frame.pixels.size()*sizeof(Pixel))==0,
                "skinned authored motion left stale TAA pixels");
        }
        std::vector<std::uint32_t> owners;
        renderer.read_mask_pick(owners);
        const auto verify = [&](Vec3 sample, std::uint32_t owner) {
            const auto p = view.project(sample);
            check(p.inside,"probe point is outside the camera");
            const auto slot = std::size_t(p.y)*extent+std::size_t(p.x);
            check(owners.at(slot)==owner,"vertex-stage coverage and raster ownership disagree");
            const auto color = frame.pixels.at(slot);
            check(owner ? color.a==255 && color.r>=240 && color.g==0 && color.b==0 : color.a==0,
                  "wrong material color or alpha at model-space coverage point");
        };
        verify(static_point,1);
        verify(posed_old_point,animated ? 0 : 2);
        verify(posed_new_point,animated ? 2 : 0);
        verify({-1.f,0.f,0.f},0); // Rest CPU triangle contains this point; shifted shader triangle doesn't.
    };
    if (options.temporal_aa) {
        const auto final=renderer.render_final(extent,extent,asset.camera);
        check(std::any_of(final.pixels.begin(),final.pixels.end(),[](const auto& p) { return p.a>0 && p.a<255; }),
            "TAA final frame has no fractional edge coverage on shader-displaced geometry");
    }
    // The X shift from vertex() turns into world Y for the rotated instance.
    // Skinning then moves it in world X.
    draw({-.57f,0,0},{1,1.305f,0},{.5f,1.305f,0},false);
    if (options.temporal_aa) {
        for (int phase=1;phase<8;++phase) {
            check(renderer.temporal_pending(),"stable authored geometry did not accumulate all temporal phases");
            renderer.render(extent,extent,asset.camera);
        }
        check(!renderer.temporal_pending(),"stable authored geometry never converged");
    }
    const auto start = Clock::now();
    playback.play("posed","rise",false,start);
    playback.update(start+std::chrono::seconds(1));
    draw({-.57f,0,0},{1,1.305f,0},{.5f,1.305f,0},true);
    std::cout << format_render_device(renderer.device()) << ": model-local color/ownership"
              << (options.temporal_aa ? ", TAA edge coverage and post-skin history reset" : "") << " passed\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
