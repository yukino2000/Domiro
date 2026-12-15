// SPDX-License-Identifier: MIT
#pragma once

#include "host_mode.hpp"

namespace domiro_shader {
inline const HostMode sky_mode{
    "sky", RSE::SHADER_SKY,
    [](HostContext &ctx) {
        auto &renames = ctx.defaults.renames;
        renames["TIME"] = "domiro_state.eye_time.w";
        renames["POSITION"] = "domiro_state.eye_time.xyz";
        renames["RADIANCE"] = "domiro_radiance";
        ctx.defaults.custom_samplers["RADIANCE"] = "domiro_sky_sampler";
        renames["AT_HALF_RES_PASS"] = "domiro_at_half";
        renames["AT_QUARTER_RES_PASS"] = "domiro_at_quarter";
        renames["AT_CUBEMAP_PASS"] = "domiro_at_cube";
        renames["COLOR"] = "domiro_color";
        renames["ALPHA"] = "domiro_alpha";
        renames["EYEDIR"] = "domiro_eye_dir";
        renames["SCREEN_UV"] = "domiro_screen_uv";
        renames["FRAGCOORD"] = "gl_FragCoord";
        renames["SKY_COORDS"] = "domiro_sky_uv";
        renames["HALF_RES_COLOR"] = "domiro_half_color";
        renames["QUARTER_RES_COLOR"] = "domiro_quarter_color";
        renames["FOG"] = "domiro_fog";
        for (int i = 0; i < 4; ++i) {
            const String prefix = String("LIGHT") + itos(i);
            const String direction = String("domiro_state.light_direction[") + itos(i) + "]";
            const String color = String("domiro_state.light_color[") + itos(i) + "]";
            renames[prefix + "_ENABLED"] = "(" + direction + ".w > 0.0)";
            renames[prefix + "_DIRECTION"] = direction + ".xyz";
            renames[prefix + "_ENERGY"] = direction + ".w";
            renames[prefix + "_COLOR"] = color + ".xyz";
            renames[prefix + "_SIZE"] = color + ".w";
        }
        ctx.actions.entry_point_stages["sky"] = ShaderCompiler::STAGE_FRAGMENT;
    },
    [](const ShaderLanguage::ShaderNode &shader, HostContext &ctx, std::string &error) {
        if (!shader.functions.has("sky")) {
            error = "the sky host requires a sky() entry point";
            return false;
        }
        bool half = false;
        bool quarter = false;
        bool debanding = false;
        bool disable_fog = false;
        for (const StringName &mode : shader.render_modes) {
            if (mode == "use_half_res_pass") half = true;
            else if (mode == "use_quarter_res_pass") quarter = true;
            else if (mode == "use_debanding") debanding = true;
            else if (mode == "disable_fog") disable_fog = true;
            else {
                error = "unsupported sky render mode";
                return false;
            }
        }
        for (const auto &entry : shader.uniforms) {
            if (entry.value.scope == Uniform::SCOPE_INSTANCE) {
                error = "the sky host does not have instance uniforms";
                return false;
            }
        }
        ctx.flags["half"] = half;
        ctx.flags["quarter"] = quarter;
        ctx.flags["debanding"] = debanding;
        ctx.flags["disableFog"] = disable_fog;
        return true;
    },
};
} // namespace domiro_shader
