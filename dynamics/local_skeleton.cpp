// SPDX-License-Identifier: MIT
#include "local_skeleton.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace domiro::dynamics {
namespace {

constexpr double pi = 3.14159265358979323846;
constexpr double min_length = std::numeric_limits<double>::min();

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 operator/(Vec3 a, double s) { return {a.x / s, a.y / s, a.z / s}; }

double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double length(Vec3 a) { return std::hypot(a.x, a.y, a.z); }
double maxComponent(Vec3 a) { return std::max({std::abs(a.x), std::abs(a.y), std::abs(a.z)}); }
bool finite(Vec3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

Vec3 unitNonzero(Vec3 a) {
    const Vec3 scaled = a / maxComponent(a);
    return scaled / length(scaled);
}

Vec3 perpendicular(Vec3 unit) {
    // Choose an axis guaranteed to be nonparallel, with deterministic tie-breaking.
    const Vec3 axis = std::abs(unit.x) < 0.75 ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    return unitNonzero(cross(unit, axis));
}

Vec3 checked(Vec3 value) {
    if (!finite(value)) throw std::overflow_error("local skeleton calculation overflowed");
    return value;
}

} // namespace

LocalSkeleton::LocalSkeleton(std::vector<Joint> joints, Settings settings) : settings_(settings) {
    if (joints.empty()) throw std::invalid_argument("local skeleton needs at least one joint");
    if (!std::isfinite(settings.step_seconds) || settings.step_seconds <= 0 || settings.step_seconds > 1 ||
        !finite(settings.gravity) || !std::isfinite(settings.damping_per_second) ||
        settings.damping_per_second < 0 || settings.iterations == 0 || settings.iterations > 256 ||
        !std::isfinite(settings.stiffness) || settings.stiffness < 0) {
        throw std::invalid_argument("invalid local skeleton settings");
    }
    const double dt = settings.step_seconds;
    gravity_displacement_ = settings.gravity * dt * dt;
    retention_ = std::exp(-settings.damping_per_second * dt);
    const double spring = settings.stiffness * (dt * dt);
    spring_response_ = spring / (1 + spring);

    const std::size_t count = joints.size();
    rest_.reserve(count);
    inverse_mass_.reserve(count);
    for (const Joint& joint : joints) {
        if (joint.parent < -1 || (joint.parent >= 0 && static_cast<std::size_t>(joint.parent) >= count)) {
            throw std::invalid_argument("invalid local skeleton parent");
        }
        if (!finite(joint.rest) || !std::isfinite(joint.inverse_mass) || joint.inverse_mass < 0) {
            throw std::invalid_argument("invalid local skeleton rest position or inverse mass");
        }
        rest_.push_back(joint.rest);
        inverse_mass_.push_back(joint.inverse_mass);
    }

    // Iterative ancestry walk; no recursion or assumption about input ordering.
    enum class Visit { New, Walking, Done };
    std::vector<Visit> visit(count, Visit::New);
    const auto parentOf = [&](std::size_t joint) {
        return joints[joint].parent < 0 ? count : static_cast<std::size_t>(joints[joint].parent);
    };
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t cursor = i;
        while (cursor != count && visit[cursor] == Visit::New) {
            visit[cursor] = Visit::Walking;
            cursor = parentOf(cursor);
        }
        if (cursor != count && visit[cursor] == Visit::Walking) {
            throw std::invalid_argument("cycle in local skeleton");
        }
        cursor = i;
        while (cursor != count && visit[cursor] == Visit::Walking) {
            visit[cursor] = Visit::Done;
            cursor = parentOf(cursor);
        }
    }

    edges_.reserve(count - 1);
    for (std::size_t child = 0; child < count; ++child) {
        const std::size_t parent = parentOf(child);
        const auto& cone = joints[child].cone;
        if (parent == count) {
            if (cone) throw std::invalid_argument("cone on a local skeleton root");
            continue;
        }
        const Vec3 delta = rest_[child] - rest_[parent];
        if (!finite(delta)) throw std::invalid_argument("invalid local skeleton rest edge");
        const double rest_length = length(delta);
        if (!std::isfinite(rest_length) || rest_length < min_length) {
            throw std::invalid_argument("invalid local skeleton rest length");
        }
        Edge edge{parent, child, rest_length, delta / rest_length};
        if (cone) {
            if (!finite(cone->axis) || maxComponent(cone->axis) == 0 ||
                !std::isfinite(cone->half_angle_radians) ||
                cone->half_angle_radians < 0 || cone->half_angle_radians > pi) {
                throw std::invalid_argument("invalid local skeleton cone");
            }
            if (cone->half_angle_radians < pi) {
                edge.cone_axis = unitNonzero(cone->axis);
                edge.cone_angle = cone->half_angle_radians;
                edge.cone_cos = std::cos(edge.cone_angle);
                edge.cone_sin = std::sin(edge.cone_angle);
            }
        }
        edges_.push_back(edge);
    }

    positions_ = rest_;
    pins_.resize(count);
    displacement_.resize(count);
    next_.resize(count);
}

void LocalSkeleton::setConeAxis(std::size_t child, Vec3 axis) {
    if (!finite(axis) || maxComponent(axis) == 0) throw std::invalid_argument("invalid local skeleton cone axis");
    const auto edge = std::find_if(edges_.begin(), edges_.end(), [child](const Edge& e) { return e.child == child; });
    if (edge == edges_.end() || edge->cone_angle < 0) throw std::invalid_argument("local skeleton edge has no active cone");
    edge->cone_axis = unitNonzero(axis);
}

