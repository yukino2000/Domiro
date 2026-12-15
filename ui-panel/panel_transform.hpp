// SPDX-License-Identifier: MIT
#pragma once

#include "popup.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace domiro::panel {

struct TransformFrame {
    int x = 0, y = 0, width = 0, height = 0;
    double scale_x = 1, scale_y = 1, radians = 0;
    bool native() const noexcept { return scale_x == 1 && scale_y == 1 && radians == 0; }
};

inline void validate_transform(const PanelTransform& pose) {
    const bool travel = pose.space == PositionSpace::Travel;
    const auto position = [&](double n) { return travel ? n >= 0 && n <= 1 : std::abs(n) <= 16384; };
    if ((!travel && pose.space != PositionSpace::Relative) || !position(pose.x) || !position(pose.y) ||
        !(pose.scale_x > 0 && pose.scale_x <= 8 && pose.scale_y > 0 && pose.scale_y <= 8 &&
          std::abs(pose.rotation) <= 360000))
        throw std::invalid_argument("invalid native panel transform");
}

inline TransformFrame resolve_transform(const PanelTransform& pose, int rest_x, int rest_y, int width, int height,
        double dpi_scale, int left, int top, int right, int bottom) {
    validate_transform(pose);
    constexpr double pi = 3.14159265358979323846;
    const double radians = std::remainder(pose.rotation, 360.0) * (pi / 180);
    const double c = std::abs(std::cos(radians)), s = std::abs(std::sin(radians));
    const double scaled_width = width * pose.scale_x, scaled_height = height * pose.scale_y;
    const int w = std::max(1, static_cast<int>(std::ceil(c * scaled_width + s * scaled_height - 1e-9)));
    const int h = std::max(1, static_cast<int>(std::ceil(s * scaled_width + c * scaled_height - 1e-9)));
    TransformFrame result{0, 0, w, h, pose.scale_x, pose.scale_y, radians};
    if (!result.native() && (w > 4096 || h > 4096 || width > 4096 || height > 4096))
        throw std::invalid_argument("native panel transform exceeds raster extent");
    const bool travel = pose.space == PositionSpace::Travel;
    result.x = static_cast<int>(std::lround(travel ? left + std::max(0, right - left - w) * pose.x
                                             : rest_x + pose.x * dpi_scale + (width - w) / 2.0));
    result.y = static_cast<int>(std::lround(travel ? top + std::max(0, bottom - top - h) * pose.y
                                             : rest_y + pose.y * dpi_scale + (height - h) / 2.0));
    return result;
}

} // namespace domiro::panel
