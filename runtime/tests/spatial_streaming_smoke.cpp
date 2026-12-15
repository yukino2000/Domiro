// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"
#include "package_verification.hpp"
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace domiro;
namespace {
void check(bool v,const char* why) { if (!v) throw std::runtime_error(why); }
SceneAsset load(const char* path) {
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(path));
    std::ifstream file(manifest,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file),{}};
    const auto package=package_verification::readShaderPackage(manifest,bytes);
    check(package.has_value(),"expected verified shader package");
    return read_scene(manifest.parent_path()/"scene.render",&package->programs,package->scene);
}
void zoom(RenderScene& scene,float value) {
    for (auto& m:scene.materials) if (m.shader)
        for (auto& u:m.shader->uniforms) if (u.name=="zoom") u.value.slots[0].set_real(0,value);
}
bool equal(const Frame& a,const Frame& b) {
    return a.width==b.width && a.height==b.height && a.pixels.size()==b.pixels.size() &&
        !std::memcmp(a.pixels.data(),b.pixels.data(),a.pixels.size()*sizeof(Pixel));
}
}
int main(int argc,char** argv) try {
    check(argc==4,"usage: STREAM-MANIFEST CONTROL-MANIFEST BACKEND");
    auto writer=load(argv[1]), control=load(argv[2]);
    RenderOptions options;
    options.backend=parse_render_backend(argv[3]);
    check(options.backend!=RenderBackend::Auto,"explicit GPU backend required");
    RenderSession feedback(writer.scene,options), eager(control.scene,options);
    check(feedback.device().backend==options.backend && !feedback.device().known_software,"hardware backend required");
    const auto extent=256;
    auto frame=[&]{return feedback.render(extent,extent,writer.camera);};
    (void)frame();
    check(feedback.stats().resident_texture_bytes==21844 && feedback.temporal_pending(),"cold writer should start with the camera's coarse suffix, then schedule feedback");
    const auto coarse=frame();
    check(feedback.stats().resident_texture_bytes==4 && !feedback.temporal_pending(),"shader's 32.0 did not request the coarsest physical mip");
    zoom(writer.scene,4); zoom(control.scene,4);
    const auto eager_frame=eager.render(extent,extent,control.camera);
    check(!eager.stats().resident_texture_bytes && eager.stats().texture_uploads==1,"non-writer used the resident cache");
    check(equal(frame(),coarse) && feedback.stats().resident_texture_bytes==4 && feedback.temporal_pending(),
          "GPU feedback must follow shader execution, not mutate the current-frame texture");
    Frame refined;
    std::uint64_t last=4;
    for (int i=0;i<9;++i) {
        refined=frame();
        const auto bytes=feedback.stats().resident_texture_bytes;
        check(bytes>last,"queued fragment request did not increase actual physical mip payload");
        last=bytes;
    }
    check(last==1398100 && !feedback.temporal_pending() && !equal(coarse,refined) && equal(refined,eager_frame),
          "refinement did not expose matching texture detail at a fixed camera");
    const auto stable=feedback.stats();
    check(equal(frame(),refined) && feedback.stats().resident_texture_changes==stable.resident_texture_changes,
          "stable requested value reallocated the backing");
    auto hidden=writer.camera;hidden.cull_mask=0;
    feedback.render(extent,extent,hidden);
    check(!feedback.stats().resident_texture_backings,"hidden writer left a resident allocation");
    zoom(writer.scene,1);
    feedback.invalidate_textures();
    check(!feedback.stats().resident_texture_bytes,"reset did not clear actual backing");
    (void)frame();check(feedback.stats().resident_texture_bytes==21844,"reset retained a stale fine request");
    (void)frame();check(feedback.stats().resident_texture_bytes==4,"reset did not accept the new coarse request");
    RenderSession fresh(writer.scene,options);
    fresh.render(extent,extent,writer.camera);
    check(fresh.stats().resident_texture_bytes==21844,"separate renderer reused feedback from another Run");
    std::cout<<render_backend_name(feedback.device().backend)
        <<" fixed-camera GPU feedback: 21844 -> 4 -> 1398100 bytes; exact eager fine RGBA, stable reuse, mask eviction and reset\n";
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
