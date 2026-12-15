// SPDX-License-Identifier: MIT
#pragma once

#include "servers/rendering/shader_compiler.h"

#include <map>
#include <string>
#include <variant>

namespace domiro_shader {
using Uniform = ShaderLanguage::ShaderNode::Uniform;
using Flag = std::variant<bool, int, std::string>;
using Flags = std::map<std::string, Flag>;

inline std::string utf8(const String &value) {
    const CharString chars = value.utf8();
    return {chars.get_data(), static_cast<size_t>(chars.length())};
}

struct HostContext {
    ShaderCompiler::DefaultIdentifierActions defaults;
    ShaderCompiler::IdentifierActions actions;
    Flags flags;
    // Hint-backed sampler aliases in the wrapper. Unlisted hints are rejected.
    std::map<Uniform::Hint, std::string> texture_aliases;
    bool allow_material_samplers = false; // Individually numbered sampler2D bindings, not hint aliases.
    bool allow_varyings = false;
    bool allow_discard = false;

    void track_usage(const char *identifier, const char *flag) {
        actions.usage_flag_pointers[identifier] = &std::get<bool>(flags.insert_or_assign(flag, false).first->second);
    }
    void track_write(const char *identifier, const char *flag) {
        actions.write_flag_pointers[identifier] = &std::get<bool>(flags.insert_or_assign(flag, false).first->second);
    }
};

struct HostMode {
    const char *name;
    RSE::ShaderMode mode;
    void (*configure)(HostContext &);
    // Use the upstream AST for mode-specific feature checks and reflected flags.
    bool (*validate)(const ShaderLanguage::ShaderNode &, HostContext &, std::string &error);
};
}
