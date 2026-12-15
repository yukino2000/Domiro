// SPDX-License-Identifier: MIT
#pragma once
#include "../runtime/camera.hpp"
#include "../dynamics/interactive_rig.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace domiro::player {
namespace overlay_detail {
using Polygon = std::array<ClipPoint, 10>;
inline bool project_triangle(const Triangle& triangle, const CameraView& view, Polygon& polygon) {
    for (std::size_t i = 0; i < triangle.size(); ++i) polygon[i] = view.clip(triangle[i]);
    // Most triangles are inside the view. A convex frustum needs no clipping
    // when it contains all three corners; boundary points are inside as before.
    const auto inside = [](ClipPoint p) {
        return p.w > 0 && std::isfinite(p.w) &&
            std::abs(p.x) <= p.w && std::abs(p.y) <= p.w && std::abs(p.z) <= p.w;
    };
    return inside(polygon[0]) && inside(polygon[1]) && inside(polygon[2]);
}

inline std::size_t clip_projected(Polygon& polygon) {
    Polygon next;
    std::size_t length = 3;
    for (int plane = 0; plane < 6; ++plane) {
        const auto distance = [plane](ClipPoint p) {
            const double value = plane < 2 ? p.x : plane < 4 ? p.y : p.z;
            return p.w + (plane % 2 ? -value : value);
        };
        std::size_t count = 0;
        auto previous = polygon[length - 1];
        auto dp = distance(previous);
        for (std::size_t i = 0; i < length; ++i) {
            const auto vertex = polygon[i];
            const auto dv = distance(vertex);
            if ((dp < 0 && dv > 0) || (dp > 0 && dv < 0)) {
                const auto t = dp / (dp - dv);
                next[count++] = {previous.x + (vertex.x - previous.x) * t,
                                 previous.y + (vertex.y - previous.y) * t,
                                 previous.z + (vertex.z - previous.z) * t,
                                 previous.w + (vertex.w - previous.w) * t};
            }
            if (dv >= 0) next[count++] = vertex;
            previous = vertex;
            dp = dv;
        }
        if (count < 3) return 0;
        std::copy_n(next.begin(), count, polygon.begin());
        length = count;
    }
    return length;
}

inline std::size_t clip(const Triangle& triangle, const CameraView& view, Polygon& polygon) {
    return project_triangle(triangle, view, polygon) ? triangle.size() : clip_projected(polygon);
}

// Only a pixel covered by a grant can be admitted. Occluders still take part
// in the depth test there, including ungranted geometry in front of a grant.
struct PixelBox {
    int left = 0, top = 0, right = -1, bottom = -1; // Inclusive raster bounds.
    bool empty() const { return left > right || top > bottom; }
};

inline PixelBox intersection(PixelBox a, PixelBox b) {
    return {std::max(a.left, b.left), std::max(a.top, b.top),
            std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
}

inline double pixel_x(double x, int width) { return (1 + x) * width / 2; }
inline double pixel_y(double y, int height) { return (1 - y) * height / 2; }

// Only used for wholly in-frustum orthographic triangles (w == 1). Mapping
// the extrema with the rasterizer's own monotone pixel conversion makes the
// strict rejection exact, including a vertex on an integer crop boundary.
inline bool misses_ortho_crop(const Polygon& p, PixelBox box, int width, int height) {
    return pixel_y(std::max({p[0].y, p[1].y, p[2].y}), height) > box.bottom ||
           pixel_y(std::min({p[0].y, p[1].y, p[2].y}), height) < box.top ||
           pixel_x(std::max({p[0].x, p[1].x, p[2].x}), width) < box.left ||
           pixel_x(std::min({p[0].x, p[1].x, p[2].x}), width) > box.right;
}
inline PixelBox grant_bounds(int w,int h,const CameraView& view,const std::vector<Triangle>& geometry,
                             const std::vector<dynamics::TriangleRange>& grants) {
    PixelBox box{w,h,-1,-1};
    std::size_t total=0;
    for(auto r:grants){
        total+=r.count;
        if(total>geometry.size()/8) return {0,0,w-1,h-1}; // avoid two full projection passes
    }
    for(auto r:grants) for(std::size_t i=r.offset;i<r.offset+r.count;++i){
        Polygon p;const auto n=clip(geometry[i],view,p);
        for(std::size_t j=0;j<n;++j){
            if(!(p[j].w>0)) continue;
            const auto x=p[j].x/p[j].w,y=p[j].y/p[j].w;
            if(!std::isfinite(x)||!std::isfinite(y))continue;
            const auto px=(1+std::clamp(x,-1.,1.))*w/2, py=(1-std::clamp(y,-1.,1.))*h/2;
            box.left=std::min(box.left,int(std::floor(px))); box.right=std::max(box.right,int(std::ceil(px)));
            box.top=std::min(box.top,int(std::floor(py))); box.bottom=std::max(box.bottom,int(std::ceil(py)));
        }
    }
    box.right=std::min(w-1,box.right);box.bottom=std::min(h-1,box.bottom);return box;
}
}

// Per-surface scratch; callers must consume the mask before building another.
// Top-down physical pixels are admitted only when alpha >=128 and their
// front-most geometric hit belongs to an authored grant. At shared integer
// boundaries the scene's analytic picker still decides whether a press is accepted.
class OverlayAdmission {
public:
    const std::vector<std::uint8_t>& build(const Frame& frame, const Camera& camera,
        const std::vector<Triangle>& geometry, const std::vector<dynamics::TriangleRange>& grants,
        const overlay_detail::PixelBox* alphaBounds = nullptr);
    const std::vector<std::uint8_t>& build_alpha(int width, int height,
        overlay_detail::PixelBox alphaBounds, const std::vector<std::uint8_t>& alpha, int stride,
        const Camera& camera, const std::vector<Triangle>& geometry,
        const std::vector<dynamics::TriangleRange>& grants);
    // The MASK path already resolved fragment coverage and depth on the GPU.
    const std::vector<std::uint8_t>& build_masked(const Frame& frame, const std::vector<std::uint32_t>& owners,
        std::size_t triangleCount, const std::vector<dynamics::TriangleRange>& grants,
        const overlay_detail::PixelBox* alphaBounds = nullptr) {
        validate(frame);
        if (owners.size() != frame.pixels.size()) throw std::runtime_error("invalid MASK pick extent");
        prepare(triangleCount, grants);
        auto box = extent(frame);
        if (alphaBounds) box = overlay_detail::intersection(box, *alphaBounds);
        if (grants.empty()) box = {};
        reset_mask(frame.width, frame.height, box);
        if (!box.empty()) for (int y = box.top; y <= box.bottom; ++y) {
            auto i = static_cast<std::size_t>(y) * frame.width + box.left;
            for (int x = box.left; x <= box.right; ++x, ++i) {
                const auto id = owners[i];
                mask_[i] = id && id <= eligible_.size() && eligible_[id - 1] && frame.pixels[i].a >= 128;
            }
        }
        return mask_;
    }
    overlay_detail::PixelBox bounds() const { return bounds_; }

private:
    static overlay_detail::PixelBox extent(const Frame& frame) {
        return {0, 0, frame.width - 1, frame.height - 1};
    }
    static void validate(const Frame& frame) {
        if (frame.width <= 0 || frame.height <= 0 || frame.width > max_extent || frame.height > max_extent ||
            frame.pixels.size() != static_cast<std::size_t>(frame.width) * frame.height || frame.pixels.size() > max_pixels)
            throw std::runtime_error("invalid overlay admission extent");
    }
    template<class AlphaAt>
    const std::vector<std::uint8_t>& build_samples(int width, int height, const Camera& camera,
        const std::vector<Triangle>& geometry, const std::vector<dynamics::TriangleRange>& grants,
        const overlay_detail::PixelBox* alphaBounds, AlphaAt alpha_at);
    void reset_mask(int width, int height, overlay_detail::PixelBox next) {
        const auto pixels = static_cast<std::size_t>(width) * height;
        if (mask_width_ != width || mask_.size() != pixels) {
            mask_.assign(pixels, 0);
            mask_width_ = width;
        } else if (!bounds_.empty()) {
            // No previous result can be nonzero outside its crop.
            for (int y = bounds_.top; y <= bounds_.bottom; ++y)
                std::fill_n(mask_.data() + static_cast<std::size_t>(y) * mask_width_ + bounds_.left,
                            bounds_.right - bounds_.left + 1, std::uint8_t{0});
        }
        bounds_ = next;
    }
    void prepare(std::size_t geometrySize, const std::vector<dynamics::TriangleRange>& grants) {
        const auto equal = [](auto a, auto b) { return a.offset == b.offset && a.count == b.count; };
        if (eligible_.size() == geometrySize &&
            std::equal(grants.begin(), grants.end(), ranges_.begin(), ranges_.end(), equal)) return;
        for (const auto span : grants) {
            if (span.offset > geometrySize || span.count > geometrySize - span.offset)
                throw std::runtime_error("invalid overlay admission range");
        }
        auto ranges = grants;
        eligible_.resize(geometrySize);
        std::fill(eligible_.begin(), eligible_.end(), std::uint8_t{0});
        for (const auto span : ranges)
            std::fill_n(eligible_.begin() + span.offset, span.count, std::uint8_t{1});
        ranges_.swap(ranges);
    }

