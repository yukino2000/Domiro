// SPDX-License-Identifier: MIT
#include "rig_joints.hpp"
#include "rig_math.hpp"

#include <limits>
#include <utility>

namespace domiro::dynamics {
using namespace rig_math;
namespace {

void validateInterval(Interval limits, double magnitude) {
    if (!std::isfinite(limits.lower) || !std::isfinite(limits.upper) ||
        limits.lower > limits.upper || limits.lower < -magnitude || limits.upper > magnitude) {
        throw std::invalid_argument("invalid rig constraint interval");
    }
}

double violation(double value, Interval limits) {
    if (!std::isfinite(value)) throw std::overflow_error("rig constraint coordinate overflow");
    return value - std::clamp(value, limits.lower, limits.upper);
}

double reciprocal(double x) {
    if (!std::isfinite(x) || x <= 0 || !std::isfinite(1 / x)) {
        throw std::invalid_argument("invalid rigid body mass or principal inertia");
    }
    return 1 / x;
}

// Transpose of the inverse left Jacobian of SO(3); maps an XYZ row of
// log(q) to the corresponding gradient in local angular displacement.
Vec3 angularGradient(Vec3 p, Vec3 i) {
    const double theta = norm(p);
    const double a = theta < 1e-3 ? 1.0 / 12 + theta * theta / 720
        : (1 - 0.5 * theta / std::tan(0.5 * theta)) / (theta * theta);
    const Vec3 c = cross(p, i);
    return i + c * 0.5 + cross(p, c) * a;
}

} // namespace

JointLimits JointLimits::hinge(Interval limit) { return swingTwist(0, limit); }

JointLimits JointLimits::swingTwist(double half_angle, Interval limit) {
    JointLimits result;
    result.linear.fill(Interval{});
    result.swing_half_angle = half_angle;
    result.twist = limit;
    return result;
}

RigidRig::RigidRig(std::vector<RigidBody> bodies, std::vector<RigidJoint> joints, Settings settings)
    : settings_(settings), retention_(1), joints_(std::move(joints)) {
    if (bodies.empty() || !std::isfinite(settings.step_seconds) || settings.step_seconds <= 0 ||
        settings.step_seconds > 1 || !finite(settings.gravity) || !std::isfinite(settings.damping_per_second) ||
        settings.damping_per_second < 0 || settings.iterations == 0 || settings.iterations > 256) {
        throw std::invalid_argument("invalid rigid rig settings or empty rig");
    }
    retention_ = std::exp(-settings.damping_per_second * settings.step_seconds);
    bodies_.reserve(bodies.size());
    for (const auto& body : bodies) {
        const auto p = body.principal_inertia;
        const Vec3 inverse_inertia{reciprocal(p.x), reciprocal(p.y), reciprocal(p.z)};
        bodies_.push_back(body.mass == 0 ? Mass{} : Mass{reciprocal(body.mass), inverse_inertia});
    }
    for (auto& j : joints_) {
        if (j.parent >= bodies_.size() || j.child >= bodies_.size() || j.parent == j.child) {
            throw std::invalid_argument("invalid rigid joint body indices");
        }
        j.parent_anchor = rigid(j.parent_anchor);
        j.child_anchor = rigid(j.child_anchor);
        for (const auto& r : j.limits.linear) {
            if (r) validateInterval(*r, std::numeric_limits<double>::max());
        }
        for (const auto& r : j.limits.angular) {
            if (!r) continue;
            if (j.limits.swing_half_angle || j.limits.twist) {
                throw std::invalid_argument("angular XYZ rows cannot be combined with swing/twist");
            }
            validateInterval(*r, pi);
        }
        if (j.limits.twist) validateInterval(*j.limits.twist, pi);
        if (j.limits.swing_half_angle && !(0 <= *j.limits.swing_half_angle && *j.limits.swing_half_angle <= pi)) {
            throw std::invalid_argument("invalid rig swing half angle");
        }
    }
    state_.resize(bodies_.size());
    next_.resize(bodies_.size());
    grabs_.resize(bodies_.size());
}

bool RigidRig::isKinematic(std::size_t body) const { return bodies_.at(body).inverse == 0; }
const TRS& RigidRig::pose(std::size_t body) const { return state_.at(body).pose; }

void RigidRig::reset(const std::vector<TRS>& poses) {
    if (poses.size() != bodies_.size()) throw std::invalid_argument("wrong rigid rig pose size");
    for (std::size_t i = 0; i < poses.size(); ++i) next_[i] = {rigid(poses[i]), {}, {}};
    state_.swap(next_);
    clearGrabs();
}

void RigidRig::setKinematicPose(std::size_t body, TRS t) {
    if (!isKinematic(body)) throw std::invalid_argument("rig body is not kinematic");
    state_[body].pose = rigid(t);
}

Vec3 RigidRig::inverseInertia(std::size_t body, Vec3 value, const BodyState& s) const {
    const auto d = bodies_[body].inverse_inertia;
    const auto q = s.pose.rotation;
    const Vec3 v = rotate(inverse(q), value);
    return rotate(q, {v.x * d.x, v.y * d.y, v.z * d.z});
}

void RigidRig::applyImpulse(std::size_t body, Vec3 impulse, Vec3 local_point) {
    if (!finite(impulse) || !finite(local_point)) throw std::invalid_argument("invalid rig impulse");
    if (isKinematic(body)) return;
    auto& s = state_[body];
    const auto v = checked(s.velocity + impulse * bodies_[body].inverse);
    const auto w = checked(s.omega + inverseInertia(body, cross(rotate(s.pose.rotation, local_point), impulse), s));
    s.velocity = v;
    s.omega = w;
}

void RigidRig::applyAngularImpulse(std::size_t body, Vec3 impulse) {
    if (!finite(impulse)) throw std::invalid_argument("invalid rig angular impulse");
    if (isKinematic(body)) return;
    auto& s = state_[body];
    s.omega = checked(s.omega + inverseInertia(body, impulse, s));
}

void RigidRig::setGrab(std::size_t body, Vec3 local_point, Vec3 target) {
    if (isKinematic(body) || !finite(local_point) || !finite(target)) {
        throw std::invalid_argument("invalid dynamic body grab");
    }
    grabs_[body] = Grab{local_point, target};
}
void RigidRig::releaseGrab(std::size_t body) { grabs_.at(body).reset(); }
void RigidRig::clearGrabs() noexcept { std::fill(grabs_.begin(), grabs_.end(), std::nullopt); }

void RigidRig::row(std::size_t a, std::size_t b, double residual, Vec3 pa, Vec3 ra, Vec3 pb, Vec3 rb) {
    if (residual == 0) return;
    const double wa = bodies_[a].inverse;
    const double wb = b == bodies_.size() ? 0 : bodies_[b].inverse;
    const Vec3 ia = wa ? inverseInertia(a, ra, next_[a]) : Vec3{};
    const Vec3 ib = wb ? inverseInertia(b, rb, next_[b]) : Vec3{};
    double weight = 0;
    if (wa) weight += wa * dot(pa, pa) + dot(ra, ia);
    if (wb) weight += wb * dot(pb, pb) + dot(rb, ib);
    if (!std::isfinite(weight) || !std::isfinite(residual)) throw std::overflow_error("rig constraint overflow");
    if (weight <= 0) return;
    // Linearized angular gradients are most accurate for short corrections.
    // Limit one correction while preserving the split between both bodies.
    const double rate = std::max(norm(ia), norm(ib));
    const double max_lambda = rate > 0 ? 0.4 / rate : std::numeric_limits<double>::max();
    const double lambda = std::clamp(-residual / weight, -max_lambda, max_lambda);
    const auto apply = [&](std::size_t i, Vec3 p, Vec3 r, double inverse_mass) {
        auto& t = next_[i].pose;
        t.translation = checked(t.translation + p * (inverse_mass * lambda));
        t.rotation = normalized(exp(r * lambda) * t.rotation);
    };
    if (wa) apply(a, pa, ia, wa);
    if (wb) apply(b, pb, ib, wb);
}

void RigidRig::project(const RigidJoint& j) {
    if (bodies_[j.parent].inverse == 0 && bodies_[j.child].inverse == 0) return;
    const auto& a = next_[j.parent].pose;
    const auto& b = next_[j.child].pose;
    const auto& limits = j.limits;
    for (std::size_t i = 0; i < 3; ++i) {
        if (!limits.linear[i]) continue;
        const Vec3 ra = rotate(a.rotation, j.parent_anchor.translation);
        const Vec3 rb = rotate(b.rotation, j.child_anchor.translation);
        const Vec3 n = rotate(a.rotation * j.parent_anchor.rotation, axis[i]);
        const Vec3 from_a_to_child_anchor = checked(b.translation - a.translation + rb);
        const double error = violation(dot(from_a_to_child_anchor - ra, n), *limits.linear[i]);
        // Parent rotation affects both its anchor position and the measurement axis.
        row(j.parent, j.child, error, -n, -cross(from_a_to_child_anchor, n), n, cross(rb, n));
    }

    const auto parent_frame = [&] { return a.rotation * j.parent_anchor.rotation; };
    const auto relative = [&](Quaternion frame) {
        return normalized(inverse(frame) * (b.rotation * j.child_anchor.rotation));
    };
    const auto angular = [&](Quaternion frame, double error, Vec3 local_normal) {
        const Vec3 n = rotate(frame, local_normal);
        row(j.parent, j.child, error, {}, -n, {}, n);
    };
    if (limits.swing_half_angle && *limits.swing_half_angle < pi) {
        const Quaternion frame = parent_frame();
        const Vec3 swing_axis = rotate(relative(frame), axis[0]);
        const Vec3 cross_axis = cross(axis[0], swing_axis);
        const double sine = norm(cross_axis);
        const double error = std::atan2(sine, swing_axis.x) - *limits.swing_half_angle;
        if (error > 0) angular(frame, error, sine > 1e-12 ? cross_axis / sine : axis[1]);
    }
    if (limits.twist) {
        const Quaternion frame = parent_frame();
        const Quaternion q = principal(relative(frame));
        const double d = q.w * q.w + q.x * q.x;
        // At 180-degree swing twist is undefined; project swing first above.
        if (d > 1e-12) {
            const double error = violation(2 * std::atan2(q.x, q.w), *limits.twist);
            angular(frame, error, {1, (q.w * q.z + q.x * q.y) / d, (q.x * q.z - q.w * q.y) / d});
        }
    }
    for (std::size_t i = 0; i < 3; ++i) {
        if (!limits.angular[i]) continue;
        const Quaternion frame = parent_frame();
        const Vec3 p = log(relative(frame));
        angular(frame, violation(dot(p, axis[i]), *limits.angular[i]), angularGradient(p, axis[i]));
    }
}

void RigidRig::projectGrab(std::size_t body, const Grab& grab) {
    const auto& t = next_[body].pose;
    for (Vec3 n : axis) {
        const Vec3 arm = rotate(t.rotation, grab.local);
        const double error = dot(t.translation - grab.target + arm, n);
        row(body, bodies_.size(), error, n, cross(arm, n), {}, {});
    }
}

void RigidRig::step() {
    const double dt = settings_.step_seconds;
    std::copy(state_.begin(), state_.end(), next_.begin());
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        if (!bodies_[i].inverse) continue;
        auto& n = next_[i];
        n.velocity = checked(n.velocity * retention_ + settings_.gravity * dt);
        n.omega = checked(n.omega * retention_);
        n.pose.translation = checked(n.pose.translation + n.velocity * dt);
        n.pose.rotation = normalized(exp(n.omega * dt) * n.pose.rotation);
    }
    for (std::size_t iteration = 0; iteration < settings_.iterations; ++iteration) {
        for (const auto& joint : joints_) project(joint);
        for (std::size_t i = 0; i < grabs_.size(); ++i) {
            if (grabs_[i]) projectGrab(i, *grabs_[i]);
        }
    }
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        if (!bodies_[i].inverse) continue;
        auto& n = next_[i];
        const auto& old = state_[i].pose;
        const Quaternion predicted = normalized(exp(n.omega * dt) * old.rotation);
        n.velocity = checked((n.pose.translation - old.translation) / dt);
        n.omega = checked(n.omega + log(n.pose.rotation * inverse(predicted)) / dt);
    }
    state_.swap(next_);
}

} // namespace domiro::dynamics
