// SPDX-License-Identifier: MIT
#pragma once

#include "skeleton_animation.hpp"

namespace domiro::animation::detail {
struct IkChain {
    std::size_t root, mid, tip;
};
struct IkGoal {
    Vec3 target, pole;
};
} // namespace domiro::animation::detail