    std::vector<dynamics::TriangleRange> ranges_;
    std::vector<std::uint8_t> eligible_, mask_;
    overlay_detail::PixelBox bounds_{};
    int mask_width_ = 0;
    std::vector<float> depths_;
    friend std::vector<std::uint8_t> overlay_admission(const Frame&, const Camera&,
        const std::vector<Triangle>&, const std::vector<dynamics::TriangleRange>&);
};

inline const std::vector<std::uint8_t>& OverlayAdmission::build(const Frame& frame, const Camera& camera,
    const std::vector<Triangle>& geometry, const std::vector<dynamics::TriangleRange>& grants,
    const overlay_detail::PixelBox* alphaBounds) {
    validate(frame);
    return build_samples(frame.width, frame.height, camera, geometry, grants, alphaBounds,
        [&](int, int, std::size_t i) { return frame.pixels[i].a; });
}

inline const std::vector<std::uint8_t>& OverlayAdmission::build_alpha(int width, int height,
    overlay_detail::PixelBox box, const std::vector<std::uint8_t>& alpha, int stride,
    const Camera& camera, const std::vector<Triangle>& geometry,
    const std::vector<dynamics::TriangleRange>& grants) {
    if (width <= 0 || height <= 0 || width > max_extent || height > max_extent ||
        static_cast<std::uint64_t>(width) * height > max_pixels ||
        (!box.empty() && (box.left < 0 || box.top < 0 || box.right >= width || box.bottom >= height ||
         stride < box.right - box.left + 1 ||
         alpha.size() < static_cast<std::size_t>(box.bottom - box.top) * stride + box.right - box.left + 1))) {
        throw std::runtime_error("invalid overlay alpha region");
    }
    return build_samples(width, height, camera, geometry, grants, &box, [&](int x, int y, std::size_t) {
        return alpha[static_cast<std::size_t>(y - box.top) * stride + x - box.left];
    });
}

template<class AlphaAt>
const std::vector<std::uint8_t>& OverlayAdmission::build_samples(int width, int height,
    const Camera& camera, const std::vector<Triangle>& geometry, const std::vector<dynamics::TriangleRange>& grants,
    const overlay_detail::PixelBox* alphaBounds, AlphaAt alpha_at) {
    if (grants.empty()) {
        mask_.clear();
        bounds_ = {};
        return mask_;
    }
    const CameraView view(camera, {width, height});
    prepare(geometry.size(), grants);
    auto box = overlay_detail::grant_bounds(width, height, view, geometry, grants);
    if (alphaBounds) box = overlay_detail::intersection(box, *alphaBounds);
    reset_mask(width, height, box);
    if (box.empty()) return mask_;
    const auto depthStride = box.right - box.left + 1;
    depths_.assign(static_cast<std::size_t>(depthStride) * (box.bottom - box.top + 1), -2.f);
    const bool fullWidth = box.left == 0 && box.right == width - 1;
    const bool orthoCrop = camera.projection == ProjectionKind::orthographic &&
        (!fullWidth || box.top != 0 || box.bottom != height - 1);
    // Bound scan conversion including occluders; an incomplete mask may
    // admit a hidden face, so refuse it rather than silently broadening input.
    std::uint64_t work = 0;
    constexpr std::uint64_t max_work = 32 * 1024 * 1024;
    const auto edge = [](ClipPoint a, ClipPoint b, double x, double y) {
        return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
    };
    for (std::size_t t = 0; t < geometry.size(); ++t) {
        overlay_detail::Polygon poly;
        std::size_t count = 3;
        if (overlay_detail::project_triangle(geometry[t], view, poly)) {
            if (orthoCrop && overlay_detail::misses_ortho_crop(poly, box, width, height)) continue;
            // Projection already proved finite NDC in [-1, 1]; don't check
            // or clamp these vertices again.
            for (std::size_t i = 0; i < 3; ++i) {
                auto& p = poly[i];
                if (p.w != 1) { p.x /= p.w; p.y /= p.w; p.z /= p.w; }
                p.x = overlay_detail::pixel_x(p.x, width);
                p.y = overlay_detail::pixel_y(p.y, height);
            }
        } else {
            count = overlay_detail::clip_projected(poly);
            for (std::size_t i = 0; i < count; ++i) {
                auto& p = poly[i];
                if (p.w <= 0) { count = 0; break; }
                if (p.w != 1) { p.x /= p.w; p.y /= p.w; p.z /= p.w; }
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) { count = 0; break; }
                p.x = overlay_detail::pixel_x(std::clamp(p.x, -1., 1.), width);
                p.y = overlay_detail::pixel_y(std::clamp(p.y, -1., 1.), height);
            }
        }
        if (!count) continue;
        const auto eligible = eligible_[t];
        const auto a = poly[0];
        for (std::size_t i = 2; i < count; ++i) {
            const auto b = poly[i - 1], d = poly[i];
            const double area = edge(a, b, d.x, d.y);
            if (!area) continue;
            const int left = std::max(box.left,static_cast<int>(std::ceil(std::min({a.x,b.x,d.x}))));
            const int top = std::max(box.top,static_cast<int>(std::ceil(std::min({a.y,b.y,d.y}))));
            const int right = std::min(box.right,static_cast<int>(std::floor(std::max({a.x,b.x,d.x}))));
            const int bottom = std::min(box.bottom,static_cast<int>(std::floor(std::max({a.y,b.y,d.y}))));
            if (left > right || top > bottom) continue;
            work += static_cast<std::uint64_t>(right - left + 1) * (bottom - top + 1);
            if (work > max_work) throw std::runtime_error("overlay grant hit-test budget exceeded");
            for (int y = top; y <= bottom; ++y) for (int x = left; x <= right; ++x) {
                const auto index = static_cast<std::size_t>(y) * width + x;
                if (alpha_at(x, y, index) < 128) continue;
                const auto v = edge(d, a, x, y) / area, w = edge(a, b, x, y) / area;
                const auto u = 1 - v - w;
                if (u < 0 || v < 0 || w < 0) continue;
                const auto depth = static_cast<float>(u * a.z + v * b.z + w * d.z);
                auto& priorDepth = depths_[static_cast<std::size_t>(y - box.top) * depthStride + x - box.left];
                if (depth > priorDepth) {
                    priorDepth = depth;
                    mask_[index] = eligible;
                } else if (depth == priorDepth && !eligible) {
                    mask_[index] = 0; // Conservative for coplanar / quantized ties.
                }
            }
        }
    }
    return mask_;
}

// One-shot caller: return the owned mask without copying it.
inline std::vector<std::uint8_t> overlay_admission(const Frame& frame, const Camera& camera,
    const std::vector<Triangle>& geometry, const std::vector<dynamics::TriangleRange>& grants) {
    OverlayAdmission admission;
    admission.build(frame, camera, geometry, grants);
    return std::move(admission.mask_);
}
}
