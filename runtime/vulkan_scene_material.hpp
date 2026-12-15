// SPDX-License-Identifier: MIT
#pragma once

#include "camera.hpp"
#include "gpu.hpp"
#include "scene.hpp"
#include "scene_light_uniforms.hpp"

#include <vulkan/vulkan_core.h>

#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace domiro::vulkan_scene {

enum class DrawPass : std::int32_t { Opaque = 0, Outline = 1, Blend = 2, MaskPick = 3, Flat = 4 };
using Float4 = std::array<float, 4>;
using Int4 = std::array<std::int32_t, 4>;

struct alignas(16) SceneUniforms {
    std::array<Float4, max_scene_lights> light_direction{}, light_energy{};
    std::array<Float4, 3> outline_delta{};
    Int4 controls{};
    std::array<Float4, 5> camera_rows{};
    Float4 viewport_time{};
    Float4 ambient{};
    std::array<Float4, max_scene_lights> light_position_range{}, light_shape{};
    std::array<std::uint32_t,4> camera_layers{};
};
struct alignas(16) MaterialUniforms {
    Float4 base_factor{}, outline_style{}, ink_style{};
    Int4 controls{};
    Float4 alpha_cutoff_pad{};
    std::array<Float4, max_toon_bands> toon_bands{};
    std::array<Float4, max_fragment_nodes> fragment_rows{};
    Float4 surface_style{}, surface_flow_coat{};
    Float4 transmission_tint{}, transmission_params{};
    Int4 diffuse_mode{};
    Float4 diffuse_min{}, diffuse_max{};
};
static_assert(max_scene_lights == 8 && max_toon_bands == 8 && max_fragment_nodes == 16);
static_assert(offsetof(SceneUniforms, light_energy) == 128 &&
              offsetof(SceneUniforms, outline_delta) == 256 && offsetof(SceneUniforms, controls) == 304 &&
              offsetof(SceneUniforms, camera_rows) == 320 && offsetof(SceneUniforms, viewport_time) == 400 &&
              offsetof(SceneUniforms, ambient) == 416 &&
              offsetof(SceneUniforms, light_position_range) == 432 && offsetof(SceneUniforms, light_shape) == 560 &&
              offsetof(SceneUniforms, camera_layers) == 688);
static_assert(sizeof(MaterialUniforms) == 576 && offsetof(MaterialUniforms, diffuse_mode)==528 && offsetof(MaterialUniforms, outline_style) == 16 &&
              offsetof(MaterialUniforms, ink_style) == 32 && offsetof(MaterialUniforms, controls) == 48 &&
              offsetof(MaterialUniforms, alpha_cutoff_pad) == 64 && offsetof(MaterialUniforms, toon_bands) == 80 &&
              offsetof(MaterialUniforms, fragment_rows) == 208 && offsetof(MaterialUniforms, surface_style) == 464);

