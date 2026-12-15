// SPDX-License-Identifier: MIT
#pragma once

#include "panel.hpp"

#include <windows.h>
#include <algorithm>
#include <cmath>

namespace domiro::panel {

inline COLORREF gdi_color(std::uint32_t rgb) noexcept {
    return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
}

inline std::uint32_t packed_rgb(COLORREF color) noexcept {
    return (static_cast<std::uint32_t>(GetRValue(color)) << 16) |
           (static_cast<std::uint32_t>(GetGValue(color)) << 8) | GetBValue(color);
}

inline std::uint32_t blend_rgb(std::uint32_t under, std::uint32_t over, float alpha) noexcept {
    if (alpha >= 1) return over;
    if (alpha <= 0) return under;
    const auto a = static_cast<unsigned>(alpha * 256 + 0.5f);
    const auto rb = ((under & 0xff00ff) * (256 - a) + (over & 0xff00ff) * a + 0x800080) >> 8;
    const auto g = ((under & 0x00ff00) * (256 - a) + (over & 0x00ff00) * a + 0x008000) >> 8;
    return (rb & 0xff00ff) | (g & 0x00ff00);
}

// Distances and coverage are in physical pixels. Radius is clamped once to fit
// the box. A one-pixel coverage ramp antialiases its outline and the inner stroke.
struct SurfaceGeometry {
    float x, y, half_width, half_height, radius;

    SurfaceGeometry(RECT bounds, float corner) noexcept
        : x((static_cast<float>(bounds.left) + static_cast<float>(bounds.right)) / 2),
          y((static_cast<float>(bounds.top) + static_cast<float>(bounds.bottom)) / 2),
          half_width(static_cast<float>(bounds.right - bounds.left) / 2),
          half_height(static_cast<float>(bounds.bottom - bounds.top) / 2),
          radius(std::min({corner, half_width, half_height})) {}

    float distance(float px, float py) const noexcept {
        const float dx = std::abs(px - x) - half_width + radius;
        const float dy = std::abs(py - y) - half_height + radius;
        if (dx <= 0 || dy <= 0) return std::max(dx, dy) - radius;
        return std::sqrt(dx * dx + dy * dy) - radius;
    }

    RECT extent(float blur = 0) const noexcept {
        return {static_cast<LONG>(std::floor(x - half_width - blur)),
                static_cast<LONG>(std::floor(y - half_height - blur)),
                static_cast<LONG>(std::ceil(x + half_width + blur)),
                static_cast<LONG>(std::ceil(y + half_height + blur))};
    }
};

// Coordinates are absolute in the panel, also for child controls which repaint
// the background into their own HDC. Each tile uses at most 64 KiB of scratch.
struct SurfaceTile {
    static constexpr LONG width = 256, height = 64;
    RECT bounds;
    std::uint32_t* pixels;

    LONG pitch() const noexcept { return bounds.right - bounds.left; }

    void apply(const SurfaceGeometry& shape, std::optional<std::uint32_t> fill,
               std::optional<std::uint32_t> border, float stroke, float blur = 0,
               float opacity = 1, const RECT* clip = nullptr) const noexcept {
        const auto extent = shape.extent(blur);
        RECT area{};
        if (!IntersectRect(&area, &bounds, &extent) || (!fill && (!border || stroke <= 0)) || opacity <= 0)
            return;
        if (clip && !IntersectRect(&area, &area, clip)) return;
        const auto width_px = area.right - area.left;
        // Opaque, square fills (including the panel background) are the common case.
        const bool flat = shape.radius == 0 && fill && (!border || stroke <= 0) && blur == 0 && opacity == 1 &&
            static_cast<float>(extent.left) == shape.x - shape.half_width &&
            static_cast<float>(extent.top) == shape.y - shape.half_height;
        const bool ring = border && stroke > 0;
        for (LONG y = area.top; y < area.bottom; ++y) {
            auto row = pixels + (y - bounds.top) * pitch() + (area.left - bounds.left);
            if (flat) { std::fill_n(row, width_px, *fill); continue; }
            const float py = static_cast<float>(y) + 0.5f;
            for (LONG x = area.left; x < area.right; ++x, ++row) {
                const float d = shape.distance(static_cast<float>(x) + 0.5f, py);
                if (blur > 0) {
                    // Smooth finite-support falloff. It reaches zero at the authored
                    // blur distance, without repeated translucent outline strokes.
                    const float t = std::clamp((blur - d) / (2 * blur), 0.0f, 1.0f);
                    *row = blend_rgb(*row, *fill, opacity * t * t * (3 - 2 * t));
                    continue;
                }
                const float outer = std::clamp(0.5f - d, 0.0f, 1.0f);
                if (outer == 0) continue;
                if (!ring) { *row = blend_rgb(*row, *fill, opacity * outer); continue; }
                const float inner = std::clamp(0.5f - d - stroke, 0.0f, 1.0f);
                if (fill) {
                    // Mix the two material colors before compositing so coverage of
                    // the border and fill does not lighten the outer edge.
                    const auto color = blend_rgb(*border, *fill, inner / outer);
                    *row = blend_rgb(*row, color, outer);
                } else {
                    *row = blend_rgb(*row, *border, outer - inner);
                }
            }
        }
    }

    void paint(const SurfaceStyle& style, RECT box, float scale, bool focus,
               std::optional<std::uint32_t> fill, const RECT* clip = nullptr) const noexcept {
        SurfaceGeometry shape(box, style.radius * scale);
        if (style.shadow && (style.shadow->rgba & 255)) {
            auto shadow_shape = shape;
            shadow_shape.x += style.shadow->offset_x * scale;
            shadow_shape.y += style.shadow->offset_y * scale;
            apply(shadow_shape, style.shadow->rgba >> 8, std::nullopt, 0, style.shadow->blur * scale,
                  static_cast<float>(style.shadow->rgba & 255) / 255, clip);
        }
        const bool focus_ring = focus && style.focus_border.has_value();
        const float border = focus_ring && style.border_width == 0 ? 1 : style.border_width;
        apply(shape, fill, focus_ring ? style.focus_border : style.border, border * scale, 0, 1, clip);
    }
};

} // namespace domiro::panel
