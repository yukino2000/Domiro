// SPDX-License-Identifier: MIT
#pragma once

#include "local_skeleton.hpp"

namespace domiro::dynamics {

struct JointChainConfig {
    std::vector<std::size_t> joints;
    Vec3 gravity{0, -9.81, 0};
    double damping_per_second = 5;
    double swing_radians = 3.14159265358979323846;
    std::optional<Vec3> tip{}; // Optional final-bone-local offset.
    double stiffness = 0;
};

// Rigid transform from sampled rig space to inertial simulation space.
struct ChainFrame {
    Vec3 translation{};
    animation::Quaternion rotation{};
};

// Applies swing to successive bone axes without translating the base or
// modifying its parent. Without a tip the last joint is an endpoint marker.
class JointChain {
public:
    JointChain(const animation::Skeleton& skeleton, JointChainConfig config, double step_seconds);
    const std::vector<std::size_t>& joints() const noexcept { return config_.joints; }
    bool sleeping() const noexcept { return sleeping_; }
    bool writesTip() const noexcept { return config_.tip.has_value(); }
    // `base` is the already-composed animation/rig pose. Write only this
    // chain's rotations into `output`, initially copied from base.localPose().
    // Discontinuities and rig-space anchor jumps > chain length reseed history.
    // Mark frame teleports as discontinuities; normal frame motion retains inertia.
    void compose(const animation::SkeletonInstance& base, std::vector<animation::TRS>& output,
                 bool discontinuity, const ChainFrame& frame = {});
    void reset() noexcept;

private:
    struct Sample {
        Vec3 direction{};
        animation::Quaternion rotation{};
    };
    struct Segment {
        double length = 0;
        Sample last;
        animation::Quaternion solved{};
    };

    JointChainConfig config_;
    std::vector<std::size_t> ancestors_;
    LocalSkeleton solver_;
    std::vector<Vec3> points_;
    std::vector<Segment> segments_;
    Vec3 last_rig_anchor_{};
    Vec3 stable_anchor_{};
    animation::Quaternion stable_parent_{};
    double reach_ = 0;
    double motion_scale_ = 1;
    unsigned still_ticks_ = 0;
    bool ready_ = false;
    bool sleeping_ = false;
};

} // namespace domiro::dynamics
