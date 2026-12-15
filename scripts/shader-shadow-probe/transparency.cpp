// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro;
constexpr int width=360, height=160, separation=120;
constexpr unsigned per_panel=14;
constexpr unsigned opaque_faces=2, red_faces=8;

void require(bool value,const char* message) {
    if(!value) throw std::runtime_error(message);
}
struct Sample { Frame frame; std::vector<std::uint32_t> owners; };
Sample draw(RenderSession& renderer,const Camera& camera) {
    Sample sample{renderer.render(width,height,camera),{}};
    renderer.read_mask_pick(sample.owners);
    require(sample.frame.width==width && sample.frame.height==height &&
        sample.owners.size()==sample.frame.pixels.size(),"incomplete color or R32 readback");
    return sample;
}
int color_delta(Pixel a,Pixel b) {
    return std::max({std::abs(int(a.r)-b.r),std::abs(int(a.g)-b.g),
        std::abs(int(a.b)-b.b),std::abs(int(a.a)-b.a)});
}
struct Point { int x,y; };
constexpr Point visible_front{20,-21}, visible_back{20,21};
constexpr Point filtered_front{-19,-21}, filtered_back{-19,21};
constexpr Point opaque_only{0,-45};
constexpr std::array points{visible_front,visible_back,filtered_front,filtered_back,opaque_only};
std::size_t pixel(Point p,int col,int dx=0,int dy=0) {
    return (height/2+p.y+dy)*width+(width/2+p.x+col*separation+dx);
}
enum class Owner { None, Background, Red, Blue };
Owner owner(const Sample& s,Point p,int col=0) {
    const auto id=s.owners.at(pixel(p,col));
    if(!id) return Owner::None;
    require((id-1)/per_panel==unsigned(col+1),"sample owned by a different panel occurrence");
    const auto local=(id-1)%per_panel;
    if(local<opaque_faces) return Owner::Background;
    if(local<opaque_faces+red_faces) return Owner::Red;
    return Owner::Blue;
}
void compare(const Sample& sample,int current_col,const Sample& reference,int reference_col,const char* label) {
    for(const auto p:points) for(int dy=-2;dy<=2;++dy) for(int dx=-2;dx<=2;++dx) {
        const auto a=pixel(p,current_col,dx,dy), b=pixel(p,reference_col,dx,dy);
        if(color_delta(sample.frame.pixels[a],reference.frame.pixels[b])>2 || !sample.owners[a] || !reference.owners[b] ||
            int(sample.owners[a])-current_col*int(per_panel)!=int(reference.owners[b])-reference_col*int(per_panel)) {
            std::cerr<<label<<" at viewport "<<a%width<<','<<a/width<<" owner "<<sample.owners[a]<<" vs "<<reference.owners[b]<<'\n';
            throw std::runtime_error("color or triangle ownership differs from physical geometry control");
        }
    }
}
Pixel read(const Sample& s,Point p) { return s.frame.pixels.at(pixel(p,0)); }
void print(const char* state,const Sample& s) {
    std::cout<<state<<": ";
    for(const auto p:points) {
        const auto c=read(s,p);
        std::cout<<int(c.r)<<'/'<<int(c.g)<<'/'<<int(c.b)<<'/'<<int(c.a)<<" id="<<s.owners.at(pixel(p,0))<<"; ";
    }
    std::cout<<'\n';
}
void evidence(const Sample& s,bool red_near) {
    require(owner(s,visible_front)==(red_near?Owner::Red:Owner::Blue) &&
        owner(s,visible_back)==(red_near?Owner::Red:Owner::Blue),"R32 owner did not follow deformed contributing depth");
    require(owner(s,filtered_front)==Owner::Blue && owner(s,filtered_back)==Owner::Blue,
        "vertex-selected zero alpha claimed ownership instead of the farther contributor");
    require(owner(s,opaque_only)==Owner::Background,"opaque background did not own its unobscured pixel");
    const auto front=read(s,filtered_front),back=read(s,filtered_back), opaque=read(s,opaque_only);
    require(front.a==255 && back.a==255 && front.r<=2 && back.r<=2,
        "vertex-written UV did not make the zero-alpha red face disappear");
    // FRONT_FACING assigns .75 on the clockwise face, .25 on the counterclockwise face.
    require(front.b>back.b+40 && back.g>front.g+40,"FRONT_FACING selected the wrong alpha for the two windings");
    require(opaque.a==255 && opaque.g>=240 && opaque.r<=2 && opaque.b<=2,"ordinary opaque background is not green");
    const auto overlap=read(s,visible_front), lower=read(s,visible_back);
    require(overlap.a==255 && lower.a==255 && overlap.r>40 && overlap.b>40 && lower.r>40 && lower.b>40,
        "both unshaded draws did not contribute to the opaque composited overlap");
    require(red_near?overlap.r>overlap.b:overlap.b>overlap.r+40,
        "transparent composition did not switch back-to-front on the visible face");
}
} // namespace

int main(int argc,char** argv) try {
    require(argc==4,"usage: domiro-deformed-transparency-probe MANIFEST BACKEND TGA_OUTPUT");
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    auto& scene=asset.scene;
    require(scene.triangles.size()==per_panel*3,"unexpected number of authored/oracle triangles");
    const auto material=[&](unsigned panel,unsigned triangle)->SceneMaterial& {
        return scene.materials.at(scene.triangles.at(panel*per_panel+triangle).material);
    };
    for(unsigned i=0;i<3;++i) {
        require(!material(i,0).blend && !material(i,0).shader,"expected an ordinary opaque receiver");
        for(const unsigned face:{opaque_faces,opaque_faces+red_faces}) {
            const auto& m=material(i,face);
            require(m.blend && m.shader && m.shader->code->uses_alpha && m.shader->code->uses_vertex==(i==1),
                "expected two authored blended layers; physical controls must not have a vertex stage");
        }
    }
    auto& shift=material(1,opaque_faces).shader->uniforms.at(0);
    require(shift.name=="shift_z" && shift.components==1 && shift.value.real(0)==.875f,"missing retained red depth uniform");
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    require(options.backend==RenderBackend::Vulkan || options.backend==RenderBackend::OpenGL,"select explicit hardware backend");
    RenderSession renderer(scene,options);
    const auto& device=renderer.device();
    require(device.backend==options.backend && !device.known_software && device.fallback_reason.empty(),"hardware backend fell back");
    std::cout<<format_render_device(device)<<"\nRGBA + R32 owner: front/back overlap, front/back zero-alpha, opaque only\n";
    const auto initial=draw(renderer,asset.camera);
    print("red deformed near",initial);
    evidence(initial,true);
    compare(initial,0,initial,-1,"red near (left physically translated reference)");
    write_tga(std::filesystem::u8path(argv[3]),initial.frame);
    shift.value.set_real(0,0.f);
    const auto moved=draw(renderer,asset.camera);
    print("red returned behind blue",moved);
    evidence(moved,false);
    compare(moved,0,moved,1,"red far (right physical reference)");
    compare(moved,-1,initial,-1,"left physical control changed unexpectedly");
    compare(moved,1,initial,1,"right physical control changed unexpectedly");
    shift.value.set_real(0,.875f);
    const auto replay=draw(renderer,asset.camera);
    require(replay.owners==initial.owners && std::equal(replay.frame.pixels.begin(),replay.frame.pixels.end(),
        initial.frame.pixels.begin(),[](Pixel a,Pixel b){return color_delta(a,b)==0;}),"replaying the depth change did not restore exact frame/owners");
    std::cout<<"deformed blend sorting, FRONT_FACING, vertex UV alpha and R32 replay passed\n";
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