inline SceneUniforms pack_scene_uniforms(const RenderScene& source, const CameraView& view,
                                         bool scene_radiance, bool camera_projects_world) {
    if (source.additional_lights.size() >= max_scene_lights) throw std::invalid_argument("too many scene lights");
    const auto count = source.additional_lights.size() + 1;
    SceneUniforms packed;
    if (!std::isfinite(source.shader_time)) throw std::invalid_argument("non-finite spatial shader TIME");
    packed.viewport_time = {float(view.viewport().width), float(view.viewport().height), source.shader_time, 0};
    packed.camera_layers[0] = view.cull_mask();
    const auto& ambient = view.ambient() ? view.ambient() : source.ambient;
    if (ambient) {
        if (!ambient->valid() || (ambient->source == AmbientSource::Sky && !source.sky))
            throw std::invalid_argument("invalid view ambient environment");
        if (ambient->enabled) {
            const auto energy = ambient->intensity;
            if (ambient->source == AmbientSource::Sky)
                packed.ambient[3] = source.ambient_inherited && !view.ambient() ? -energy : energy;
            else packed.ambient = {ambient->color.x * energy, ambient->color.y * energy, ambient->color.z * energy, 0};
        }
    } else if (source.sky) {
        // Legacy authored spatial shaders receive sky by default; the ordinary
        // raster material only opts into sky after an environment is authored.
        packed.ambient[3] = -1;
    }
    const bool authored_view=std::any_of(source.materials.begin(),source.materials.end(),[](const auto& material) {
        return material.diffuse_dims[0]!=0 || (material.shader && material.shader->code && material.shader->code->spatial_view);
    });
    packed.controls = {static_cast<std::int32_t>(count), scene_radiance, camera_projects_world, authored_view};
    if (std::any_of(source.materials.begin(),source.materials.end(),[](const auto& material) {
        return material.normal_texture>=0 || material.anisotropy!=0 || material.clearcoat>0;
    })) packed.controls[3] = 1;
    const auto& rows = view.projection_rows();
    for (std::size_t i = 0; i < count; ++i) {
        const auto& light = i == 0 ? source.light : source.additional_lights[i - 1];
        const auto data = pack_scene_light(light, rows);
        packed.light_direction[i] = data.direction;
        packed.light_energy[i] = data.energy;
        packed.light_position_range[i] = data.position_range;
        packed.light_shape[i] = data.shape;
        if (light.kind != SceneLightKind::Directional) packed.controls[3] = 1;
    }
    constexpr double max_float = std::numeric_limits<float>::max();
    const auto narrow = [=](double x) {
        if (!(x >= -max_float && x <= max_float)) throw std::invalid_argument("Vulkan clip coordinate out of float range");
        return static_cast<float>(x);
    };
    if (std::any_of(source.materials.begin(), source.materials.end(), [](const auto& m) { return m.toon_outline.has_value(); })) {
        constexpr std::array<Vec3, 3> axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        for (std::size_t i = 0; i < axes.size(); ++i) {
            const auto d = view.clip_direction(axes[i]);
            packed.outline_delta[i] = {narrow(d.x), narrow(d.y), narrow(d.z), narrow(d.w)};
        }
    }
    if (camera_projects_world || packed.controls[3] ||
        std::any_of(source.materials.begin(),source.materials.end(),
            [](const auto& material) { return material.diffuse_dims[0] || (material.shader && material.shader->code &&
                (material.shader->code->uses_vertex || material.shader->code->spatial_pass_inputs)); })) {
        for (std::size_t i = 0; i < rows.size(); ++i) packed.camera_rows[i/4][i%4] = narrow(rows[i]);
    }
    return packed;
}

// Call after scene validation so bounded arrays and FragmentOp indices are valid.
inline MaterialUniforms pack_material_uniforms(const SceneMaterial& source, bool painted_color = false) {
    MaterialUniforms packed;
    packed.base_factor = source.base_color;
    if (const auto& style = source.toon_outline) {
        packed.outline_style = {style->color.x, style->color.y, style->color.z, style->thickness};
    }
    if (const auto& style = source.toon_interior_ink) {
        packed.ink_style = {style->color.x, style->color.y, style->color.z, style->width_px};
    }
    packed.controls = {source.base_texture >= 0, source.lightmap >= 0,
        static_cast<std::int32_t>(source.toon_ramp.size()), static_cast<std::int32_t>(source.fragment.size())};
    packed.alpha_cutoff_pad[0] = source.alpha_cutoff.value_or(-1.0f);
    packed.alpha_cutoff_pad[1] = source.vertex_color_as_albedo && painted_color;
    packed.alpha_cutoff_pad[2] = source.vertex_color_as_albedo && source.blend;
    packed.surface_style = {source.normal_texture>=0 ? source.normal_scale : 0.f,
        source.anisotropy, source.roughness, source.clearcoat};
    packed.surface_flow_coat = {source.anisotropy_flow[0], source.anisotropy_flow[1], source.clearcoat_roughness, source.shadow_only ? 1.f : 0.f};
    packed.transmission_tint=source.transmission_tint;
    packed.transmission_params={source.transmission_depth,source.transmission_boost,0,0};
    if (source.baked_diffuse) {
        const auto dims=source.diffuse_dims;
        packed.diffuse_mode={dims[0]?2:1,dims[0],dims[1],dims[2]};
        packed.diffuse_min={source.diffuse_min.x,source.diffuse_min.y,source.diffuse_min.z,0};
        packed.diffuse_max={source.diffuse_max.x,source.diffuse_max.y,source.diffuse_max.z,0};
    }
    for (std::size_t i = 0; i < source.toon_ramp.size(); ++i) {
        const auto& band = source.toon_ramp[i];
        packed.toon_bands[i] = {band.min_dot, band.color.x, band.color.y, band.color.z};
    }
    for (std::size_t i = 0; i < source.fragment.size(); ++i) {
        const auto& node = source.fragment[i];
        auto& row = packed.fragment_rows[i];
        row[0] = static_cast<float>(node.op);
        if (node.op == FragmentOp::constant) {
            row[1] = node.literal.x; row[2] = node.literal.y; row[3] = node.literal.z;
        } else {
            for (int k = 0; k < fragment_arity(node.op); ++k) row[k+1] = static_cast<float>(node.refs[k]);
        }
    }
    return packed;
}

