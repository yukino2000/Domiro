// SPDX-License-Identifier: MIT
#include "joint_chain.hpp"
#include "rig_math.hpp"

#include <utility>

namespace domiro::dynamics {
using namespace rig_math;
namespace {

constexpr std::size_t max_joints = 16;
constexpr unsigned settle_ticks = 32;
constexpr double scale_tolerance = 1e-4;
constexpr double rotation_tolerance = 1e-6;

bool unitScale(const TRS& t) {
    const auto near_unit = [](double s) { return s >= 1 - scale_tolerance && s <= 1 + scale_tolerance; };
    return near_unit(t.scale.x) && near_unit(t.scale.y) && near_unit(t.scale.z);
}

bool rotationChanged(Quaternion a, Quaternion b) {
    // Compare orientations, not the sign (quaternion double cover).
    if (dot(xyz(a), xyz(b)) + a.w * b.w < 0) b = quat(-xyz(b), -b.w);
    return std::abs(a.x - b.x) > rotation_tolerance || std::abs(a.y - b.y) > rotation_tolerance ||
           std::abs(a.z - b.z) > rotation_tolerance || std::abs(a.w - b.w) > rotation_tolerance;
}

std::vector<Joint> seed(const animation::Skeleton& skeleton, const JointChainConfig& c) {
    const auto& bones = skeleton.joints();
    if (c.joints.size() < (c.tip ? 1u : 2u) || c.joints.size() > max_joints || !std::isfinite(c.swing_radians) ||
        c.swing_radians < 0 || c.swing_radians > pi) throw std::invalid_argument("invalid passive chain length or swing");
    if (!std::isfinite(c.stiffness) || c.stiffness < 0 || c.stiffness > 10000) {
        throw std::invalid_argument("invalid passive chain stiffness");
    }
    if (c.tip) {
        const double length = norm(*c.tip);
        if (!finite(*c.tip) || length < 1e-6 || length > 10000) {
            throw std::invalid_argument("invalid passive chain tip length");
        }
    }
    for (std::size_t i = 0; i < c.joints.size(); ++i) {
        if (c.joints[i] >= bones.size() || !unitScale(bones[c.joints[i]].rest) ||
            (i && (bones[c.joints[i]].parent < 0 || static_cast<std::size_t>(bones[c.joints[i]].parent) != c.joints[i-1]))) {
            throw std::invalid_argument("passive chain requires contiguous unit-scale rest joints");
        }
    }
    std::vector<Joint> points{{-1, {}, 0}};
    points.reserve(c.joints.size() + (c.tip ? 1 : 0));
    Quaternion rotation{};
    for (std::size_t i = 1; i < c.joints.size() + (c.tip ? 1 : 0); ++i) {
        rotation = normalized(rotation * normalized(bones[c.joints[i-1]].rest.rotation));
        const Vec3 offset = i < c.joints.size() ? bones[c.joints[i]].rest.translation : *c.tip;
        const Vec3 edge = rotate(rotation, offset);
        points.push_back({static_cast<int>(i-1), points.back().rest + edge, 1,
                          ConeLimit{edge, c.swing_radians}});
    }
    return points;
}

Vec3 shortestTurn(Vec3 from, Vec3 to) {
    const Vec3 axis_raw = cross(from, to);
    const double sine = norm(axis_raw), cosine = dot(from, to);
    if (sine > 1e-12) return axis_raw * (std::atan2(sine, cosine) / sine);
    if (cosine >= 0) return {};
    const Vec3 axis_alt = cross(from, std::abs(from.x) < 0.75 ? axis[0] : axis[1]);
    return axis_alt * (pi / norm(axis_alt));
}

} // namespace

JointChain::JointChain(const animation::Skeleton& skeleton, JointChainConfig config, double step_seconds)
    : config_(std::move(config)),
      solver_(seed(skeleton, config_), {step_seconds, config_.gravity, config_.damping_per_second, 32, config_.stiffness}),
      points_(config_.joints.size() + (writesTip() ? 1 : 0)),
      segments_(points_.size() - 1) {
    const auto& bones = skeleton.joints();
    for (int p = bones[config_.joints.front()].parent; p >= 0; p = bones[static_cast<std::size_t>(p)].parent) {
        const auto bone = static_cast<std::size_t>(p);
        if (!unitScale(bones[bone].rest)) throw std::invalid_argument("passive chain requires unit-scale rest ancestors");
        ancestors_.push_back(bone);
    }
    for (std::size_t i = 0; i < segments_.size(); ++i) {
        const Vec3 offset = i + 1 < config_.joints.size() ? bones[config_.joints[i+1]].rest.translation : *config_.tip;
        const double length = norm(offset);
        segments_[i].length = length;
        reach_ += length;
        motion_scale_ = std::min(motion_scale_, length);
    }
    if (!std::isfinite(reach_)) throw std::invalid_argument("invalid passive chain rest length");
}

void JointChain::reset() noexcept {
    ready_ = sleeping_ = false;
    still_ticks_ = 0;
}

void JointChain::compose(const animation::SkeletonInstance& base, std::vector<TRS>& output,
                         bool discontinuity, const ChainFrame& frame) {
    const auto& local = base.localPose();
    // Near-unit scales are preserved in output, but treated as unit by the
    // rigid solver. Use the actual rig anchor so parent scaling cannot move it.
    if (!finite(frame.translation) || !finite(frame.rotation) ||
        (frame.rotation.w == 0 && norm(xyz(frame.rotation)) == 0)) {
        reset();
        return;
    }
    const Quaternion frame_rotation = normalized(frame.rotation);
    Quaternion parent = frame_rotation;
    for (auto i = ancestors_.rbegin(); i != ancestors_.rend(); ++i) {
        if (!unitScale(local[*i])) { reset(); return; }
        parent = normalized(parent * local[*i].rotation);
    }
    for (auto joint : config_.joints) {
        if (!unitScale(local[joint])) { reset(); return; }
    }

    const Vec3 rig_anchor = base.jointGlobals()[config_.joints.front()].transformPoint({});
    const Vec3 anchor = rotate(frame_rotation, rig_anchor) + frame.translation;
    if (!finite(anchor)) { reset(); return; }
    const bool jumped = ready_ && norm(rig_anchor - last_rig_anchor_) > reach_;
    last_rig_anchor_ = rig_anchor;
    const bool reseed = !ready_ || discontinuity || jumped;
    const double input_tolerance = 1e-6 * motion_scale_;
    bool changed = reseed || norm(anchor - stable_anchor_) > input_tolerance ||
                   rotationChanged(parent, stable_parent_);
    std::array<Sample, max_joints> sample;
    for (std::size_t i = 0; i < segments_.size(); ++i) {
        const Vec3 offset = i + 1 < config_.joints.size() ? local[config_.joints[i+1]].translation : *config_.tip;
        const double length = norm(offset);
        if (!std::isfinite(length) || !(length > 1e-12)) { reset(); return; }
        sample[i] = {offset / length, local[config_.joints[i]].rotation};
        const auto& last = segments_[i].last;
        changed = changed || norm(sample[i].direction - last.direction) > rotation_tolerance ||
                             rotationChanged(sample[i].rotation, last.rotation);
    }
    if (changed) {
        stable_anchor_ = anchor;
        stable_parent_ = parent;
        for (std::size_t i = 0; i < segments_.size(); ++i) segments_[i].last = sample[i];
        sleeping_ = false;
        still_ticks_ = 0;
    }
    if (sleeping_) {
        for (std::size_t i = 0; i < segments_.size(); ++i) output[config_.joints[i]].rotation = segments_[i].solved;
        return;
    }

    points_.front() = anchor;
    auto target_basis = parent;
    for (std::size_t i = 0; i < segments_.size(); ++i) {
        target_basis = normalized(target_basis * sample[i].rotation);
        const Vec3 direction = rotate(target_basis, sample[i].direction);
        points_[i+1] = points_[i] + direction * segments_[i].length;
        if (!finite(points_[i+1])) { reset(); return; }
        if (config_.swing_radians < pi) solver_.setConeAxis(i+1, direction);
    }
    if (reseed) {
        solver_.resetToPose(points_);
        ready_ = true;
    }
    if (discontinuity || jumped) return;

    // Only the pin and targets follow the frame; particle history and gravity
    // stay in simulation space, so a translating/turning frame cannot drag them.
    solver_.setPin(0, anchor);
    if (config_.stiffness > 0) {
        // Pull toward the sample along each edge's tangent rather than through
        // its sphere, which would produce zero restoring motion at a half-turn.
        // Walk backward to keep each sampled parent intact until its child uses it.
        const auto& history = solver_.positions();
        for (std::size_t i = segments_.size(); i > 0; --i) {
            const Vec3 edge = history[i] - history[i-1];
            const Vec3 goal = points_[i] - points_[i-1];
            const double length = norm(edge), goal_length = norm(goal);
            if (length > 1e-12 && goal_length > 1e-12) {
                const Vec3 direction = edge / length;
                const Vec3 tangent = cross(shortestTurn(direction, goal / goal_length), direction);
                points_[i] = points_[i-1] + (direction + tangent) * segments_[i-1].length;
            }
        }
        solver_.stepToward(points_);
    } else {
        solver_.step();
    }

    const auto& solved = solver_.positions();
    for (std::size_t i = 0; i < segments_.size(); ++i) {
        const auto base_rotation = normalized(parent * sample[i].rotation);
        const auto from = rotate(base_rotation, sample[i].direction);
        const auto edge = solved[i+1] - solved[i];
        const double length = norm(edge);
        Vec3 to = length > 1e-12 ? edge / length : from;
        // The display pose must honor the limit even when 32 passes leave a
        // small residual on a long chain. Local offsets already preserve length.
        if (config_.swing_radians < pi) to = solver_.constrainDirection(i+1, to);
        const auto rotation = normalized(exp(shortestTurn(from, to)) * base_rotation);
        segments_[i].solved = normalized(inverse(parent) * rotation);
        output[config_.joints[i]].rotation = segments_[i].solved;
        parent = rotation;
    }
    if (!solver_.stationary(1e-5 * motion_scale_)) {
        still_ticks_ = 0;
    } else if (++still_ticks_ >= settle_ticks) {
        solver_.resetToPose(solved);
        sleeping_ = true;
    }
}

} // namespace domiro::dynamics
