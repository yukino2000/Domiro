// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string_view>

namespace domiro {
enum class ShaderScalar : std::uint8_t { Float, Bool, Int, UInt };
inline constexpr ShaderScalar discrete_shader_scalar(std::string_view type) {
    return type == "bool" ? ShaderScalar::Bool : type == "int" ? ShaderScalar::Int :
           type == "uint" ? ShaderScalar::UInt : ShaderScalar::Float;
}
inline constexpr std::uint8_t shader_vector_width(std::string_view type) {
    return type.size()==5 && type.substr(1,3)=="vec" && type[4]>='2' && type[4]<='4'
        ? static_cast<std::uint8_t>(type[4]-'0') : 0;
}
} // namespace domiro