Vec3 LocalSkeleton::constrainDirection(std::size_t child, Vec3 direction) const {
    const auto edge = std::find_if(edges_.begin(), edges_.end(), [child](const Edge& e) { return e.child == child; });
    if (edge == edges_.end()) throw std::invalid_argument("local skeleton child has no edge");
    return constrainDirection(*edge, direction);
}

void LocalSkeleton::setPin(std::size_t joint, Vec3 target) {
    auto& pin = pins_.at(joint);
    if (!finite(target)) throw std::invalid_argument("nonfinite local skeleton pin");
    pin = target;
}

void LocalSkeleton::releasePin(std::size_t joint) {
    auto& pin = pins_.at(joint);
    if (pin) {
        pin.reset();
        displacement_[joint] = {};
    }
}

void LocalSkeleton::clearInertia() noexcept {
    std::fill(displacement_.begin(), displacement_.end(), Vec3{});
}

void LocalSkeleton::resetToRest() noexcept {
    std::copy(rest_.begin(), rest_.end(), positions_.begin());
    std::fill(pins_.begin(), pins_.end(), std::nullopt);
    clearInertia();
}

void LocalSkeleton::resetToPose(const std::vector<Vec3>& pose) {
    if (pose.size() != rest_.size() || !std::all_of(pose.begin(), pose.end(), finite)) {
        throw std::invalid_argument("invalid local skeleton entry pose");
    }
    if (&pose != &positions_) std::copy(pose.begin(), pose.end(), positions_.begin());
    std::fill(pins_.begin(), pins_.end(), std::nullopt);
    clearInertia();
}

void LocalSkeleton::teleport(Vec3 offset) {
    if (!finite(offset)) throw std::invalid_argument("nonfinite local skeleton teleport");
    for (std::size_t i = 0; i < positions_.size(); ++i) {
        next_[i] = checked(positions_[i] + offset);
        if (pins_[i]) checked(*pins_[i] + offset);
    }
    for (auto& pin : pins_) {
        if (pin) *pin = *pin + offset;
    }
    positions_.swap(next_);
    clearInertia();
}

double LocalSkeleton::weight(std::size_t joint) const noexcept {
    return pins_[joint] ? 0 : inverse_mass_[joint];
}

Vec3 LocalSkeleton::constrainDirection(const Edge& edge, Vec3 direction) {
    if (edge.cone_angle < 0) return direction;
    const Vec3 binormal = cross(edge.cone_axis, direction);
    const double sine = length(binormal);
    if (std::atan2(sine, dot(edge.cone_axis, direction)) <= edge.cone_angle) return direction;
    const Vec3 tangent = sine >= min_length ? cross(binormal / sine, edge.cone_axis) : perpendicular(edge.cone_axis);
    return edge.cone_axis * edge.cone_cos + tangent * edge.cone_sin;
}

void LocalSkeleton::project(const Edge& edge) {
    const double wp = weight(edge.parent);
    const double wc = weight(edge.child);
    const double max_weight = std::max(wp, wc);
    if (max_weight == 0) return;

    Vec3& parent = next_[edge.parent];
    Vec3& child = next_[edge.child];
    const Vec3 delta = checked(child - parent);
    const double distance = length(delta);
    if (!std::isfinite(distance)) throw std::overflow_error("local skeleton edge overflowed");
    const Vec3 direction = constrainDirection(edge, distance >= min_length ? delta / distance : edge.rest_direction);

    // Project the endpoint separation onto the allowed length/direction, then
    // split the correction by inverse mass. Normalize first to avoid wp+wc overflow.
    const Vec3 separation = direction * edge.length;
    if (wp == 0) {
        child = checked(parent + separation);
    } else if (wc == 0) {
        parent = checked(child - separation);
    } else {
        const Vec3 error = checked(delta - separation);
        const double p = wp / max_weight;
        const double c = wc / max_weight;
        parent = checked(parent + error * (p / (p + c)));
        child = checked(child - error * (c / (p + c)));
    }
}

void LocalSkeleton::step() { advance(nullptr); }

void LocalSkeleton::stepToward(const std::vector<Vec3>& target) {
    if (target.size() != positions_.size() || !std::all_of(target.begin(), target.end(), finite)) {
        throw std::invalid_argument("invalid local skeleton target pose");
    }
    advance(spring_response_ > 0 ? &target : nullptr);
}

bool LocalSkeleton::stationary(double max_displacement) const noexcept {
    return std::all_of(displacement_.begin(), displacement_.end(), [max_displacement](Vec3 delta) {
        return maxComponent(delta) <= max_displacement;
    });
}

void LocalSkeleton::advance(const std::vector<Vec3>* target) {
    for (std::size_t i = 0; i < positions_.size(); ++i) {
        if (pins_[i]) {
            next_[i] = *pins_[i];
        } else if (inverse_mass_[i] == 0) {
            next_[i] = positions_[i];
        } else {
            Vec3 delta = displacement_[i] * retention_ + gravity_displacement_;
            // Implicit position spring: no explicit stiffness limit tied to dt.
            if (target) delta = delta * (1 - spring_response_) + ((*target)[i] - positions_[i]) * spring_response_;
            next_[i] = checked(positions_[i] + delta);
        }
    }
    for (std::size_t iteration = 0; iteration < settings_.iterations; ++iteration) {
        for (const Edge& edge : edges_) project(edge);
    }
    // Validate every inferred displacement before committing any public state.
    for (std::size_t i = 0; i < positions_.size(); ++i) {
        if (weight(i) != 0) checked(next_[i] - positions_[i]);
    }
    for (std::size_t i = 0; i < positions_.size(); ++i) {
        displacement_[i] = weight(i) == 0 ? Vec3{} : next_[i] - positions_[i];
    }
    positions_.swap(next_);
}

} // namespace domiro::dynamics
