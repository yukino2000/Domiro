// SPDX-License-Identifier: MIT
#pragma once
#include "panel.hpp"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>

namespace domiro::panel {

struct NodeAffine {
    double a = 1, b = 0, c = 0, d = 1, x = 0, y = 0;

    NodeAffine then_local(const NodeAffine& rhs) const noexcept {
        return {a * rhs.a + c * rhs.b, b * rhs.a + d * rhs.b,
                a * rhs.c + c * rhs.d, b * rhs.c + d * rhs.d,
                a * rhs.x + c * rhs.y + x, b * rhs.x + d * rhs.y + y};
    }

    static NodeAffine around(double cx, double cy, const PanelTransform& t) noexcept {
        constexpr auto rad = 3.14159265358979323846 / 180;
        const auto angle = std::remainder(t.rotation, 360) * rad;
        const auto cos = std::cos(angle), sin = std::sin(angle);
        const auto a = cos * t.scale_x, b = sin * t.scale_x;
        const auto c = -sin * t.scale_y, d = cos * t.scale_y;
        return {a, b, c, d, cx - a * cx - c * cy, cy - b * cx - d * cy};
    }

    RECT snapshot_bounds(const RECT& box) const {
        const auto x_at = [&](LONG px, LONG py) { return a * px + c * py + x; };
        const auto y_at = [&](LONG px, LONG py) { return b * px + d * py + y; };
        const auto xr = std::minmax({x_at(box.left, box.top), x_at(box.left, box.bottom),
                                     x_at(box.right, box.top), x_at(box.right, box.bottom)});
        const auto yr = std::minmax({y_at(box.left, box.top), y_at(box.left, box.bottom),
                                     y_at(box.right, box.top), y_at(box.right, box.bottom)});
        if (std::max({std::abs(xr.first), std::abs(xr.second), std::abs(yr.first), std::abs(yr.second)}) > 1e8)
            throw std::invalid_argument("node snapshot descendants exceed raster coordinates");
        return {static_cast<LONG>(std::floor(xr.first)) - 1, static_cast<LONG>(std::floor(yr.first)) - 1,
                static_cast<LONG>(std::ceil(xr.second)) + 1, static_cast<LONG>(std::ceil(yr.second)) + 1};
    }
};

inline bool node_off_axis(const PanelTransform& t) noexcept {
    return t.scale_x != 1 || t.scale_y != 1 || std::remainder(t.rotation, 360) != 0;
}

class NodePixels {
public:
    NodePixels(LONG width, LONG height) : width_(width), height_(height) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(nullptr);
        void* bits = nullptr;
        if (dc) bitmap_ = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap_) old_ = SelectObject(dc, bitmap_);
        if (!old_ || old_ == HGDI_ERROR) {
            release();
            throw std::runtime_error("cannot allocate node transform raster");
        }
        data = static_cast<std::uint32_t*>(bits);
    }
    ~NodePixels() { release(); }
    NodePixels(const NodePixels&) = delete;
    NodePixels& operator=(const NodePixels&) = delete;
    LONG width() const noexcept { return width_; }
    LONG height() const noexcept { return height_; }

    void premultiply(const NodePixels& white) noexcept {
        const auto count = static_cast<std::size_t>(width_) * height_;
        for (std::size_t i = 0; i < count; ++i) {
            const auto black = data[i], lit = white.data[i];
            const auto r = (black >> 16) & 255, g = (black >> 8) & 255, b = black & 255;
            const auto invisible = std::clamp(std::min({static_cast<int>((lit >> 16) & 255) - static_cast<int>(r),
                static_cast<int>((lit >> 8) & 255) - static_cast<int>(g),
                static_cast<int>(lit & 255) - static_cast<int>(b)}), 0, 255);
            // Use maximum per-channel coverage for subpixel native glyphs.
            const auto alpha = std::max({r, g, b, 255u - static_cast<unsigned>(invisible)});
            data[i] = (black & 0x00ffffffu) | (alpha << 24);
        }
    }

    static void draw(NodePixels& tile, HDC dc, POINT origin, const RECT& clip, const RECT& source,
                     const NodeAffine& transform, const NodePixels& image) {
        const auto det = transform.a * transform.d - transform.b * transform.c;
        if (!std::isfinite(det) || std::abs(det) < 1e-15) return;
        const auto a = transform.d / det, b = -transform.b / det;
        const auto c = -transform.c / det, d = transform.a / det;
        const double left = source.left - 0.5, top = source.top - 0.5;
        const double right = source.right + 0.5, bottom = source.bottom + 0.5;
        const auto project_x = [&](double x, double y) { return transform.a * x + transform.c * y + transform.x; };
        const auto project_y = [&](double x, double y) { return transform.b * x + transform.d * y + transform.y; };
        const auto xr = std::minmax({project_x(left, top), project_x(right, top), project_x(left, bottom), project_x(right, bottom)});
        const auto yr = std::minmax({project_y(left, top), project_y(right, top), project_y(left, bottom), project_y(right, bottom)});
        auto edge = [](double value, LONG from, LONG to) { return static_cast<LONG>(std::clamp(value, double(from), double(to))); };
        const RECT bounds{edge(std::floor(xr.first), clip.left, clip.right), edge(std::floor(yr.first), clip.top, clip.bottom),
                          edge(std::ceil(xr.second), clip.left, clip.right), edge(std::ceil(yr.second), clip.top, clip.bottom)};
        for (LONG y = bounds.top; y < bounds.bottom; y += tile.height()) {
            for (LONG x = bounds.left; x < bounds.right; x += tile.width()) {
                const auto w = std::min(tile.width(), bounds.right - x), h = std::min(tile.height(), bounds.bottom - y);
                GdiFlush(); // The previous AlphaBlend may still reference this DIB.
                for (LONG row = 0; row < h; ++row) {
                    const double py = y + row + 0.5 - transform.y, px = x + 0.5 - transform.x;
                    double u = a * px + c * py - source.left - 0.5;
                    double v = b * px + d * py - source.top - 0.5;
                    auto pixels = tile.data + static_cast<std::size_t>(row) * tile.width();
                    for (LONG j = 0; j < w; ++j, u += a, v += b) pixels[j] = image.sample(u, v);
                }
                if (!AlphaBlend(dc, x - origin.x, y - origin.y, w, h, tile.dc, 0, 0, w, h,
                                BLENDFUNCTION{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA}))
                    throw std::runtime_error("cannot composite native node transform");
            }
        }
    }

    HDC dc = nullptr;
    std::uint32_t* data = nullptr;

