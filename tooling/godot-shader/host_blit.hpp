// SPDX-License-Identifier: MIT
#pragma once

#include "host_mode.hpp"

namespace domiro_shader {

inline void configure_blit(HostContext &host) {
    auto &names = host.defaults.renames;
    names["UV"] = "domiro_blit_uv";
    names["FRAGCOORD"] = "gl_FragCoord";
    names["MODULATE"] = "domiro_blit.modulate";
    names["TIME"] = "domiro_blit.time";
    names["COLOR0"] = "domiro_blit_color0";
    names["COLOR1"] = "domiro_blit_color1";
    names["COLOR2"] = "domiro_blit_color2";
    names["COLOR3"] = "domiro_blit_color3";
    host.actions.entry_point_stages["blit"] = ShaderCompiler::STAGE_FRAGMENT;
    host.texture_aliases[Uniform::HINT_BLIT_SOURCE0] = "source0";
    host.texture_aliases[Uniform::HINT_BLIT_SOURCE1] = "source1";
    host.texture_aliases[Uniform::HINT_BLIT_SOURCE2] = "source2";
    host.texture_aliases[Uniform::HINT_BLIT_SOURCE3] = "source3";
    host.allow_discard = true;
}

inline bool validate_blit(const ShaderLanguage::ShaderNode &shader, HostContext &host, std::string &error) {
    if (!shader.functions.has("blit")) {
        error = "texture_blit requires a blit() entry point";
        return false;
    }
    const char* blend = "disabled";
    bool seen_blend = false;
    for (const auto &mode : shader.render_modes) {
        const char *selected = nullptr;
        if (mode == "blend_disabled") selected = "disabled";
        else if (mode == "blend_mix") selected = "mix";
        else if (mode == "blend_add") selected = "add";
        else if (mode == "blend_sub") selected = "sub";
        else if (mode == "blend_mul") selected = "mul";
        else if (mode == "blend_premul_alpha") selected = "premul_alpha";
        if (!selected || seen_blend) {
            error = "texture_blit expects at most one supported blend mode";
            return false;
        }
        seen_blend = true;
        blend = selected;
    }
    for (const auto &item : shader.uniforms) {
        const Uniform &uniform = item.value;
        if (uniform.scope == Uniform::SCOPE_INSTANCE || uniform.array_size ||
            (uniform.is_texture() && (uniform.scope != Uniform::SCOPE_LOCAL || uniform.type != ShaderLanguage::TYPE_SAMPLER2D ||
                                      !host.texture_aliases.contains(uniform.hint)))) {
            error = "texture_blit supports local/global numeric uniforms and local sampler2D hint_blit_source0..3";
            return false;
        }
        if (uniform.is_texture() && uniform.filter != ShaderLanguage::FILTER_DEFAULT &&
            uniform.filter != ShaderLanguage::FILTER_NEAREST && uniform.filter != ShaderLanguage::FILTER_LINEAR &&
            uniform.filter != ShaderLanguage::FILTER_NEAREST_MIPMAP && uniform.filter != ShaderLanguage::FILTER_LINEAR_MIPMAP) {
            error = "texture_blit does not support anisotropic samplers";
            return false;
        }
    }
    host.flags["blend"] = std::string(blend);
    return true;
}

inline constexpr HostMode blit_mode{"texture_blit", RSE::SHADER_TEXTURE_BLIT, configure_blit, validate_blit};

} // namespace domiro_shader
