// SPDX-License-Identifier: MIT
#pragma once

#include "scene.hpp"
#include <algorithm>
#include <bitset>
#include <cstring>

namespace domiro {
inline BaseSampler spatial_sampler_state(const SpatialSampler& sampler) {
    const auto wrap=sampler.repeat ? SamplerWrap::repeat : SamplerWrap::clamp_to_edge;
    using Filter=SpatialSamplerFilter;
    // Godot Mobile's default sampler interpolates between mip levels even
    // when filter_nearest_mipmap selects nearest within each level.
    switch (sampler.filter) {
    case Filter::Nearest: return {wrap,wrap,SamplerMin::nearest,SamplerMag::nearest};
    case Filter::Linear: return {wrap,wrap,SamplerMin::linear,SamplerMag::linear};
    case Filter::NearestMipmap: return {wrap,wrap,SamplerMin::nearest_mipmap_linear,SamplerMag::nearest};
    case Filter::LinearMipmap: return {wrap,wrap,SamplerMin::linear_mipmap_linear,SamplerMag::linear};
    }
    throw std::invalid_argument("invalid spatial sampler filter");
}

inline bool valid_web_texture(std::string_view id,int width,int height) {
    return !id.empty() && id.size()<=96 &&
        id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._:-")==id.npos &&
        width>0 && height>0 && width<=4096 && height<=4096;
}

inline const std::shared_ptr<const CanvasRgbaFrame>& web_texture_frame(const WebTextureFrames* frames,std::size_t slot) {
    static const std::shared_ptr<const CanvasRgbaFrame> missing;
    return frames && !frames->empty() ? frames->at(slot) : missing;
}

// Compare to the image resident in this sampler cache, not the last CEF
// paint: a busy renderer can skip any number of intermediate publications.
struct WebDamage {
    std::uint32_t x,y,width,height;
};
inline WebDamage web_damage(const CanvasRgbaFrame& old,const CanvasRgbaFrame& next) {
    const auto w=next.width, h=next.height;
    if (old.width!=w || old.height!=h) return {0,0,w,h};
    std::uint32_t left=w,right=0,top=h,bottom=0;
    for (std::uint32_t y=0;y<h;++y) {
        const auto* a=old.rgba8.data()+4*w*y;
        const auto* b=next.rgba8.data()+4*w*y;
        if (!std::memcmp(a,b,4*w)) continue;
        top=std::min(top,y);
        bottom=y+1;
        // Only inspect columns outside the already dirty span.
        if (left && std::memcmp(a,b,4*left)) {
            std::uint32_t x=0;
            while (x<left && !std::memcmp(a+4*x,b+4*x,4)) ++x;
            left=x;
        }
        if (right<w && std::memcmp(a+4*right,b+4*right,4*(w-right))) {
            auto x=w;
            while (x>right && !std::memcmp(a+4*x-4,b+4*x-4,4)) --x;
            right=x;
        }
    }
    return bottom ? WebDamage{left,top,right-left,bottom-top} : WebDamage{};
}

inline void validate_scene_texture_data(const RenderScene& scene,const WebTextureFrames* frames) {
    if (frames && !frames->empty() && frames->size()!=scene.textures.size())
        throw std::invalid_argument("web frames must be indexed by scene texture slot");
    auto remaining=max_scene_texture_pixels;
    for (std::size_t slot=0;slot<scene.textures.size();++slot) {
        const auto& t=scene.textures[slot];
        const auto size=std::uint64_t(t.width)*t.height;
        const bool dynamic=t.camera_capture || !t.web_id.empty();
        if (t.width<1 || t.height<1 || t.width>max_texture_extent || t.height>max_texture_extent ||
            (dynamic ? !t.pixels.empty() : size!=t.pixels.size()) || size>remaining)
            throw std::invalid_argument("invalid scene texture or pixel budget exceeded");
        remaining-=size;
        const auto& frame=web_texture_frame(frames,slot);
        if (frame && (t.web_id.empty() || frame->width!=std::uint32_t(t.width) ||
                      frame->height!=std::uint32_t(t.height) || frame->rgba8.size()!=size*4))
            throw std::invalid_argument("web frame does not match its spatial texture slot");
    }
}

inline void validate_spatial_shader_textures(const RenderScene& scene) {
    std::array<std::string_view,8> web_ids{};
    auto next=web_ids.begin();
    std::uint64_t web_pixels=0;
    std::bitset<max_scene_textures> web_slots;
    for (std::size_t i=0;i<scene.textures.size();++i) {
        const auto& t=scene.textures[i];
        if (t.web_id.empty()) continue;
        if (!valid_web_texture(t.web_id,t.width,t.height) || next==web_ids.end() ||
            std::find(web_ids.begin(),next,t.web_id)!=next || t.camera_capture || t.camera_resident ||
            t.drawable || t.diffuse_bake || t.resident_mips || t.streaming_feedback || !t.pixels.empty())
            throw std::invalid_argument("invalid or duplicate spatial web texture");
        web_pixels+=std::uint64_t(t.width)*t.height;
        if (web_pixels>16*1024*1024) throw std::invalid_argument("web textures exceed 16 Mi pixels");
        *next++=t.web_id;
        web_slots.set(i);
    }
    if (web_slots.any()) {
        const auto require_static=[&](std::size_t i) {
            if (i<web_slots.size() && web_slots[i])
                throw std::invalid_argument("web textures require a spatial shader sampler");
        };
        for (const auto& m:scene.materials)
            for (auto i:{m.base_texture,m.lightmap,m.normal_texture}) require_static(i);
        for (const auto& pass:scene.texture_blits) {
            for (auto i:pass.sources) require_static(i);
            for (auto i:pass.targets) require_static(i);
        }
        for (const auto& probe:scene.reflection_probes) require_static(probe.texture);
        for (const auto& camera:scene.camera_textures) require_static(camera.slot);
    }
    std::bitset<max_scene_textures> mutable_targets;
    for (const auto& pass:scene.texture_blits) for (const auto index:pass.targets)
        if (index>=0 && std::size_t(index)<mutable_targets.size()) mutable_targets.set(std::size_t(index));
    bool normal_roughness = false;
    bool wireframe = false;
    for (const auto& material:scene.materials) if (material.shader) {
        const auto& program=*material.shader;
        if (!program.code || program.code->mode!=ShaderMode::Spatial ||
            program.code->spatial_samplers.size()>max_spatial_samplers)
            throw std::invalid_argument("invalid spatial material program");
        if (program.code->spatial_depth_test_disabled && !material.blend)
            throw std::invalid_argument("depth_test_disabled requires the spatial alpha queue");
        if (program.code->spatial_wireframe) {
            wireframe = true;
            if (material.blend || material.toon_outline || material.toon_interior_ink ||
                program.code->spatial_point_size || program.code->spatial_point_coord ||
                program.code->spatial_shadow_vertex || program.code->stencil.op!=SpatialStencilOp::None)
                throw std::invalid_argument("unsupported wireframe material or coverage");
        }
        const auto& samplers=program.code->spatial_samplers;
        for (std::size_t slot=0;slot<max_spatial_samplers;++slot) {
            const auto index=program.spatial_textures[slot];
            if (slot>=samplers.size()) {
                if (index!=-1) throw std::invalid_argument("spatial sampler binding has no declaration");
                continue;
            }
            (void)spatial_sampler_state(samplers[slot]);
            if (samplers[slot].screen) {
                if (index!=-1 || !material.blend || program.code->uses_discard)
                    throw std::invalid_argument("screen sampler must bind only the owned viewport in the spatial transparent pass");
                if (scene.fog) throw std::invalid_argument("spatial hint_screen_texture does not support volume fog composition");
                continue;
            }
            if (samplers[slot].depth) {
                if (index!=-1 || !material.blend || program.code->uses_discard || samplers[slot].srgb ||
                    samplers[slot].repeat || samplers[slot].filter!=SpatialSamplerFilter::Nearest)
                    throw std::invalid_argument("depth sampler must bind only the owned viewport's opaque depth with nearest filtering and clamp");
                if (scene.fog) throw std::invalid_argument("spatial hint_depth_texture does not support volume fog composition");
                continue;
            }
            if (samplers[slot].normal_roughness) {
                if (index!=-1 || !material.blend || program.code->uses_discard || samplers[slot].srgb ||
                    samplers[slot].repeat || samplers[slot].filter!=SpatialSamplerFilter::Nearest)
                    throw std::invalid_argument("normal/roughness sampler requires the owned opaque viewport, nearest filtering and clamp");
                normal_roughness = true;
                continue;
            }
            if (index<0 || std::size_t(index)>=scene.textures.size() || std::size_t(index)>=mutable_targets.size())
                throw std::invalid_argument("unknown or missing spatial sampler texture");
            if (mutable_targets.test(std::size_t(index)))
                throw std::invalid_argument("spatial sampler cannot reference a texture_blit target");
            web_slots.reset(std::size_t(index));
        }
    }
    if (web_slots.any()) throw std::invalid_argument("unused web texture in scene");
    if (wireframe) for (const auto& row : scene.triangles) {
        if (row.material>=scene.materials.size()) throw std::invalid_argument("unknown material in draw row");
        const auto& shader=scene.materials[row.material].shader;
        if (shader && shader->code->spatial_wireframe && (row.casts_shadow || row.point_count))
            throw std::invalid_argument("wireframe requires triangle geometry without castShadow");
    }
    if (normal_roughness) {
        if (scene.fog || !scene.particles.empty() ||
            std::any_of(scene.triangles.begin(),scene.triangles.end(),[](const auto& t) { return t.point_count!=0; }))
            throw std::invalid_argument("spatial normal/roughness does not support fog, particles or point meshes");
        for (const auto& material : scene.materials) {
            const auto* code = material.shader ? material.shader->code.get() : nullptr;
            if (material.toon_outline || material.shadow_only ||
                (code && (code->stencil.op!=SpatialStencilOp::None || code->shadow_to_opacity || code->spatial_wireframe)))
                throw std::invalid_argument("spatial normal/roughness does not support outlines, shadow-only materials, stencil or wireframe");
            if (code && !material.blend && (!code->metadata.count("opaque_surface") ||
                !code->find_stage(ShaderBackend::Vk,"opaque_surface")))
                throw std::invalid_argument("opaque shader has no authenticated normal/roughness producer; rebuild the scene package");
        }
    }
}
} // namespace domiro
