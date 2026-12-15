// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace domiro;
namespace {
void check(bool condition,const char* message) { if (!condition) throw std::runtime_error(message); }
bool equal(const Frame& a,const Frame& b) {
    return a.width==b.width && a.height==b.height && a.pixels.size()==b.pixels.size() &&
        std::memcmp(a.pixels.data(),b.pixels.data(),a.pixels.size()*sizeof(Pixel))==0;
}
std::uint64_t payload(unsigned size) {
    std::uint64_t bytes=0;
    for (;size;size/=2) bytes+=std::uint64_t(size)*size*sizeof(Pixel);
    return bytes;
}
}
int main(int argc,char** argv) try {
    check(argc==6,"usage: domiro-resident-texture-smoke NEAR.render FAR.render CUT.render EAGER.render vulkan|opengl");
    auto resident=read_scene(argv[1]);
    const auto near_view=resident.camera;
    const auto far_view=read_scene(argv[2]).camera, off=read_scene(argv[3]).camera;
    auto eager=read_scene(argv[4]);
    RenderOptions options;
    const auto backend=std::string_view(argv[5]);
    check(backend=="vulkan" || backend=="opengl","explicit backend required");
    options.backend=backend=="vulkan" ? RenderBackend::Vulkan : RenderBackend::OpenGL;
    constexpr int extent=256;
    const auto coarse=payload(64);
    {
        RenderSession ordinary(eager.scene,options),session(resident.scene,options);
        check(session.device().backend==options.backend && !session.device().known_software,"hardware backend required");
        auto far=session.render(extent,extent,far_view);
        const auto far_bytes=session.stats().resident_texture_bytes;
        check(far_bytes>0 && far_bytes<coarse && session.stats().resident_texture_backings==1,
              "far camera should allocate only a small suffix");
        std::cout<<format_render_device(session.device())<<"\nfar="<<far_bytes;
        // Explicit cut discards the old plan, not the immutable CPU texture.
        session.reset_temporal_history();
        const auto first=session.render(extent,extent,near_view);
        check(session.stats().resident_texture_bytes==coarse && session.temporal_pending(),"near cut did not start coarse");
        std::cout<<" near="<<coarse;
        Frame refined;
        for (auto size:{128u,256u,512u}) {
            const auto before=session.stats();
            refined=session.render(extent,extent,near_view);
            const auto after=session.stats();
            const auto bytes=payload(size);
            check(after.resident_texture_bytes==bytes && after.resident_texture_backings==1 &&
                after.resident_texture_changes==before.resident_texture_changes+1 &&
                after.resident_texture_uploaded_bytes==before.resident_texture_uploaded_bytes+bytes,
                "refine must upload one physically larger image per frame");
            std::cout<<","<<bytes;
        }
        check(!session.temporal_pending(),"stationary near view did not converge");
        const auto le=ordinary.render(extent,extent,near_view);
        check(!equal(first,refined) && equal(refined,le),"coarse is not visually distinct, or full residency differs from eager nearest reference");
        check(ordinary.stats().resident_texture_backings==0 && ordinary.stats().texture_uploads==1,
              "default texture path entered residency or re-uploaded");
        const auto stable=session.stats();
        check(equal(session.render(extent,extent,near_view),refined) &&
              session.stats().resident_texture_changes==stable.resident_texture_changes &&
              session.stats().resident_texture_uploaded_bytes==stable.resident_texture_uploaded_bytes,"stationary redraw churned or changed pixels");
        check(equal(session.render(extent,extent,far_view),far) && session.stats().resident_texture_bytes==far_bytes,
              "returning far did not shrink actual backing or recover image");
        session.render(extent,extent,off);
        check(!session.stats().resident_texture_backings && !session.stats().resident_texture_bytes,"cut away did not release image");
        session.render(extent,extent,near_view);
        check(session.stats().resident_texture_bytes==coarse,"post-eviction allocation did not start coarse");
        session.invalidate_textures();
        check(!session.stats().resident_texture_bytes,"invalidate retained physical resident images");
        check(equal(session.render(extent,extent,near_view),first),"invalidate did not rebuild from immutable package data");
        std::cout<<" far-again="<<far_bytes<<" off=0 invalidated=0: exact eager nearest parity after refinement\n";
    }
    // Test the neutral producer with two actual offscreen views that would
    // fight for the same backing if each capture independently made a plan.
    for (const auto& camera:{near_view,far_view}) {
        const auto slot=resident.scene.textures.size();
        resident.scene.textures.push_back({extent,extent,{},std::nullopt,true});
        resident.scene.camera_textures.push_back({slot,camera});
    }
    RenderSession split(resident.scene,options);
    for (auto size:{64u,128u,256u,512u}) {
        const auto before=split.stats();
        split.render(extent,extent,off);
        check(split.stats().resident_texture_bytes==0 && split.stats().capture_resident_texture_backings==1 &&
            split.stats().capture_resident_texture_bytes==payload(size) &&
            split.stats().capture_resident_texture_changes==before.capture_resident_texture_changes+1,
            "capture residency must converge once per main frame across both camera footprints");
    }
    const auto stable=split.stats();
    split.render(extent,extent,off);
    check(!split.temporal_pending() && split.stats().capture_resident_texture_changes==stable.capture_resident_texture_changes,
          "two stable feeds did not share one stable producer backing");
    for (auto& capture:resident.scene.camera_textures) capture.camera=off;
    split.render(extent,extent,off);
    check(!split.stats().capture_resident_texture_backings && !split.stats().capture_resident_texture_bytes,
          "capture cache did not evict after the last view stopped demanding the texture");
    std::cout<<"two feed views: one physical chain, one refinement/main frame; capture cut=0\n";
    return 0;
} catch (const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; }
