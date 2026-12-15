// SPDX-License-Identifier: MIT
#pragma once
#include "scene.hpp"

#include <bitset>

namespace domiro::scene_stencil {
inline SpatialStencil state(const SceneMaterial& material) {
    auto mask = material.shader && material.shader->code ? material.shader->code->stencil : SpatialStencil{};
    if (material.stencil_bits) mask.mask=mask.reference;
    return mask;
}
inline bool writer(SpatialStencilOp op) {
    return op==SpatialStencilOp::Write || op==SpatialStencilOp::WriteDepthFail;
}
inline bool alpha_prepass(const SceneMaterial& material) {
    return material.shader && material.shader->code && material.shader->code->spatial_depth_prepass_alpha;
}
inline bool visual_only(const SceneMaterial& material) {
    return material.shader && material.shader->code && material.shader->code->occlusion_visual_only();
}
inline bool has_alpha_prepass(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),alpha_prepass);
}
inline bool needs_raster_pick(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),
        [](const auto& m){return alpha_prepass(m) || visual_only(m);});
}
inline void validate_occlusion_quality(const RenderScene& scene,bool temporal) {
    if (temporal && has_alpha_prepass(scene))
        throw std::invalid_argument("depth_prepass_alpha does not support temporal AA");
}
inline bool enabled(const RenderScene& scene);
inline void validate_occlusion(const RenderScene& scene) {
    if (!needs_raster_pick(scene)) return;
    if (std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
        return m.shader && m.shader->code && m.shader->code->spatial_color.sample_coverage();
    })) throw std::invalid_argument("spatial occlusion does not support alpha-to-coverage sample ownership");
    if (has_alpha_prepass(scene)) {
        if (enabled(scene) || scene.fog || std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
            return m.shader && m.shader->code && (m.shader->code->reads_screen() || m.shader->code->reads_depth() ||
                m.shader->code->reads_normal_roughness() || m.shader->code->spatial_skin_diffusion);
        })) throw std::invalid_argument("depth_prepass_alpha does not support stencil, fog, skin diffusion, or viewport snapshots");
    }
    for (const auto& row:scene.triangles) {
        const auto& material=scene.materials.at(row.material);
        if ((alpha_prepass(material) || visual_only(material)) && (row.casts_shadow || row.receives_shadow || row.point_count))
            throw std::invalid_argument("occlusion materials require triangles without castShadow or receiveShadow");
    }
}
inline std::string_view wire_profile(const SceneMaterial& m) {
    if (m.stencil_bits) return "bits";
    if (state(m).op==SpatialStencilOp::WriteDepthFail) return "depth_fail";
    if (visual_only(m)) return m.shader->code->spatial_depth_test_inverted?"inverted":"occluded_read";
    if (alpha_prepass(m)) return "alpha_prepass";
    return {};
}
inline bool enabled(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
        return state(m).op!=SpatialStencilOp::None;
    });
}
inline void validate(const RenderScene& scene) {
    if (!enabled(scene)) return;
    if (scene.fog || !scene.particles.empty())
        throw std::invalid_argument("spatial stencil cannot be combined with fog or particles");
    const auto shadow_light=[](const auto& light) { return light.shadows && light.kind!=SceneLightKind::Directional; };
    if (shadow_light(scene.light) || std::any_of(scene.additional_lights.begin(),scene.additional_lights.end(),shadow_light))
        throw std::invalid_argument("spatial stencil cannot be combined with local shadows");
    for (const auto& row:scene.triangles) if (row.point_count)
        throw std::invalid_argument("spatial stencil cannot be combined with point meshes");
    const bool bit_mode=std::any_of(scene.materials.begin(),scene.materials.end(),
        [](const auto& m) { return m.stencil_bits; });
    std::bitset<256> writers,depth_fail_writers,readers,occluded_readers;
    unsigned write_bits=0, read_bits=0;
    for (const auto& m:scene.materials) {
        const auto* code=m.shader?m.shader->code.get():nullptr;
        if (m.toon_outline || m.shadow_only || (code && (code->reads_screen() || code->reads_depth() || code->shadow_to_opacity)))
            throw std::invalid_argument("spatial stencil cannot be combined with outlines, shadow compositing, or viewport samplers");
        const auto mask=state(m);
        if (mask.op==SpatialStencilOp::None) continue;
        if (!code || code->mode!=ShaderMode::Spatial || !code->uses_alpha || code->uses_discard || !m.blend || m.alpha_cutoff || !mask.reference)
            throw std::invalid_argument("spatial stencil requires standard ALPHA blend coverage and a nonzero reference");
        if (bit_mode) {
            if (!m.stencil_bits || mask.op==SpatialStencilOp::WriteDepthFail || visual_only(m) ||
                    (writer(mask.op) && (mask.reference & (mask.reference-1))))
                throw std::invalid_argument("stencilBits requires all stencil materials to opt in, with single-bit writers");
            if (writer(mask.op)) write_bits |= mask.reference; else read_bits |= mask.reference;
        } else if (mask.op==SpatialStencilOp::WriteDepthFail) depth_fail_writers.set(mask.reference);
        else if (mask.op==SpatialStencilOp::Write) writers.set(mask.reference);
        else (visual_only(m)?occluded_readers:readers).set(mask.reference);
    }
    if ((readers & ~writers).any()) throw std::invalid_argument("spatial stencil reader has no matching writer reference");
    if ((read_bits & ~write_bits) || (occluded_readers & ~depth_fail_writers).any() ||
        (writers & depth_fail_writers).any())
        throw std::invalid_argument("spatial stencil requires matching, non-colliding writer references");
}
inline void validate_quality(bool stencil,int samples,bool temporal,bool shadows) {
    if (stencil && (samples!=1 || temporal || shadows))
        throw std::invalid_argument("spatial stencil requires single-sample rendering without TAA or directional shadows");
}
} // namespace domiro::scene_stencil
