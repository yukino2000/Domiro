// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"

#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro;
constexpr int width=321,height=199;
constexpr double pi=3.14159265358979323846;
const double focal=height/(2*std::tan(pi/6));

void check(bool pass,const char* diagnostic) { if (!pass) throw std::runtime_error(diagnostic); }
struct Point { int x,y; };
Point screen(double x,double y,double depth) {
    return {int(std::floor(width*.5+focal*x/depth)),int(std::floor(height*.5-focal*y/depth))};
}
std::size_t offset(Point p) { return std::size_t(p.y)*width+p.x; }
struct Witness {
    Frame color;
    std::vector<std::uint32_t> owners;
    std::uint32_t owner(Point p) const { return owners.at(offset(p)); }
    Pixel pixel(Point p) const { return color.pixels.at(offset(p)); }
};
Witness draw(RenderSession& renderer,const Camera& camera) {
    Witness result{renderer.render_final(width,height,camera),{}};
    renderer.read_mask_pick(result.owners);
    check(result.color.width==width && result.color.height==height &&
        result.owners.size()==result.color.pixels.size(),"incomplete GPU framebuffer readback");
    return result;
}
void owns(const Witness& w,Point p,std::uint32_t occurrence,const char* label) {
    const auto id=w.owner(p);
    if ((occurrence==0 && id==0) || (occurrence && id && (id-1)/2==occurrence-1)) return;
    std::cerr<<label<<" @"<<p.x<<','<<p.y<<": unexpected R32 "<<id<<'\n';
    throw std::runtime_error("owner disagrees with analytic projected coverage");
}
} // namespace

int main(int argc,char** argv) try {
    check(argc==4,"usage: domiro-spatial-perspective-bindings-probe MANIFEST BACKEND TGA_OUTPUT");
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    auto asset=read_shader_fixture(manifest);
    check(asset.camera.projection==ProjectionKind::perspective && asset.scene.triangles.size()==14 && asset.scene.shader_time==0,
        "unexpected sealed perspective fixture");
    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    check(options.backend!=RenderBackend::Auto,"select an explicit GPU backend");
    RenderSession renderer(asset.scene,options);
    const auto& device=renderer.device();
    check(device.backend==options.backend && !device.known_software && device.fallback_reason.empty(),"hardware backend fell back");

    const auto matrix_initial=screen(-2,-1.35,4), matrix_advanced=screen(-1.7,-1.35,4);
    const auto modelview_rest=screen(-2.8,-1.35,4), projection_rest=screen(-.8,-1.35,4);
    const Point projection{int(std::floor(width*.5+focal*(-.8)/4+width*.5*.65/4)),projection_rest.y};
    const auto normal=screen(1.15,-1.35,4), hole=screen(2.7,-1.35,4), covered=screen(3,-1.35,4);
    const auto left=screen(-2.25,.95,4), right=screen(2.1,1.25,5);
    const auto initial=draw(renderer,asset.camera);
    owns(initial,left,1,"fragment-only .shader");
    owns(initial,right,2,"fragment-only .gdshader");
    owns(initial,matrix_initial,3,"modelview-only");
    owns(initial,modelview_rest,0,"vacated modelview");
    owns(initial,matrix_advanced,0,"future modelview");
    owns(initial,projection,4,"projection-only");
    owns(initial,projection_rest,0,"vacated projection");
    owns(initial,normal,5,"normal-only position unchanged");
    owns(initial,hole,6,"matrix+discard hole shows ordinary backing");
    owns(initial,covered,7,"matrix+discard survivor");
    owns(initial,screen(2,-1.35,4),0,"vacated cutout");
    write_tga(std::filesystem::u8path(argv[3]),initial.color);

    asset.scene.shader_time=.75f;
    const auto advanced=draw(renderer,asset.camera);
    const auto before_color=initial.pixel(left), after_color=advanced.pixel(left);
    check(after_color.r==before_color.r && after_color.g==before_color.g && after_color.b>before_color.b+15 &&
        after_color.a==255,"retained TIME did not independently change fragment output");
    check(advanced.pixel(matrix_initial).a==0 && advanced.pixel(matrix_advanced).r==255 &&
        advanced.pixel(matrix_advanced).a==255,"retained TIME did not move view-matrix geometry");
    owns(advanced,matrix_initial,0,"previous TIME coverage");
    owns(advanced,matrix_advanced,3,"updated TIME coverage");
    check(advanced.owner(hole)==initial.owner(hole) && advanced.owner(covered)==initial.owner(covered),
        "TIME-independent coverage changed");
    asset.scene.shader_time=0;
    const auto replay=draw(renderer,asset.camera);
    check(replay.owners==initial.owners && std::memcmp(replay.color.pixels.data(),initial.color.pixels.data(),
        initial.color.pixels.size()*sizeof(Pixel))==0,"TIME replay did not reproduce color and ownership");
    std::cout<<"perspective retained TIME 0 -> .75 -> 0: left blue "<<unsigned(before_color.b)<<" -> "
        <<unsigned(after_color.b)<<"; authoritative R32 for independent matrix writes, cutout and motion\n";
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
