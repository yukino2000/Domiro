// SPDX-License-Identifier: MIT
#pragma once

#include "rig_joints.hpp"

#include <memory>

namespace domiro::dynamics {

struct RigBinding {
    std::size_t body;
    TRS bone_from_body{}; // Body origin/orientation in bone-local coordinates.
};

// One optional binding per animation joint, each body bound exactly once.
// Bound bones and their ancestors must have unit local scale during simulation
// and the return transition; other subtrees retain arbitrary animated TRS.
// Poses and interaction targets are in skeleton (model) space, not scene space.
class AnimatedRig {
public:
    enum class Mode { Animation, Simulation, Returning };

    AnimatedRig(std::shared_ptr<const animation::Skeleton> skeleton, RigidRig rig,
                std::vector<std::optional<RigBinding>> bindings);

    // Spawn from the currently visible pose, not necessarily authored rest.
    // Initial velocities are zero; the exact input pose is published until the
    // next advance. The source instances must share the constructor's Skeleton.
    void begin(const animation::SkeletonInstance& visible);
    // Single fixed tick. Sample fresh animation into a source instance first;
    // apply pose() to a separate SkeletonInstance for skinning/rendering.
    void advance(const animation::SkeletonInstance& sampled);
    // Drop grabs and blend from the last published pose to live animation.
    // Zero seconds hands off on the next advance. Repeating while returning
    // leaves the established transition unchanged.
    void returnToAnimation(double duration_seconds);
    // Abandon the simulation and any pending return without publishing a pose.
    // The next begin reseeds body poses and velocities from the visible sample.
    void discardSimulation() noexcept;

    Mode mode() const noexcept { return mode_; }
    const std::vector<TRS>& pose() const noexcept { return pose_; }
    // Apply interactions to the rig only in Simulation; this bridge owns
    // reset, kinematic animation targets and fixed stepping.
    RigidRig& rig() noexcept { return rig_; }
    const RigidRig& rig() const noexcept { return rig_; }

private:
    const std::vector<TRS>& input(const animation::SkeletonInstance& source) const;
    void sampleGlobals(const std::vector<TRS>& local);
    void publishSimulation(const std::vector<TRS>& local);

    std::shared_ptr<const animation::Skeleton> skeleton_;
    RigidRig rig_;
    std::vector<std::optional<RigBinding>> bindings_;
    std::vector<std::size_t> order_;
    std::vector<bool> needed_;
    std::vector<TRS> body_from_bone_;
    std::vector<TRS> globals_, body_poses_, pose_, return_from_;
    Mode mode_ = Mode::Animation;
    double return_elapsed_ = 0, return_duration_ = 0;
};

} // namespace domiro::dynamics
