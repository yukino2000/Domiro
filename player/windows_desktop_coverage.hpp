// SPDX-License-Identifier: MIT
#pragma once

#include "gpu.hpp"
#include "overlay_admission.hpp"
#include "overlay_layers_win.hpp"
#include "scene.hpp"

namespace domiro::player {

inline RenderRect desktop_rect(RECT r) noexcept {
    return {static_cast<int>(r.left), static_cast<int>(r.top), static_cast<int>(r.right - r.left), static_cast<int>(r.bottom - r.top)};
}

inline RECT desktop_rect(RenderRect r) noexcept {
    return {r.x, r.y, r.x + r.width, r.y + r.height};
}

inline const Triangle& desktop_positions(const Triangle& triangle) noexcept { return triangle; }

inline Triangle desktop_positions(const SceneTriangle& triangle) noexcept {
    return {triangle.vertices[0].position, triangle.vertices[1].position, triangle.vertices[2].position};
}

inline void include_projected_pixel(RECT& bounds, ClipPoint p, int width, int height) {
    const auto x = overlay_detail::pixel_x(std::clamp(p.x / p.w, -1., 1.), width);
    const auto y = overlay_detail::pixel_y(std::clamp(p.y / p.w, -1., 1.), height);
    // Includes AA jitter and the resolve's local reconstruction footprint.
    constexpr LONG margin = 4;
    bounds.left = (std::min)(bounds.left, (std::max)(0L, static_cast<LONG>(std::floor(x)) - margin));
    bounds.top = (std::min)(bounds.top, (std::max)(0L, static_cast<LONG>(std::floor(y)) - margin));
    bounds.right = (std::max)(bounds.right, (std::min)(static_cast<LONG>(width), static_cast<LONG>(std::ceil(x)) + margin));
    bounds.bottom = (std::max)(bounds.bottom, (std::min)(static_cast<LONG>(height), static_cast<LONG>(std::ceil(y)) + margin));
}

template<class T>
RECT projected_scene_roi(const std::vector<T>& geometry, const Camera& camera, int width, int height) {
    const CameraView view(camera, {width, height});
    RECT result{width, height, 0, 0};
    for (const auto& triangle : geometry) {
        overlay_detail::Polygon polygon;
        const auto count = overlay_detail::clip(desktop_positions(triangle), view, polygon);
        for (std::size_t i = 0; i < count; ++i)
            if (polygon[i].w > 0) include_projected_pixel(result, polygon[i], width, height);
    }
    return IsRectEmpty(&result) ? RECT{} : result;
}

inline RECT projected_rich_scene_roi(const std::vector<SceneTriangle>& geometry,
    const std::vector<SceneMaterial>& materials, const Camera& camera, int width, int height) {
    auto bounds = projected_scene_roi(geometry, camera, width, height);
    if (std::none_of(materials.begin(), materials.end(), [](const auto& material) { return material.toon_outline.has_value(); }))
        return bounds;
    // The inverted hull moves geometry in world space. Every grow vector
    // has length <= thickness, including fallback or flipped face normals;
    // project a conservative world box rather than assuming a pixel halo.
    const float inf = std::numeric_limits<float>::infinity();
    Vec3 low{inf, inf, inf}, high{-inf, -inf, -inf};
    for (const auto& t : geometry) {
        const auto& outline = materials.at(t.material).toon_outline;
        if (!outline) continue;
        const auto grow = outline->thickness;
        for (const auto& v : t.vertices) {
            const auto p = v.position;
            low = {(std::min)(low.x, p.x - grow), (std::min)(low.y, p.y - grow), (std::min)(low.z, p.z - grow)};
            high = {(std::max)(high.x, p.x + grow), (std::max)(high.y, p.y + grow), (std::max)(high.z, p.z + grow)};
        }
    }
    if (low.x > high.x) return bounds;
    const CameraView view(camera, {width, height});
    RECT hull{width, height, 0, 0};
    for (const auto x : {low.x, high.x}) for (const auto y : {low.y, high.y}) for (const auto z : {low.z, high.z}) {
        const auto p = view.clip({x, y, z});
        // Positive-W rational projection has extrema at box corners.
        // A box crossing the eye plane cannot be cropped by that rule.
        if (!(p.w > 0)) return {0, 0, width, height};
        include_projected_pixel(hull, p, width, height);
    }
    return layer_union(bounds, hull);
}

inline RECT auto_frame_roi(int width, int height) noexcept {
    // The legacy flat fit occupies at most [-0.9,0.9] clip on either axis.
    // The same margin as explicit projection covers AA and raster precision.
    const LONG left = (std::max)(0L, width / 20L - 4);
    const LONG top = (std::max)(0L, height / 20L - 4);
    return {left, top, width - left, height - top};
}

} // namespace domiro::player
