#pragma once

#include "render.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>

namespace domiro {

enum class ProjectionKind { orthographic, perspective };
enum class AmbientSource { Color, Sky };
struct AmbientEnvironment {
    bool enabled = true;
    AmbientSource source = AmbientSource::Color;
    Vec3 color{};
    float intensity = 1;
    bool operator==(const AmbientEnvironment& rhs) const {
        return enabled == rhs.enabled && source == rhs.source && intensity == rhs.intensity &&
            color.x == rhs.color.x && color.y == rhs.color.y && color.z == rhs.color.z;
    }
    bool valid() const {
        return (source == AmbientSource::Color || source == AmbientSource::Sky) &&
            std::isfinite(intensity) && intensity >= 0 &&
            color.x >= 0 && color.x <= 1 && color.y >= 0 && color.y <= 1 && color.z >= 0 && color.z <= 1;
    }
};
struct Camera {
    ProjectionKind projection = ProjectionKind::orthographic;
    Vec3 eye{0, 0, 5}, target{0, 0, 0}, up{0, 1, 0};
    double ortho_height = 2, fov_y_degrees = 60, near_plane = 0.1, far_plane = 1000;
    std::optional<AmbientEnvironment> ambient;
    std::uint32_t cull_mask = UINT32_MAX;
    float exposure = 1; // Linear scene-to-output multiplier, before the display transfer.
};
struct Viewport { int width, height; };
struct ClipPoint { double x, y, z, w; };
struct ScreenPoint { double x, y, depth; bool in_front, inside; };
struct PickRay { Vec3 origin, direction; double t_min, t_max; };

// Right-handed, camera looks down local -Z. Pixels start at the top left;
// OpenGL homogeneous clip planes use [-w,+w], with near at +w (reversed Z).
class CameraView {
public:
    CameraView(const Camera& camera, Viewport viewport)
        : viewport_(viewport), eye_(point(camera.eye)), near_(camera.near_plane), far_(camera.far_plane),
          perspective_(camera.projection == ProjectionKind::perspective), ambient_(camera.ambient),
          cull_mask_(camera.cull_mask), exposure_(camera.exposure) {
        if (viewport.width <= 0 || viewport.height <= 0 || !finite(eye_) || !finite(point(camera.target)) ||
            !finite(point(camera.up)) || !(near_ > 0) || !(far_ > near_) || !std::isfinite(far_)) {
            throw std::invalid_argument("invalid camera or viewport");
        }
        if (!(exposure_ > 0 && exposure_ <= 65504)) throw std::invalid_argument("camera exposure must be in (0,65504]");
        forward_ = normalize(sub(point(camera.target), eye_));
        right_ = normalize(cross(forward_, normalize(point(camera.up))));
        up_ = cross(right_, forward_);
        const double aspect = double(viewport.width) / viewport.height;
        const double half = perspective_ ? std::tan(camera.fov_y_degrees * 0.0087266462599716478846) : camera.ortho_height * 0.5;
        if (!(half > 0) || !std::isfinite(half) || (perspective_ && !(camera.fov_y_degrees > 0 && camera.fov_y_degrees < 180)) ||
            (camera.projection != ProjectionKind::orthographic && !perspective_)) {
            throw std::invalid_argument("invalid camera projection");
        }
        half_h_ = half;
        half_w_ = half * aspect;
        z_scale_ = perspective_ ? -(1 + 2 * (near_ / (far_ - near_))) : -2 / (far_ - near_);
        z_offset_ = perspective_ ? near_ * (1 - z_scale_) : 1 - near_ * z_scale_;
        if (!std::isfinite(1 / half_w_) || !std::isfinite(1 / half_h_) || !std::isfinite(half_w_) ||
            !std::isfinite(z_scale_) || !std::isfinite(z_offset_)) {
            throw std::invalid_argument("camera projection is outside the supported numeric range");
        }
    }

    ClipPoint clip(Vec3 world) const {
        return clip_delta(sub(point(world), eye_));
    }

    // Double-precision inputs for a shader evaluating the same projection,
    // including eye-relative subtraction and the reversed-Z clip transform.
    using ProjectionRows = std::array<double, 20>;
    ProjectionRows projection_rows() const {
        return {eye_.x, eye_.y, eye_.z, 0,
                right_.x, right_.y, right_.z, half_w_,
                up_.x, up_.y, up_.z, half_h_,
                forward_.x, forward_.y, forward_.z, perspective_ ? 1.0 : 0.0,
                z_scale_, z_offset_, 0, 0};
    }

