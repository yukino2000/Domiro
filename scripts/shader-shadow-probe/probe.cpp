// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "fixture_scene.hpp"
#include "scene.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace domiro;
constexpr int width = 240, height = 160;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct Sample {
    Frame frame;
    std::vector<std::uint32_t> owners;
};
Sample draw(RenderSession& renderer, const SceneAsset& asset) {
    Sample result{renderer.render(width,height,asset.camera),{}};
    renderer.read_mask_pick(result.owners);
    require(result.frame.width==width && result.frame.height==height &&
        result.owners.size()==result.frame.pixels.size(),"incomplete viewport readback");
    return result;
}
unsigned lobe(const Sample& sample, float world_x) {
    const int x = static_cast<int>(width*.5f + world_x*height/4.f);
    const int y = height/2-3;  // Away from receiver triangulation diagonal.
    unsigned sum = 0;
    for (int j=y-3;j<=y+3;++j) for (int i=x-3;i<=x+3;++i) {
        const auto index = j*width+i;
        const auto p = sample.frame.pixels.at(index);
        require(p.a==255 && sample.owners.at(index)>0 && sample.owners.at(index)<=2,
            "shadow sample is not the opaque ordinary receiver");
        sum += p.r;
    }
    return sum/49;
}
void require_reference(const Sample& got,const Sample& expected,const char* label) {
    require(got.owners==expected.owners,"main camera ownership differs from ordinary receiver-only coverage");
    std::size_t mismatch=0;
    for (std::size_t i=0;i<got.frame.pixels.size();++i) {
        const auto a=got.frame.pixels[i],b=expected.frame.pixels[i];
        require(a.a==b.a,"authored displacement leaked camera coverage");
        mismatch += std::max({std::abs(int(a.r)-b.r),std::abs(int(a.g)-b.g),std::abs(int(a.b)-b.b)})>4;
    }
    // Allow texel-grid bias/PCF differences along the shadow edge, not a moved or missing lobe.
    if(mismatch>got.frame.pixels.size()/100) {
        std::cerr << label << ": " << mismatch << " discrepant pixels out of " << got.frame.pixels.size() << '\n';
        throw std::runtime_error("authored shadow disagrees with ordinary post-deformed geometry");
    }
}
const char* interface_name(RenderBackend backend) {
    return backend==RenderBackend::Vulkan ? "Vulkan" : "WGL";
}
Sample reference(const std::filesystem::path& root,const char* name,RenderOptions options) {
    const auto asset=read_scene(root/name/"scene.render");
    require(asset.scene.triangles.size()==4,"ordinary oracle must contain the receiver and the caster");
    RenderSession renderer(asset.scene,options);
    require(renderer.device().backend==options.backend && !renderer.device().known_software,"requested hardware backend not selected");
    return draw(renderer,asset);
}
} // namespace

