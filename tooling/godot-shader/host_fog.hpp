// SPDX-License-Identifier: MIT
#pragma once

#include "host_mode.hpp"

namespace domiro_shader {
inline void configure_fog(HostContext &host) {
    auto &names = host.defaults.renames;
    names["TIME"] = "domiro_time";
    names["WORLD_POSITION"] = "domiro_world_position";
    names["OBJECT_POSITION"] = "domiro_object_position";
    names["UVW"] = "domiro_uvw";
    names["SIZE"] = "domiro_size";
    names["SDF"] = "domiro_sdf";
    names["ALBEDO"] = "domiro_albedo";
    names["DENSITY"] = "domiro_density";
    names["EMISSION"] = "domiro_emission";
    host.track_usage("SDF", "usesSdf");
    host.actions.entry_point_stages["fog"] = ShaderCompiler::STAGE_COMPUTE;
}

inline bool validate_fog(const ShaderLanguage::ShaderNode &shader, HostContext &, std::string &error) {
    if (!shader.functions.has("fog")) {
        error = "the fog host requires a fog() entry point";
        return false;
    }
    if (!shader.render_modes.is_empty() || !shader.stencil_modes.is_empty()) {
        error = "render/stencil modes are not supported by the fog host";
        return false;
    }
    for (const auto &entry : shader.uniforms) {
        if (entry.value.scope == Uniform::SCOPE_INSTANCE) {
            error = "fog has no instance uniforms; use a local volume value or a declared Run-global uniform";
            return false;
        }
    }
    return true;
}

inline const HostMode fog_mode{"fog", RSE::SHADER_FOG, configure_fog, validate_fog};
}
