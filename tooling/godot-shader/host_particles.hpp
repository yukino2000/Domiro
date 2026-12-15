// SPDX-License-Identifier: MIT
#pragma once

#include "host_mode.hpp"

namespace domiro_shader {
inline const HostMode particles_mode{
    "particles", RSE::SHADER_PARTICLES,
    [](HostContext& ctx) {
        auto& defaults = ctx.defaults;
        auto& actions = ctx.actions;
        actions.entry_point_stages["start"] = ShaderCompiler::STAGE_COMPUTE;
        actions.entry_point_stages["process"] = ShaderCompiler::STAGE_COMPUTE;
        const std::pair<const char*, const char*> builtin[]{
            {"TRANSFORM", "domiro_transform"}, {"VELOCITY", "domiro_velocity"},
            {"COLOR", "domiro_color"}, {"CUSTOM", "domiro_custom"}, {"ACTIVE", "domiro_active"},
            {"MASS", "domiro_mass"}, {"INDEX", "domiro_index"}, {"NUMBER", "domiro_number"},
            {"TIME", "domiro_time"}, {"DELTA", "domiro_delta"}, {"LIFETIME", "domiro_lifetime"},
            {"RESTART", "domiro_restart"}, {"RESTART_POSITION", "domiro_restart_position"},
            {"RESTART_ROT_SCALE", "domiro_restart_rot_scale"}, {"RESTART_VELOCITY", "domiro_restart_velocity"},
            {"RESTART_COLOR", "domiro_restart_color"}, {"RESTART_CUSTOM", "domiro_restart_custom"},
            {"RANDOM_SEED", "domiro_seed"}, {"EMISSION_TRANSFORM", "domiro_emission_transform"},
            {"AMOUNT_RATIO", "emitter_ratio.x"}, {"EMITTER_VELOCITY", "domiro_emitter_velocity"},
            {"INTERPOLATE_TO_END", "emitter_ratio.y"},
            {"USERDATA1", "domiro_userdata[0]"}, {"USERDATA2", "domiro_userdata[1]"},
            {"USERDATA3", "domiro_userdata[2]"}, {"USERDATA4", "domiro_userdata[3]"},
            {"COLLIDED", "domiro_collided"}, {"COLLISION_NORMAL", "domiro_collision_normal"},
            {"COLLISION_DEPTH", "domiro_collision_depth"},
            {"ATTRACTOR_FORCE", "domiro_attractor_force"},
            {"USERDATA5", "domiro_userdata[4]"}, {"USERDATA6", "domiro_userdata[5]"},
            {"FLAG_EMIT_POSITION", "DOMIRO_EMIT_POSITION"}, {"FLAG_EMIT_ROT_SCALE", "DOMIRO_EMIT_ROT_SCALE"},
            {"FLAG_EMIT_VELOCITY", "DOMIRO_EMIT_VELOCITY"}, {"FLAG_EMIT_COLOR", "DOMIRO_EMIT_COLOR"},
            {"FLAG_EMIT_CUSTOM", "DOMIRO_EMIT_CUSTOM"}, {"emit_subparticle", "domiro_emit_subparticle"},
        };
        for (const auto& [source, target] : builtin) defaults.renames[source] = target;
        defaults.render_mode_defines["disable_velocity"] = "#define DOMIRO_DISABLE_VELOCITY\n";
    },
    [](const ShaderLanguage::ShaderNode& shader, HostContext& ctx, std::string& error) {
        ctx.flags["disableVelocity"] = false;
        ctx.flags["collisionUseScale"] = false;
        ctx.flags["supportsSubemitters"] = true;
        ctx.flags["supportsAttractors"] = true;
        ctx.flags["supportsParticleMetadata"] = true;
        ctx.flags["supportsParticleSource"] = true;
        if (!shader.stencil_modes.is_empty() || !shader.varyings.is_empty()) {
            error = "stencil and varyings are not supported by the particles profile";
            return false;
        }
        if (!shader.functions.has("start") && !shader.functions.has("process")) {
            error = "particles requires a start() or process() entry point";
            return false;
        }
        for (const StringName& mode : shader.render_modes) {
            if (mode != "disable_velocity" && mode != "disable_force" && mode != "collision_use_scale" && mode != "keep_data") {
                const auto name = String(mode).utf8();
                error = std::string("unsupported particles render mode '") + name.get_data() + "'";
                return false;
            }
            if (mode == "disable_velocity") ctx.flags["disableVelocity"] = true;
            if (mode == "collision_use_scale") ctx.flags["collisionUseScale"] = true;
        }
        return true;
    },
};
} // namespace domiro_shader