inline BaseSampler inherited_sampler(TextureFilter filter) {
    constexpr auto clamp = SamplerWrap::clamp_to_edge;
    switch (filter) {
    case TextureFilter::Nearest: return {clamp, clamp, SamplerMin::nearest, SamplerMag::nearest};
    case TextureFilter::Linear: return {clamp, clamp, SamplerMin::linear, SamplerMag::linear};
    case TextureFilter::LinearMipmap: return {clamp, clamp, SamplerMin::linear_mipmap_linear, SamplerMag::linear};
    }
    throw std::invalid_argument("invalid texture filter");
}

inline bool sampler_uses_mips(SamplerMin filter) {
    return filter != SamplerMin::nearest && filter != SamplerMin::linear;
}

// VkSampler separates within-level and mip selection. For non-mip filters GL
// still chooses min vs. mag by footprint; restrict the mip selection to zero
// without switching a positive LOD onto the magnification side of the boundary.
inline VkSamplerCreateInfo material_sampler_info(const BaseSampler& sampler) {
    const auto wrap = [](SamplerWrap mode) {
        switch (mode) {
        case SamplerWrap::repeat: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case SamplerWrap::mirrored_repeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case SamplerWrap::clamp_to_edge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        default: throw std::invalid_argument("invalid texture wrap mode");
        }
    };
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.addressModeU = wrap(sampler.wrap_s);
    info.addressModeV = wrap(sampler.wrap_t);
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    switch (sampler.mag_filter) {
    case SamplerMag::nearest: info.magFilter = VK_FILTER_NEAREST; break;
    case SamplerMag::linear: info.magFilter = VK_FILTER_LINEAR; break;
    default: throw std::invalid_argument("invalid texture magnification filter");
    }
    switch (sampler.min_filter) {
    case SamplerMin::nearest: case SamplerMin::nearest_mipmap_nearest: case SamplerMin::nearest_mipmap_linear:
        info.minFilter = VK_FILTER_NEAREST; break;
    case SamplerMin::linear: case SamplerMin::linear_mipmap_nearest: case SamplerMin::linear_mipmap_linear:
        info.minFilter = VK_FILTER_LINEAR; break;
    default: throw std::invalid_argument("invalid texture minification filter");
    }
    info.mipmapMode = sampler.min_filter == SamplerMin::nearest_mipmap_linear ||
                      sampler.min_filter == SamplerMin::linear_mipmap_linear
        ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    // Vulkan's OpenGL-compatibility recipe uses 0.25 with nearest mip mode.
    info.maxLod = sampler_uses_mips(sampler.min_filter) ? VK_LOD_CLAMP_NONE : 0.25f;
    return info;
}

inline constexpr VkFormat base_texture_format = VK_FORMAT_B8G8R8A8_SRGB;
inline constexpr VkFormat bake_texture_format = VK_FORMAT_B8G8R8A8_UNORM;

} // namespace domiro::vulkan_scene
