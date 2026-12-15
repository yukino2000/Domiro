// SPDX-License-Identifier: MIT
#pragma once
#include "grabs.hpp"
#include "scene.hpp"

namespace domiro::player::attachment_detail {
using animation::Mat4;
using grip_detail::TriangleRange;

inline Mat4 affine(const std::array<double, 12>& rows) {
    Mat4 m;
    std::copy(rows.begin(), rows.end(), m.elements.begin());
    return m;
}

inline Mat4 readAffine(const Json& value) {
    check(value.is_array() && value.size() == 12, "attachment affine requires 12 row-major components");
    std::array<double, 12> rows;
    for (std::size_t i = 0; i < rows.size(); ++i) rows[i] = grip_detail::number(value[i]);
    const double s = std::max({std::abs(rows[0]), std::abs(rows[1]), std::abs(rows[2]), std::abs(rows[4]),
        std::abs(rows[5]), std::abs(rows[6]), std::abs(rows[8]), std::abs(rows[9]), std::abs(rows[10])});
    check(s > 0, "singular attachment affine");
    const double a = rows[0]/s, b = rows[1]/s, c = rows[2]/s;
    const double d = rows[4]/s, e = rows[5]/s, f = rows[6]/s;
    const double g = rows[8]/s, h = rows[9]/s, i = rows[10]/s;
    check(a*(e*i-f*h) - b*(d*i-f*g) + c*(d*h-e*g) != 0, "singular attachment affine");
    return affine(rows);
}

inline Vec3 renderPoint(animation::Vec3 p) {
    constexpr auto max = std::numeric_limits<float>::max();
    check(std::abs(p.x) <= max && std::abs(p.y) <= max && std::abs(p.z) <= max,
          "attachment position outside render range");
    return {float(p.x), float(p.y), float(p.z)};
}

inline Vec3 faceNormal(const Triangle& t) noexcept {
    const double ax = double(t[1].x)-t[0].x, ay = double(t[1].y)-t[0].y, az = double(t[1].z)-t[0].z;
    const double bx = double(t[2].x)-t[0].x, by = double(t[2].y)-t[0].y, bz = double(t[2].z)-t[0].z;
    const double x = ay*bz-az*by, y = az*bx-ax*bz, z = ax*by-ay*bx;
    const double n = std::hypot(x,y,z);
    return n > 0 ? Vec3{float(x/n),float(y/n),float(z/n)} : Vec3{};
}

// An immutable bind mesh and the exact slots it owns. Always rebuild from
// accessory-local bind points, not from last frame's rendered triangles.
class Geometry {
public:
    Geometry(std::vector<TriangleRange> ranges, const Mat4& jointFromModel, const Mat4& modelFromWorld,
             const std::vector<Triangle>& rest) : ranges_(std::move(ranges)), joint_from_model_(jointFromModel) {
        std::size_t count = 0;
        for (const auto r : ranges_) count += r.count;
        local_.reserve(count);
        for (const auto r : ranges_) for (std::size_t t = r.offset; t < r.offset+r.count; ++t) {
            auto& local = local_.emplace_back();
            for (std::size_t j = 0; j < 3; ++j) {
                const auto p = rest[t][j];
                local[j] = modelFromWorld.transformPoint({p.x,p.y,p.z});
                check(std::isfinite(local[j].x) && std::isfinite(local[j].y) && std::isfinite(local[j].z),
                      "nonfinite attachment bind position");
            }
        }
    }

    // Stage every corner before touching the visible slots. A failed affine
    // cannot leave a triangle partially updated; retry from bind next frame.
    std::optional<Mat4> stage(const Mat4& worldFromJoint, std::vector<Triangle>& pending) const {
        const auto worldFromModel = worldFromJoint * joint_from_model_;
        if (last_ && last_->elements == worldFromModel.elements) return std::nullopt;
        pending.resize(local_.size());
        for (std::size_t t = 0; t < local_.size(); ++t)
            for (std::size_t j = 0; j < 3; ++j)
                pending[t][j] = renderPoint(worldFromModel.transformPoint(local_[t][j]));
        return worldFromModel;
    }

    void publish(const Mat4& worldFromModel, const std::vector<Triangle>& pending,
                 std::vector<Triangle>& visible) noexcept {
        auto from = pending.begin();
        for (const auto r : ranges_) {
            std::copy_n(from,r.count,visible.begin()+r.offset);
            from += r.count;
        }
        last_ = worldFromModel;
    }

    void sync(const std::vector<Triangle>& visible, RenderScene& draw) const {
        for (const auto r : ranges_) {
            check(r.offset <= draw.triangles.size() && r.count <= draw.triangles.size()-r.offset,
                  "attachment range outside rich render scene");
            if (last_) for (std::size_t i=0;i<draw.particle_collision_models.size();++i) {
                const auto& m=draw.particle_collision_models[i];
                if (m.first==r.offset && m.count==r.count)
                    std::copy_n(last_->elements.begin(),12,draw.particle_collision_pose[i].world.begin());
            }
            for (std::size_t t = r.offset; t < r.offset+r.count; ++t) {
                const auto model = draw.triangles[t].model;
                if (model != no_scene_model && draw.models[model].first_triangle == t && last_)
                    std::copy_n(last_->elements.begin(), 12, draw.models[model].world_from_model.begin());
                const auto normal = faceNormal(visible[t]);
                for (std::size_t j = 0; j < 3; ++j) {
                    draw.triangles[t].vertices[j].position = visible[t][j];
                    draw.triangles[t].vertices[j].normal = normal;
                }
            }
        }
    }

private:
    std::vector<TriangleRange> ranges_;
    Mat4 joint_from_model_;
    std::vector<std::array<animation::Vec3,3>> local_;
    std::optional<Mat4> last_;
};
} // namespace domiro::player::attachment_detail
