// SPDX-License-Identifier: MIT
#pragma once
#include <string_view>

namespace domiro {
inline constexpr std::string_view mask_cutout_glsl = R"GLSL(
bool mask_cutout_rejected(float baseFactorAlpha, float sampledBaseAlpha, float cutoff) {
    return cutoff >= 0.0 && baseFactorAlpha * sampledBaseAlpha < cutoff;
}
)GLSL";
}
