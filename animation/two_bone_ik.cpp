// SPDX-License-Identifier: MIT
#include "two_bone_ik.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace domiro::animation::detail {
namespace {
constexpr double epsilon = 1e-10;

Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 mul(Vec3 a, double k) { return {a.x*k, a.y*k, a.z*k}; }
Vec3 divide(Vec3 a, double k) { return {a.x/k, a.y/k, a.z/k}; }
double length(Vec3 v) { return std::hypot(v.x, v.y, v.z); }
double dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x}; }

Quaternion multiply(Quaternion a, Quaternion b) {
    const Vec3 v{a.x, a.y, a.z}, w{b.x, b.y, b.z};
    const auto xyz = add(add(mul(v, b.w), mul(w, a.w)), cross(v, w));
    return {xyz.x, xyz.y, xyz.z, a.w*b.w - dot(v, w)};
}

Quaternion inverse(Quaternion q) { return {-q.x, -q.y, -q.z, q.w}; }

Vec3 rotate(Quaternion q, Vec3 v) {
    const Vec3 u{q.x, q.y, q.z};
    const auto t = mul(cross(u, v), 2);
    return add(v, add(mul(t, q.w), cross(u, t)));
}

Quaternion shortestTurn(Vec3 from, Vec3 to) {
    auto axis = cross(from, to);
    double sine = length(axis);
    const double cosine = std::clamp(dot(from, to), -1.0, 1.0);
    if (sine < epsilon) {
        if (cosine > 0) return {};
        axis = cross(from, std::abs(from.x) < 0.8 ? Vec3{1,0,0} : Vec3{0,1,0});
        sine = length(axis);
        const auto u = divide(axis, sine);
        return {u.x, u.y, u.z, 0};
    }
    const double half_angle = std::atan2(sine, cosine) * 0.5;
    const auto v = mul(divide(axis, sine), std::sin(half_angle));
    return {v.x, v.y, v.z, std::cos(half_angle)};
}

void requireUniformScale(Vec3 scale) {
    if (!(scale.x > 0 && scale.y > 0 && scale.z > 0) ||
        std::abs(scale.y / scale.x - 1) > epsilon || std::abs(scale.z / scale.x - 1) > epsilon) {
        throw std::invalid_argument("IK requires positive uniform scale along the chain and ancestors");
    }
}
} // namespace

void solveTwoBone(SkeletonInstance& pose, const IkChain& chain, const IkGoal& goal) {
    const auto& joints = pose.skeleton().joints();
    const auto& local = pose.localPose();
    Quaternion parent_world;
    for (int j = joints[chain.root].parent; j >= 0; j = joints[static_cast<std::size_t>(j)].parent) {
        const auto& ancestor = local[static_cast<std::size_t>(j)];
        requireUniformScale(ancestor.scale);
        parent_world = multiply(ancestor.rotation, parent_world);
    }
    requireUniformScale(local[chain.root].scale);
    requireUniformScale(local[chain.mid].scale);
    requireUniformScale(local[chain.tip].scale);

    const auto& globals = pose.jointGlobals();
    const Vec3 root = globals[chain.root].transformPoint({});
    const Vec3 mid = globals[chain.mid].transformPoint({});
    const Vec3 tip = globals[chain.tip].transformPoint({});
    const auto first = sub(mid, root);
    const auto second = sub(tip, mid);
    const auto toward = sub(goal.target, root);
    const double first_length = length(first), second_length = length(second), distance = length(toward);
    const double unit = std::max(first_length, second_length);
    if (!std::isfinite(unit) || !(unit > 0) || !std::isfinite(distance) ||
        !(first_length / unit > epsilon && second_length / unit > epsilon && distance / unit > epsilon)) {
        throw std::invalid_argument("IK degenerate segment or target at chain root");
    }
    const double a = first_length / unit, b = second_length / unit, c = distance / unit;
    if (c > a+b+epsilon || c < std::abs(a-b)-epsilon) {
        throw std::invalid_argument("IK target is unreachable");
    }
    const Vec3 along = divide(toward, distance);
    const Vec3 pole_offset = sub(goal.pole, root);
    const double pole_length = length(pole_offset);
    if (!std::isfinite(pole_length) || pole_length == 0) throw std::invalid_argument("IK degenerate pole");
    const auto pole_direction = divide(pole_offset, pole_length);
    const auto side = sub(pole_direction, mul(along, dot(along, pole_direction)));
    const double side_length = length(side);
    if (side_length <= epsilon) throw std::invalid_argument("IK pole is collinear with target direction");

    // Intersect the two length spheres in the plane defined by root, goal and
    // pole. Use segment-relative units to avoid squaring world-size coordinates.
    const double axial = 0.5 * (c + (a-b)*(a+b)/c);
    const double bend = std::sqrt(std::max(0.0, (a-axial)*(a+axial)));
    const auto lateral = mul(divide(side, side_length), bend);
    const auto desired_first = add(mul(along, axial), lateral);
    const auto desired_second = sub(mul(along, c-axial), lateral);
    const auto root_turn = shortestTurn(divide(first, first_length), divide(desired_first, length(desired_first)));
    const auto mid_turn = shortestTurn(rotate(root_turn, divide(second, second_length)),
                                       divide(desired_second, length(desired_second)));
    const auto new_root_world = multiply(root_turn, multiply(parent_world, local[chain.root].rotation));

    // Write turns back in bone-local space. Preserve sampled translations,
    // scales and tip local rotation; no stretched or teleported vertices.
    pose.local_[chain.root].rotation = multiply(inverse(parent_world), new_root_world);
    pose.local_[chain.mid].rotation = multiply(multiply(inverse(new_root_world), multiply(mid_turn, new_root_world)),
                                                local[chain.mid].rotation);
    pose.updateGlobals();
}
} // namespace domiro::animation::detail
