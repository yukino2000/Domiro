// SPDX-License-Identifier: MIT
#pragma once

#include "camera.hpp"
#include "scene.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace domiro {

struct SceneLightUniform {
    // World direction (spot points out of the light), then type tag.
    std::array<float, 4> direction;
    // Linear color times intensity; the fourth lane is the active test.
    std::array<float, 4> energy;
    // Camera-relative view position; range is the actual authored radius.
    std::array<float, 4> position_range{};
    // Distance decay, cosine half-angle, reciprocal cone decay, pad.
    std::array<float, 4> shape{};
};

inline SceneLightUniform pack_scene_light(const SceneLight& light, const CameraView::ProjectionRows& view) {
    const auto [x, y, z] = light.direction;
    const auto [r, g, b] = light.color;
    const bool omni = light.kind == SceneLightKind::Omni;
    const bool spot = light.kind == SceneLightKind::Spot;
    const bool local = omni || spot;
    const auto length = omni ? 1.0 : std::hypot(double(x), double(y), double(z));
    const auto channel = [](float c) { return c >= 0 && c <= 1; };
    const auto power = light.intensity;
    if (!(local || light.kind == SceneLightKind::Directional) ||
        !(length > 0 && std::isfinite(length) && channel(r) && channel(g) && channel(b) &&
          power >= 0 && std::isfinite(power))) throw std::invalid_argument("invalid scene light");
    SceneLightUniform result{
        {omni ? 0.f : float(x/length), omni ? 0.f : float(y/length), omni ? 0.f : float(z/length), float(light.kind)},
        {r*power, g*power, b*power, power}
    };
    if (!local) return result;
    const auto [px,py,pz] = light.position;
    if (!(light.range >= .001f && std::isfinite(light.range) && std::isfinite(light.decay)))
        throw std::invalid_argument("invalid local light range or decay");
    const double dx = double(px)-view[0], dy = double(py)-view[1], dz = double(pz)-view[2];
    const auto projection = [&](std::size_t row) {
        const double projected = dx*view[row] + dy*view[row+1] + dz*view[row+2];
        if (!(std::abs(projected) <= std::numeric_limits<float>::max()))
            throw std::invalid_argument("local light position exceeds the camera's float range");
        return float(projected);
    };
    result.position_range = {projection(4), projection(8), -projection(12), light.range};
    result.shape[0] = light.decay;
    if (spot) {
        if (!(light.spot_angle_degrees > 0 && light.spot_angle_degrees <= 89 &&
              light.spot_attenuation > 0 && std::isfinite(1.f / light.spot_attenuation)))
            throw std::invalid_argument("invalid spot light cone");
        constexpr double degrees_to_radians = 0.01745329251994329577;
        // Avoid a zero divisor if a narrow cone rounds to 1 in binary32.
        result.shape[1] = std::min(float(std::cos(light.spot_angle_degrees*degrees_to_radians)), 0.99999994f);
        result.shape[2] = 1.f / light.spot_attenuation;
    }
    return result;
}

} // namespace domiro
