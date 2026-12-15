// SPDX-License-Identifier: MIT
#pragma once

#include "host_mode.hpp"

namespace domiro_shader {

// Uses the upstream parser, AST validation, usage tracking, and stage codegen.
inline void configure_canvas_host(HostContext& host) {
    auto& defaults = host.defaults;
    auto& actions = host.actions;
    host.allow_discard = true;
    defaults.renames["VERTEX"] = "domiro_vertex";
    defaults.renames["UV"] = "domiro_uv";
    defaults.renames["COLOR"] = "domiro_color";
    defaults.renames["TEXTURE"] = "domiro_texture";
    defaults.custom_samplers["TEXTURE"] = "";
    defaults.renames["TEXTURE_PIXEL_SIZE"] = "domiro_texture_pixel_size";
    defaults.renames["FRAGCOORD"] = "domiro_fragcoord";
    defaults.renames["SCREEN_UV"] = "domiro_screen_uv";
    defaults.renames["SCREEN_PIXEL_SIZE"] = "domiro_screen_pixel_size";
    defaults.renames["MODEL_MATRIX"] = "domiro_model_matrix";
    defaults.renames["CANVAS_MATRIX"] = "domiro_canvas_matrix";
    defaults.renames["SCREEN_MATRIX"] = "domiro_screen_matrix";
    defaults.renames["AT_LIGHT_PASS"] = "false";
    defaults.renames["TIME"] = "domiro_time";
    defaults.renames["VERTEX_ID"] = "domiro_vertex_id";
    defaults.renames["INSTANCE_ID"] = "domiro_instance_id";
    defaults.renames["INSTANCE_CUSTOM"] = "domiro_quad_attribute_zero";
    defaults.renames["CUSTOM0"] = "domiro_quad_attribute_zero";
    defaults.renames["CUSTOM1"] = "domiro_quad_attribute_zero";
    defaults.renames["REGION_RECT"] = "domiro_region_rect";
    defaults.renames["NORMAL_MAP"] = "domiro_normal_map";
    defaults.renames["NORMAL_MAP_DEPTH"] = "domiro_normal_map_depth";
    defaults.renames["NORMAL_TEXTURE"] = "domiro_normal_texture";
    defaults.renames["SPECULAR_SHININESS_TEXTURE"] = "domiro_specular_texture";
    defaults.renames["SPECULAR_SHININESS"] = "domiro_specular_shininess";
    defaults.custom_samplers["NORMAL_TEXTURE"] = "";
    defaults.custom_samplers["SPECULAR_SHININESS_TEXTURE"] = "";
    host.track_usage("SPECULAR_SHININESS", "canvasSpecular");
    host.track_usage("NORMAL_MAP", "canvasNormalMap");
    defaults.renames["SHADOW_VERTEX"] = "domiro_shadow_vertex";
    defaults.renames["SHADOW_MODULATE"] = "domiro_shadow_modulate";
    defaults.renames["screen_uv_to_sdf"] = "domiro_screen_uv_to_sdf";
    defaults.renames["sdf_to_screen_uv"] = "domiro_sdf_to_screen_uv";
    defaults.renames["texture_sdf"] = "domiro_texture_sdf";
    defaults.renames["texture_sdf_normal"] = "domiro_texture_sdf_normal";
    defaults.renames["NORMAL"] = "domiro_normal";
    defaults.renames["LIGHT_VERTEX"] = "domiro_light_vertex";
    defaults.renames["LIGHT"] = "domiro_light";
    defaults.renames["LIGHT_COLOR"] = "domiro_light_color";
    defaults.renames["LIGHT_POSITION"] = "domiro_light_position";
    defaults.renames["LIGHT_DIRECTION"] = "domiro_light_direction";
    defaults.renames["LIGHT_ENERGY"] = "domiro_light_energy";
    defaults.renames["LIGHT_IS_DIRECTIONAL"] = "domiro_light_is_directional";
    host.track_usage("NORMAL", "canvasNormal");
    actions.entry_point_stages["vertex"] = ShaderCompiler::STAGE_VERTEX;
    actions.entry_point_stages["fragment"] = ShaderCompiler::STAGE_FRAGMENT;
    actions.entry_point_stages["light"] = ShaderCompiler::STAGE_FRAGMENT;
}

inline bool validate_canvas_host(const ShaderLanguage::ShaderNode& shader, HostContext& host, std::string& error) {
    bool unshaded = false, light_only = false;
    bool skip = false, world = false;
    std::string blend = "mix";
    for (const StringName& mode : shader.render_modes) {
        if (mode == "unshaded") { unshaded = true; continue; }
        if (mode == "light_only") { light_only = true; continue; }
        if (mode == "skip_vertex_transform") { skip = true; continue; }
        if (mode == "world_vertex_coords") { world = true; continue; }
        if (mode == "blend_mix") continue;
        if (mode == "blend_add") { blend = "add"; continue; }
        if (mode == "blend_sub") { blend = "sub"; continue; }
        if (mode == "blend_mul") { blend = "mul"; continue; }
        if (mode == "blend_premul_alpha") { blend = "premul_alpha"; continue; }
        if (mode == "blend_disabled") { blend = "disabled"; continue; }
        const auto name = String(mode).utf8();
        error = "unsupported canvas_item render mode '" + std::string(name.get_data(), name.length()) + "'";
        return false;
    }
    if (!shader.stencil_modes.is_empty() || !shader.varyings.is_empty()) {
        error = "canvas_item stencil modes and custom varyings are not supported";
        return false;
    }
    if (unshaded && light_only) {
        error = "canvas_item cannot be both unshaded and light_only";
        return false;
    }
    host.flags["canvasLighting"] = std::string(unshaded ? "unshaded" : light_only ? "light_only" : "lit");
    host.flags["canvasCustomLight"] = shader.functions.has("light");
    host.flags["canvasVertexSpace"] = std::string(world ? "world" : skip ? "skip" : "local");
    host.flags["canvasBlend"] = blend;
    return true;
}

inline constexpr HostMode canvas_host{
    "canvas_item", RSE::SHADER_CANVAS_ITEM, configure_canvas_host, validate_canvas_host
};

} // namespace domiro_shader