int main(int argc,char** argv) try {
    const bool taa=argc==4 && std::string_view(argv[3])=="--taa";
    require(argc==3 || taa,"usage: domiro-displaced-shadow-probe PACKAGE_ROOT BACKEND [--taa]");
    const auto root=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    const auto manifest=root/"authored"/"app.manifest.json";
    auto asset=read_shader_fixture(manifest);
    require(asset.scene.triangles.size()==4 && !asset.scene.models.empty(),"authored fixture has no MODEL caster data");
    require(!asset.scene.materials.at(asset.scene.triangles.at(0).material).shader &&
        !asset.scene.materials.at(asset.scene.triangles.at(1).material).shader,"receiver must be drawn by ordinary lighting");
    auto& program=asset.scene.materials.at(asset.scene.triangles.at(2).material).shader;
    require(program && program->code && program->code->uses_vertex && !program->code->uses_alpha &&
        program->code->cull==ShaderCullMode::Front &&
        asset.scene.triangles[3].material==asset.scene.triangles[2].material,"caster must use the sealed opaque cull_front vertex program");
    auto& uniform=program->uniforms.at(0);
    require(uniform.name=="shift_x" && uniform.components==1 && uniform.value.real(0)==.75f,"wrong initial authored uniform");

    RenderOptions options;
    options.backend=parse_render_backend(argv[2]);
    options.temporal_aa=taa;
    require(options.backend==RenderBackend::Vulkan || options.backend==RenderBackend::OpenGL,"hardware backend must be explicit");
    const auto no_shadow=[&] {
        RenderSession renderer(asset.scene,options);
        require(renderer.device().backend==options.backend && !renderer.device().known_software,"shadow-off backend fell back");
        return draw(renderer,asset);
    }();
    options.directional_shadows=true;
    const auto bind=reference(root,"bind",options);
    const auto post=reference(root,"post",options);
    const auto moved=reference(root,"moved",options);
    RenderSession renderer(asset.scene,options);
    require(renderer.device().backend==options.backend && !renderer.device().known_software,"shadow-on backend fell back");
    std::cout<<interface_name(options.backend)<<" "<<format_render_device(renderer.device())<<'\n';
    if (taa) std::cout<<"TAA + directional shadows, center sample\n";
    const auto first=draw(renderer,asset);
    if (!taa) write_tga(root/"authored-initial.tga",first.frame);
    uniform.value.set_real(0,1.25f); // Same scene and session; capture must consume current material values.
    const auto second=draw(renderer,asset);
    uniform.value.set_real(0,.75f);
    const auto replay=draw(renderer,asset);
    for(const auto* sample:{&no_shadow,&bind,&post,&moved,&first,&second,&replay}) {
        require(std::none_of(sample->owners.begin(),sample->owners.end(),[](auto id){return id>2;}),"off-camera caster acquired ownership");
        const auto center=sample->owners.at((height/2)*width+width/2);
        require(center==1 || center==2,"viewport center is not owned by the ordinary opaque receiver");
        require(sample->owners==no_shadow.owners,"shadow altered unjittered raster ownership");
    }
    const auto lit=lobe(no_shadow,.7f);
    require(lit>100,"no-shadow control is not lit");
    const auto bright=[&](const Sample& sample,float x){return lobe(sample,x)+8>=lit;};
    const auto dark=[&](const Sample& sample,float x){return lobe(sample,x)+48<=lit;};
    std::cout<<"R on receiver (-.8, .7, 1.7):\n";
    for (const auto& [label,sample]:std::array<std::pair<const char*,const Sample*>,6>{{
        {"shadow off",&no_shadow},{"bind oracle",&bind},{"post oracle",&post},
        {"moved oracle",&moved},{"authored",&first},{"uniform changed",&second}}})
        std::cout << label << ": " << lobe(*sample,-.8f) << ' ' << lobe(*sample,.7f) << ' ' << lobe(*sample,1.7f) << '\n';
    require(bright(no_shadow,-.8f) && bright(no_shadow,1.7f),"no-shadow control has a false lobe");
    require(dark(bind,-.8f) && bright(bind,.7f),"ordinary bind-pose control is not distinguished");
    require(bright(post,-.8f) && dark(post,.7f) && bright(post,1.7f),"ordinary post-deformation control is not distinguished");
    require(bright(moved,-.8f) && bright(moved,.7f) && dark(moved,1.7f),"ordinary changed-uniform control is not distinguished");
    require(bright(first,-.8f) && dark(first,.7f) && bright(first,1.7f),"authored shadow stayed at bind pose or disappeared");
    require(bright(second,-.8f) && bright(second,.7f) && dark(second,1.7f),"retained shadow ignored the uniform change");
    require_reference(first,post,"initial");
    require_reference(second,moved,"changed");
    require_reference(replay,first,"restored");
    std::cout<<"shader-deformed off-camera shadow and exact center ownership passed\n";
} catch(const std::exception& error) {
    std::cerr<<error.what()<<'\n';
    return 1;
}
