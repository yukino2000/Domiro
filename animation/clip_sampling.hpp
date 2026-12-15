// SPDX-License-Identifier: MIT
#pragma once
#include "skeleton_animation.hpp"
#include <algorithm>

namespace domiro::animation::detail {

// duration has already been checked by the owning clip.
double clipTime(double time, double duration, Playback playback);
Quaternion normalize(Quaternion q) noexcept;
Quaternion slerp(Quaternion a, Quaternion b, double t) noexcept;

// Validated, strictly increasing keys; exact keys and either endpoint hold.
template<class T, class Interpolate>
T sampleChannel(const std::vector<Key<T>>& keys, double time, T fallback, Interpolate interpolate) {
    if (keys.empty()) return fallback;
    if (time <= keys.front().time) return keys.front().value;
    if (time >= keys.back().time) return keys.back().value;
    const auto next = std::upper_bound(keys.begin(), keys.end(), time,
                                      [](double t, const Key<T>& k) { return t < k.time; });
    const auto& prev = *(next - 1);
    if (time == prev.time) return prev.value;
    return interpolate(prev.value, next->value, (time - prev.time) / (next->time - prev.time));
}

} // namespace domiro::animation::detail