    bool perspective() const { return perspective_; }
    double near_distance() const { return near_; }
    double far_distance() const { return far_; }

    // The linear part of clip(), without camera translation, for render-only offsets.
    ClipPoint clip_direction(Vec3 direction) const {
        const auto d = point(direction);
        const double depth = dot(d, forward_);
        return {dot(d, right_) / half_w_, dot(d, up_) / half_h_, depth * z_scale_, perspective_ ? depth : 0.0};
    }

    ScreenPoint project(Vec3 world) const {
        const double distance = view_depth(world);
        const auto p = clip(world);
        const bool in_front = distance > 0;
        if (!in_front || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            const double missing = std::numeric_limits<double>::quiet_NaN();
            return {missing, missing, missing, in_front, false};
        }
        const double x = p.x / p.w, y = p.y / p.w, z = p.z / p.w;
        return {(x + 1) * viewport_.width * 0.5, (1 - y) * viewport_.height * 0.5, (z + 1) * 0.5,
                in_front, x >= -1 && x <= 1 && y >= -1 && y <= 1 && distance >= near_ && distance <= far_};
    }

    // Screen coordinates may be outside the viewport. Perspective starts at the
    // eye; orthographic starts on the near plane. t_min/t_max bound visible hits.
    PickRay pickRay(double x, double y) const {
        if (!std::isfinite(x) || !std::isfinite(y)) throw std::invalid_argument("invalid pick coordinate");
        const D3 offset = add(scale(right_, (2 * (x / viewport_.width) - 1) * half_w_),
                              scale(up_, (1 - 2 * (y / viewport_.height)) * half_h_));
        if (perspective_) {
            const auto direction = normalize(add(offset, forward_));
            const auto cosine = dot(direction, forward_);
            if (!(cosine > 0) || !std::isfinite(far_ / cosine)) throw std::invalid_argument("pick ray out of range");
            return {vec(eye_), vec(direction), near_ / cosine, far_ / cosine};
        }
        return {vec(add(eye_, add(offset, scale(forward_, near_)))), vec(forward_), 0, far_ - near_};
    }

    double view_depth(Vec3 world) const { return dot(sub(point(world), eye_), forward_); }
    Vec3 forward() const { return vec(forward_); }
    Vec3 to_camera(Vec3 world) const {
        const auto direction = perspective_ ? sub(eye_, point(world)) : scale(forward_, -1);
        return vec(dot(direction, direction) > 0 ? normalize(direction) : scale(forward_, -1));
    }
    Viewport viewport() const { return viewport_; }
    const std::optional<AmbientEnvironment>& ambient() const { return ambient_; }
    std::uint32_t cull_mask() const { return cull_mask_; }
    float exposure() const { return exposure_; }

private:
    struct D3 { double x, y, z; };
    Viewport viewport_;
    D3 eye_, forward_{}, right_{}, up_{};
    double near_, far_, half_w_ = 1, half_h_ = 1, z_scale_ = 0, z_offset_ = 0;
    bool perspective_;
    std::optional<AmbientEnvironment> ambient_;
    std::uint32_t cull_mask_;
    float exposure_;
    ClipPoint clip_delta(D3 delta) const {
        const double depth = dot(delta, forward_);
        return {dot(delta, right_) / half_w_, dot(delta, up_) / half_h_, depth * z_scale_ + z_offset_,
                perspective_ ? depth : 1.0};
    }
    static D3 point(Vec3 v) { return {v.x, v.y, v.z}; }
    static Vec3 vec(D3 v) {
        constexpr double m = std::numeric_limits<float>::max();
        if (!finite(v) || std::abs(v.x) > m || std::abs(v.y) > m || std::abs(v.z) > m) {
            throw std::invalid_argument("camera point out of float range");
        }
        return {float(v.x), float(v.y), float(v.z)};
    }
    static bool finite(D3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
    static D3 add(D3 a, D3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    static D3 sub(D3 a, D3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    static D3 scale(D3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
    static double dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    static D3 cross(D3 a, D3 b) { return {a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x}; }
    static D3 normalize(D3 v) {
        const double n = std::hypot(v.x, v.y, v.z);
        if (!(n > 0) || !std::isfinite(n)) throw std::invalid_argument("degenerate camera basis");
        return {v.x / n, v.y / n, v.z / n};
    }
};

} // namespace domiro
