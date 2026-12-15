// SPDX-License-Identifier: MIT
#pragma once

#include "../animation/skeleton_animation.hpp"

#include <cstddef>
#include <optional>
#include <vector>

namespace domiro::dynamics {

using animation::Vec3;

// Limits the direction from parent to child around a fixed axis in simulation
// space, not a rotating parent frame. The axis need not be unit length.
struct ConeLimit {
    Vec3 axis{0, -1, 0};
    double half_angle_radians = 1;
};

struct Joint {
    int parent = -1;
    Vec3 rest{};
    double inverse_mass = 1; // Zero holds the point at its current position unless pinned.
    std::optional<ConeLimit> cone{}; // Only valid on an edge (non-root joint).
};

struct Settings {
    double step_seconds = 1.0 / 120;
    Vec3 gravity{0, -9.81, 0};
    double damping_per_second = 5;
    std::size_t iterations = 16;
    double stiffness = 0; // Pose spring in s^-2; only used when a target pose is supplied.
};

// Positions, pin targets and gravity share a caller-defined simulation space
// (default gravity is Y-down in a Y-up frame). Distances come from the rest pose.
// Solves point masses, not rotations, twist, rigid-body joints or collisions.
class LocalSkeleton {
public:
    // A nonempty forest in any input order, with stable joint indices.
    // Rejects nonfinite inputs, bad topology, zero-length rest edges, negative
    // inverse mass/damping/stiffness, step not in (0, 1], or iterations not in [1, 256].
    explicit LocalSkeleton(std::vector<Joint> joints, Settings settings = {});

    double stepSeconds() const noexcept { return settings_.step_seconds; }
    const std::vector<Vec3>& positions() const noexcept { return positions_; }

    // Update an enabled cone before a step (useful for moving reference poses).
    void setConeAxis(std::size_t child, Vec3 axis);
    // Apply the same cone to a unit direction after iterative projection.
    Vec3 constrainDirection(std::size_t child, Vec3 direction) const;

    // Set or update a hard pin on any joint; target takes effect on the next step.
    // Release leaves the joint at its solved position with no pin velocity.
    // An inverse-mass-zero joint then remains there as an anchor.
    void setPin(std::size_t joint, Vec3 target);
    void releasePin(std::size_t joint);

    // Both resets clear pins and inertia. Use resetToPose to start in animation's
    // current pose. The next step projects that pose toward the original constraints.
    void resetToRest() noexcept;
    void resetToPose(const std::vector<Vec3>& pose);
    // Translate both current positions and any pending pin targets, and clear
    // inertia. Authored rest positions are unchanged.
    void teleport(Vec3 offset);

    // Advance exactly one fixed step; the caller owns pacing and input sampling.
    // Iterative projection is approximate; conflicting pins always win (can stretch
    // edges or violate angles). Throws overflow_error without advancing if the
    // calculation exceeds the representable range. No allocation on a valid step.
    void step();
    // Same fixed step with a simulation-space sample for each particle.
    void stepToward(const std::vector<Vec3>& target);
    bool stationary(double max_displacement) const noexcept;

private:
    struct Edge {
        std::size_t parent, child;
        double length;
        Vec3 rest_direction;
        Vec3 cone_axis{};
        double cone_angle = -1; // Negative disables the cone.
        double cone_cos = -1;
        double cone_sin = 0;
    };

    void project(const Edge& edge);
    static Vec3 constrainDirection(const Edge& edge, Vec3 direction);
    void advance(const std::vector<Vec3>* target);
    double weight(std::size_t joint) const noexcept;
    void clearInertia() noexcept;

    Settings settings_;
    Vec3 gravity_displacement_{};
    double retention_ = 1;
    double spring_response_ = 0;
    std::vector<Vec3> rest_;
    std::vector<double> inverse_mass_;
    std::vector<Edge> edges_;
    std::vector<std::optional<Vec3>> pins_;
    std::vector<Vec3> positions_;
    std::vector<Vec3> displacement_;
    std::vector<Vec3> next_;
};

} // namespace domiro::dynamics
