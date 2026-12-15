// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro;
constexpr int width=240,height=120;
void check(bool pass,const char* message) { if(!pass) throw std::runtime_error(message); }
struct Sample {
    Frame frame;
    std::vector<std::uint32_t> owners;
    Pixel color(int x,int y) const {return frame.pixels.at(std::size_t(y)*width+x);}
    std::uint32_t owner(int x,int y) const {return owners.at(std::size_t(y)*width+x);}
};
Sample draw(RenderSession& session,const Camera& camera) {
    Sample sample{session.render(width,height,camera),{}};
    session.read_mask_pick(sample.owners);
    check(sample.frame.width==width && sample.frame.height==height && sample.owners.size()==sample.frame.pixels.size(),
        "incomplete render or owner readback");
    return sample;
}
bool red(Pixel p) {return p.r>=250 && p.g<=2 && p.b<=2 && p.a==255;}
bool green(Pixel p) {return p.r<=2 && p.g>=250 && p.b<=2 && p.a==255;}
bool black(Pixel p) {return p.r<=2 && p.g<=2 && p.b<=2 && p.a==255;}
int x(double world) {return int(std::floor(width/2+30*world));}
int display_x(double world) {return x(-2.05+(world-6)/3);}
bool belongs(std::uint32_t id,unsigned draw) {return id && (id-1)/2==draw;}
} // namespace

int main(int argc,char** argv) try {
    check(argc==3,"usage: domiro-camera-texture-probe MANIFEST BACKEND");
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    auto& scene=asset.scene;
    check(scene.camera_textures.size()==1 && scene.triangles.size()==14,"wrong packed scene");
    const auto alternate=scene.camera_textures.front().camera;
    check(asset.camera.cull_mask==5 && alternate.cull_mask==0x80000004u,"incorrect sealed camera masks");
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    check(options.backend==RenderBackend::Vulkan || options.backend==RenderBackend::OpenGL,"select explicit GPU backend");
    RenderSession session(scene,options);
    const auto& device=session.device();
    check(device.backend==options.backend && !device.known_software && device.fallback_reason.empty(),"hardware backend fell back");
    const auto before=draw(session,asset.camera);
    check(red(before.color(display_x(5.2),height/2)) && black(before.color(display_x(6.8),height/2)),"stock pose missing in feed");
    check(belongs(before.owner(display_x(5.2),height/2),0),"feed pixel owner must be the monitor, not its camera source");
    check(before.owner(width/2,height/2)==0,"masked-out object claimed a main R32 pixel");
    check(belongs(before.owner(x(3.55),39),3),"shared object missing from main ownership");

    const auto initial_uploads=session.stats().texture_uploads;
    const auto repeat=draw(session,asset.camera);
    check(repeat.owners==before.owners && session.stats().texture_uploads==initial_uploads,"unchanged feed did not reuse its uploaded image");
    // Simulate commit of the same post-pose triangle stream used by the Player's
    // desktop worker. No camera or material changes accompany this motion.
    for(std::size_t i=4;i<6;++i) for(auto& vertex:scene.triangles[i].vertices) vertex.position.x+=1.6f;
    const auto moved=draw(session,asset.camera);
    check(black(moved.color(display_x(5.2),height/2)) && red(moved.color(display_x(6.8),height/2)),"retained feed did not follow committed geometry");
    check(moved.owners==before.owners,"alternate motion altered main geometry ownership");
    check(session.stats().texture_uploads==initial_uploads+1,"retained update must upload only the changed camera texture");

    auto mask_witness=asset.camera;
    mask_witness.cull_mask|=0x80000000u;
    const auto enabled=draw(session,mask_witness);
    check(belongs(enabled.owner(width/2,height/2),4) && enabled.color(width/2,height/2).a==255,
        "mask-switch control object did not actually render and own the pixel");
    const auto direct=draw(session,alternate);
    // Alternate lens: height 120/3=40 px/world unit.
    check(red(direct.color(152,60)) && belongs(direct.owner(152,60),2),"alternate direct view lost its moving object");
    check(green(direct.color(22,33)) && belongs(direct.owner(22,33),3),"shared object missing from alternate color or ownership");
    check(direct.owner(30,88)==0,"main-only layer has ownership in alternate camera");
    const auto restored=draw(session,asset.camera);
    check(restored.owners==moved.owners && red(restored.color(display_x(6.8),height/2)) &&
        restored.owner(width/2,height/2)==0,"main view did not restore after switching back");
    std::cout<<format_render_device(device)<<"\nretained movement, unchanged reuse, exact R32 main/alternate ownership, and restore passed\n";
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