private:
    std::uint32_t sample(double x, double y) const noexcept {
        if (x <= -1 || y <= -1 || x >= width_ || y >= height_) return 0;
        const auto ix = static_cast<LONG>(std::floor(x)), iy = static_cast<LONG>(std::floor(y));
        const auto fx = static_cast<unsigned>((x - ix) * 256), fy = static_cast<unsigned>((y - iy) * 256);
        auto pixel = [&](LONG col, LONG row) { return col < 0 || row < 0 || col >= width_ || row >= height_
            ? 0u : data[static_cast<std::size_t>(row) * width_ + col]; };
        const auto a = pixel(ix, iy), b = pixel(ix + 1, iy), c = pixel(ix, iy + 1), d = pixel(ix + 1, iy + 1);
        std::uint32_t result = 0;
        for (unsigned k = 0; k < 32; k += 8) {
            const auto t = ((a >> k) & 255) * (256 - fx) + ((b >> k) & 255) * fx;
            const auto u = ((c >> k) & 255) * (256 - fx) + ((d >> k) & 255) * fx;
            result |= ((t * (256 - fy) + u * fy + 32768) >> 16) << k;
        }
        return result;
    }

    void release() noexcept {
        if (old_ && old_ != HGDI_ERROR) SelectObject(dc, old_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc) DeleteDC(dc);
    }
    LONG width_, height_;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ old_ = nullptr;
};

} // namespace domiro::panel
