// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "render.hpp"
#include "scene.hpp"
#include "package_verification.hpp"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <stdexcept>
#include <string>

static void require(bool result,const char* what){if(!result)throw std::runtime_error(what);}
int main(int argc,char**argv) try {
    using namespace domiro;
    require(argc==6,"usage: PROBE MANIFEST BACKEND MSAA CASE OUTPUT");
    const auto path=std::filesystem::u8path(argv[1]);
    std::ifstream input(path,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input),{}};
    const auto data=package_verification::readShaderPackage(path,bytes);
    require(data.has_value(),"expected verified shader package");
    auto asset=read_scene(path.parent_path()/"scene.render",&data->programs,data->scene);
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    options.msaa_samples=std::stoi(argv[3]);
    const std::string label=argv[4];
    RenderSession render(asset.scene,options);
    require(render.device().backend==options.backend && !render.device().known_software,"expected real selected GPU");
    const auto frame=render.render(240,160,asset.camera);
    std::vector<std::uint32_t> owners;
    render.read_mask_pick(owners);
    require(owners.size()==240*160,"pick extent mismatch");
    const auto pix=[&](int x,int y){return frame.pixels.at(y*240+x);};
    const auto owner=[&](int x,int y){return owners.at(y*240+x);};
    const auto placement=[&](int x,int y,const char* stage){
        const auto p=pix(x,y);
        std::cout<<stage<<" ("<<x<<','<<y<<") owner="<<owner(x,y)<<" RGBA "<<int(p.r)<<','<<int(p.g)<<','<<int(p.b)<<','<<int(p.a)<<'\n';
    };
    if (label=="cutout") {
        for (int y : {40,120}) {
            require(owner(50,y)>=1&&owner(50,y)<=2,"scissor hole must expose the rear owner");
            require(owner(90,y)>2&&pix(90,y).r==255,"surviving scissor owner must write default opaque depth and RGB");
        }
        int hits=0,holes=0;
        for(int y=26;y<52;++y)for(int x=150;x<187;++x){
            const bool color=pix(x,y).r==255, owned=owner(x,y)>2;
            require(color==owned,"alpha hash Pick and Color coverage mismatch");
            color ? ++hits : ++holes;
        }
        require(hits>150&&holes>150,"hash must leave both real holes and surfaces");
        placement(50,40,"scissor hole");placement(90,40,"scissor member");
        std::cout<<"hash hit="<<hits<<" hole="<<holes<<'\n';
    } else {
        for (int y : {40,120}) {
            require(owner(40,y)>=1&&owner(40,y)<=2,"zero sample coverage must retain the rear owner");
            const unsigned first=y==40?3:5;
            require(owner(69,y)>=first&&owner(69,y)<first+2,"partial sample coverage must yield the actual nearest camera surface");
            require(owner(105,y)>=first&&owner(105,y)<first+2,"full sample coverage must own");
            require(owner(79,y)>=11&&owner(79,y)<=12,"ordinary nearer foreground must keep ownership");
        }
        placement(40,40,"zero");placement(69,40,"partial");placement(79,40,"foreground");placement(105,40,"full");
        for (int y : {40,120}) {
            const unsigned first=y==40?7:9;
            require(owner(168,y)>=1&&owner(168,y)<=2,"zero-coverage edge must retain rear owner");
            require(owner(169,y)>=first&&owner(169,y)<first+2,"fractional authored edge must retain a covered sample owner");
        }
        placement(169,40,"authored edge");
        std::vector<std::uint32_t> again; render.read_mask_pick(again);
        require(again==owners,"repeated mask request must match captured ownership");
        const auto resized=render.render(241,161,asset.camera);
        require(resized.width==241,"resize invalid"); render.read_mask_pick(again);
        require(again.size()==241*161 && !again.empty(),"resized render did not refresh owners");
    }
    write_tga(std::filesystem::u8path(argv[5]),frame);
    std::cout<<format_render_device(render.device());
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
