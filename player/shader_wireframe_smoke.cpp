// SPDX-License-Identifier: MIT
#include "playback.hpp"
#include "gpu.hpp"
#include "package_verification.hpp"
#include <iostream>

using namespace domiro;
using namespace domiro::player;

int main(int argc, char** argv) try {
    check(argc==4,"usage: domiro-shader-wireframe-smoke MANIFEST BACKEND OUTPUT_DIR");
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    const auto output=std::filesystem::u8path(argv[3]);
    std::ifstream in(manifest,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in),{}};
    const auto package=package_verification::readShaderPackage(manifest,bytes);
    check(package.has_value(),"expected verified wireframe shader programs");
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
        check(owners.size()==frame.pixels.size(),"incomplete ownership readback");
        std::size_t wire=0, filled=0, culled=0;
        for (std::size_t i=0;i<owners.size();++i) {
            const auto [b,g,r,a]=frame.pixels[i];
            const auto owner=owners[i];
            check((owner!=0)==(a==255),"R32 and color coverage disagree");
            if (owner>=1 && owner<=2) { check(g==255&&r==0&&b==0,"wrong wireframe owner color"); ++wire; }
            if (owner>=3 && owner<=4) { check(r==255&&g==0&&b==0,"wrong filled owner color"); ++filled; }
            if (owner==5 || owner==6) { check(b==255&&r==0&&g==0,"wrong cull control color"); ++culled; }
            if (owner>=7) check(r==255&&g==0&&b==0,"wrong depth control color");
        }
        const auto at=[&](int x,int y) { return owners.at(y*width+x); };
        const auto edge=[&](int x,int y) {
            for (int j=y-1;j<=y+1;++j) for (int i=x-1;i<=x+1;++i)
                if (at(i,j)==1 || at(i,j)==2) return true;
            return false;
        };
        check(edge(moved?80:60,moved?80:100),"internal diagonal missing from R32 ownership");
        check(edge(moved?80:60,moved?40:60),"exterior edge missing from R32 ownership");
        check(!edge(moved?60:80,moved?100:80),"stale pose-owned edge");
        check(at(moved?65:45,moved?95:115)==0,"wireframe interior owns empty space");
        check(at(184,100)==3 || at(184,100)==4,"default solid control lost its owner");
        check(at(50,90)==7 || at(50,90)==8,"near face did not occlude the wire");
        check(at(68,112)==9 || at(68,112)==10,"empty wireframe interior hid the farther face");
        check(edge(70,110)==!moved,"near wire did not own the covered part of the farther face");
        check(at(139,41)==0 && at(183,41)==0,"fragment-only wireframe pick incorrectly used fill");
        check(wire>=320 && wire<=500 && filled>=4500 && culled>=50,"unexpected line/fill coverage counts");
        const auto owns=[&](std::uint32_t id) { return std::find(owners.begin(),owners.end(),id)!=owners.end(); };
        check(owns(5)!=owns(6),"back culling should retain exactly one opposite-winding triangle");
        std::cout << (moved?"moved":"rest") << " wire=" << wire << " fill=" << filled << " culled-control=" << culled
                  << " retained-owner=" << (owns(5)?5:6) << '\n';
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
