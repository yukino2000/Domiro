// SPDX-License-Identifier: MIT
#pragma once

#include "local_skeleton.hpp"

#include <array>

namespace domiro::dynamics {

using animation::Quaternion;
using animation::TRS;

struct Interval {
    double lower = 0;
    double upper = 0;
};

struct RigidBody {
    double mass = 1;              // Zero is kinematic, updated explicitly by the caller.
    Vec3 principal_inertia{1, 1, 1}; // Positive moments about body-local X/Y/Z through the origin.
};

struct JointLimits {
    // Free row = nullopt; locked row = interval whose endpoints are equal.
    // Linear rows use anchor separation in the parent anchor frame. Angular
    // rows use XYZ of the principal relative rotation vector (radians), NOT Euler
    // angles. Keep a 6-axis angular operating range away from the pi branch cut.
    std::array<std::optional<Interval>, 3> linear{};
    std::array<std::optional<Interval>, 3> angular{};
    // Optional alternative to angular rows: circular swing around X, plus
    // signed twist about X. Twist at exactly antiparallel swing is undefined.
    std::optional<double> swing_half_angle{};
    std::optional<Interval> twist{};

    static JointLimits hinge(Interval twist);
    static JointLimits swingTwist(double swing_half_angle, Interval twist);
};

struct RigidJoint {
    std::size_t parent, child;
    TRS parent_anchor{}, child_anchor{}; // Body-from-anchor rigid transforms (unit scale).
    JointLimits limits{};
};

// Local, fixed-step position-level solver, not a collision world. Coordinates
// use animation conventions. Body origin is center of mass; inertia is rotated
// with the body. Iterative projection is approximate under competing constraints.
class RigidRig {
public:
    RigidRig(std::vector<RigidBody> bodies, std::vector<RigidJoint> joints, Settings settings = {});

    std::size_t bodyCount() const noexcept { return bodies_.size(); }
    bool isKinematic(std::size_t body) const;
    double stepSeconds() const noexcept { return settings_.step_seconds; }
    const TRS& pose(std::size_t body) const;
    void reset(const std::vector<TRS>& simulation_poses); // Clears velocities and grabs.
    void setKinematicPose(std::size_t body, TRS simulation_pose);

    // Impulses are in simulation axes; the application point is body-local.
    void applyImpulse(std::size_t body, Vec3 linear_impulse, Vec3 local_point = {});
    void applyAngularImpulse(std::size_t body, Vec3 angular_impulse);
    // One positional grab per dynamic body, at an arbitrary body-local point.
    // Targets project after joint rows, not an orientation lock. Release preserves
    // solved inertia; reset or the animation bridge can discard it explicitly.
    void setGrab(std::size_t body, Vec3 local_point, Vec3 simulation_target);
    void releaseGrab(std::size_t body);
    void clearGrabs() noexcept;
    void step();

private:
    struct Mass { double inverse; Vec3 inverse_inertia; };
    struct BodyState { TRS pose{}; Vec3 velocity{}, omega{}; };
    struct Grab { Vec3 local, target; };

    Vec3 inverseInertia(std::size_t body, Vec3 value, const BodyState& state) const;
    void row(std::size_t a, std::size_t b, double residual, Vec3 pos_a, Vec3 rot_a,
             Vec3 pos_b, Vec3 rot_b);
    void project(const RigidJoint& joint);
    void projectGrab(std::size_t body, const Grab& grab);

    Settings settings_;
    double retention_;
    std::vector<Mass> bodies_;
    std::vector<RigidJoint> joints_;
    std::vector<BodyState> state_, next_;
    std::vector<std::optional<Grab>> grabs_;
};

} // namespace domiro::dynamics
