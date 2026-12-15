// SPDX-License-Identifier: MIT
#pragma once

#include "rig_joints.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace domiro::dynamics::rig_math {

constexpr double pi = 3.14159265358979323846;
constexpr std::array<Vec3, 3> axis{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator-(Vec3 a) { return {-a.x, -a.y, -a.z}; }
inline Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 operator/(Vec3 a, double s) { return {a.x / s, a.y / s, a.z / s}; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double norm(Vec3 a) { return std::hypot(a.x, a.y, a.z); }
inline bool finite(Vec3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
inline bool finite(Quaternion q) { return finite(Vec3{q.x, q.y, q.z}) && std::isfinite(q.w); }
inline Vec3 xyz(Quaternion q) { return {q.x, q.y, q.z}; }
inline Quaternion quat(Vec3 v, double w) { return {v.x, v.y, v.z, w}; }
inline Quaternion inverse(Quaternion q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Quaternion operator*(Quaternion a, Quaternion b) {
    const Vec3 u = xyz(a), v = xyz(b);
    return quat(u * b.w + v * a.w + cross(u, v), a.w * b.w - dot(u, v));
}
inline Quaternion normalized(Quaternion q) {
    const double m = std::max({std::abs(q.x), std::abs(q.y), std::abs(q.z), std::abs(q.w)});
    if (!finite(q) || m == 0) throw std::invalid_argument("invalid rig quaternion");
    const Vec3 v = xyz(q) / m;
    const double w = q.w / m;
    const double l = std::sqrt(dot(v, v) + w * w);
    return quat(v / l, w / l);
}
inline Vec3 rotate(Quaternion q, Vec3 v) {
    const Vec3 t = cross(xyz(q), v) * 2;
    return v + t * q.w + cross(xyz(q), t);
}
inline Quaternion exp(Vec3 v) {
    const double l = norm(v);
    if (!std::isfinite(l)) throw std::overflow_error("rig angular displacement overflow");
    return l < 1e-8 ? normalized(quat(v * 0.5, 1)) : quat(v * (std::sin(l * 0.5) / l), std::cos(l * 0.5));
}
inline Quaternion principal(Quaternion q) {
    if (q.w < 0 || (q.w == 0 && (q.x < 0 || (q.x == 0 && (q.y < 0 || (q.y == 0 && q.z < 0)))))) {
        return quat(-xyz(q), -q.w);
    }
    return q;
}
inline Vec3 log(Quaternion q) {
    q = principal(q);
    const double l = norm(xyz(q));
    return l < 1e-8 ? xyz(q) * 2 : xyz(q) * (2 * std::atan2(l, q.w) / l);
}
inline Vec3 checked(Vec3 v) {
    if (!finite(v)) throw std::overflow_error("rig vector overflow");
    return v;
}
inline TRS rigid(TRS t) {
    if (!finite(t.translation) || t.scale.x != 1 || t.scale.y != 1 || t.scale.z != 1) {
        throw std::invalid_argument("rig transforms must be finite with unit scale");
    }
    t.rotation = normalized(t.rotation);
    return t;
}
inline TRS compose(const TRS& a, const TRS& b) {
    return {checked(a.translation + rotate(a.rotation, b.translation)), normalized(a.rotation * b.rotation)};
}
inline TRS inverse(const TRS& t) {
    const auto q = inverse(t.rotation);
    return {checked(rotate(q, -t.translation)), q};
}
inline TRS blend(const TRS& from, const TRS& to, double alpha) {
    return {checked(from.translation * (1 - alpha) + to.translation * alpha),
            normalized(from.rotation * exp(log(inverse(from.rotation) * to.rotation) * alpha))};
}

} // namespace domiro::dynamics::rig_math
