// SPDX-License-Identifier: MIT
#pragma once

#include "overlay_admission.hpp"
#include <windows.h>
#include <cstring>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace domiro::player {

inline RECT layer_rect(overlay_detail::PixelBox b) {
    return b.empty() ? RECT{} : RECT{b.left, b.top, b.right + 1, b.bottom + 1};
}

inline RECT layer_union(RECT a, RECT b) {
    RECT out{};
    UnionRect(&out, &a, &b);
    return out;
}

inline void include_layer_pixel(RECT& b, LONG x, LONG y) {
    b.left = (std::min)(b.left, x);
    b.top = (std::min)(b.top, y);
    b.right = (std::max)(b.right, x + 1);
    b.bottom = y + 1; // callers visit in row order
}

// Inspect actual output alpha, not geometry bounds (which may miss filtered
// edges, GPU material coverage, and other effects). RGB at alpha zero is ignored.
inline RECT scene_alpha_bounds(const Frame& scene) {
    RECT out{scene.width, scene.height, 0, 0};
#if defined(_M_X64) || defined(__x86_64__)
    // Every byte of alpha counts, including 1..127. Skip 16 transparent
    // pixels per iteration without assuming that the RGB bytes are zero.
    const auto clear16=[](const Pixel* p) {
        const auto* v=reinterpret_cast<const __m128i*>(p);
        const auto a=_mm_or_si128(_mm_loadu_si128(v),_mm_loadu_si128(v+1));
        const auto b=_mm_or_si128(_mm_loadu_si128(v+2),_mm_loadu_si128(v+3));
        const auto same=_mm_cmpeq_epi8(_mm_or_si128(a,b),_mm_setzero_si128());
        return (_mm_movemask_epi8(same)&0x8888)==0x8888;
    };
#endif
    for (LONG y = 0; y < scene.height; ++y) {
        const auto* row = scene.pixels.data() + static_cast<std::size_t>(y) * scene.width;
        LONG left = 0;
#if defined(_M_X64) || defined(__x86_64__)
        while (scene.width-left>=16 && clear16(row+left)) left+=16;
#endif
        while (left < scene.width && !row[left].a) ++left;
        if (left == scene.width) continue;
        out.left = (std::min)(out.left, left);
        out.top = (std::min)(out.top, y);
        out.bottom = y + 1;
        // Pixels left of the existing right extent cannot extend it.
        LONG right = scene.width;
#if defined(_M_X64) || defined(__x86_64__)
        while (right-out.right>=16 && clear16(row+right-16)) right-=16;
#endif
        while (right > out.right && !row[right - 1].a) --right;
        out.right = (std::max)(out.right, right);
    }
    return IsRectEmpty(&out) ? RECT{} : out;
}

inline bool reset_layer_extent(Frame& layer, const Frame& matching) {
    if (layer.width == matching.width && layer.height == matching.height) return false;
    layer = {matching.width, matching.height, std::vector<Pixel>(matching.pixels.size())};
    return true;
}

// Each original pixel is drawn in exactly one native layer. Retain input
// pixels for hit testing and erase last frame's admitted pixels on motion.
inline RECT partition_layer(Frame& scene, Frame& input, RECT& inputBounds,
                            const std::vector<std::uint8_t>& mask, RECT maskBounds) {
    if (reset_layer_extent(input, scene)) inputBounds = {};
    const RECT area = layer_union(inputBounds, maskBounds);
    RECT changed{area.right, area.bottom, area.left, area.top};
    RECT next{area.right, area.bottom, area.left, area.top};
    for (LONG y = area.top; y < area.bottom; ++y) {
        auto i = static_cast<std::size_t>(y) * scene.width + area.left;
        for (LONG x = area.left; x < area.right; ++x, ++i) {
            Pixel incoming{};
            if (!mask.empty() && mask[i]) {
                incoming = scene.pixels[i];
                scene.pixels[i] = {};
                include_layer_pixel(next, x, y);
            }
            if (std::memcmp(&input.pixels[i], &incoming, sizeof(Pixel)) != 0) {
                input.pixels[i] = incoming;
                include_layer_pixel(changed, x, y);
            }
        }
    }
    inputBounds = IsRectEmpty(&next) ? RECT{} : next;
    return IsRectEmpty(&changed) ? RECT{} : changed;
}

inline Pixel blend_embedded_pixel(std::uint32_t s, Pixel old) {
    const unsigned a = s >> 24;
    if (!a) return old;
    if (a == 255) return {static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(s >> 8),
                          static_cast<std::uint8_t>(s >> 16), 255};
    // Keep the existing straight-alpha round trip: the retained input frame
    // has straight alpha, while the native child snapshot is premultiplied.
    const unsigned alpha = a + (old.a * (255 - a) + 127) / 255;
    const auto blend = [&](unsigned src, unsigned dst) {
        const auto v = src * 255 + (dst * old.a * (255 - a) + 127) / 255;
        return static_cast<std::uint8_t>((std::min)(255u, (v + alpha / 2) / alpha));
    };
    return {blend(s & 255, old.b), blend((s >> 8) & 255, old.g), blend((s >> 16) & 255, old.r),
            static_cast<std::uint8_t>(alpha)};
}

struct RetainedEmbeddedLayer {
    Frame image{};
    RECT bounds{};
    std::vector<std::uint32_t> snapshot;
    bool opaque = false;

    // The UI owns the borrowed snapshot; retain only the clipped child pixels.
    // Returning the union of old and new ensures a hide or move erases the old location.
    RECT capture(const std::uint32_t* pixels, RECT source, int stride) {
        const auto old = bounds;
        const RECT extent{0, 0, image.width, image.height};
        bounds = {};
        opaque = false;
        if (!pixels || !IntersectRect(&bounds, &source, &extent)) {
            snapshot.clear();
            return old;
        }
        const auto width = bounds.right - bounds.left;
        snapshot.resize(static_cast<std::size_t>(bounds.bottom - bounds.top) * width);
        opaque = true;
        for (auto y = bounds.top; y < bounds.bottom; ++y) {
            const auto* src = pixels + static_cast<std::size_t>(y - source.top) * stride + (bounds.left - source.left);
            auto* dst = snapshot.data() + static_cast<std::size_t>(y - bounds.top) * width;
            std::copy_n(src, width, dst);
            if (opaque) opaque = std::all_of(src, src + width, [](auto p) { return p >> 24 == 255; });
        }
        return layer_union(old, bounds);
    }

    bool covers(RECT area) const {
        return opaque && bounds.left <= area.left && bounds.top <= area.top &&
            bounds.right >= area.right && bounds.bottom >= area.bottom;
    }

    void compose(const Frame& base, RECT area) {
        const RECT extent{0, 0, image.width, image.height};
        if (!IntersectRect(&area, &area, &extent)) return;
        RECT overlap{};
        IntersectRect(&overlap, &area, &bounds);
        for (auto y = area.top; y < area.bottom; ++y) {
            const auto offset = static_cast<std::size_t>(y) * image.width;
            auto* dst = image.pixels.data() + offset;
            const auto* src = base.pixels.data() + offset;
            if (y < overlap.top || y >= overlap.bottom) {
                std::copy_n(src + area.left, area.right - area.left, dst + area.left);
                continue;
            }
            std::copy_n(src + area.left, overlap.left - area.left, dst + area.left);
            const auto* panel = snapshot.data() + static_cast<std::size_t>(y - bounds.top) *
                (bounds.right - bounds.left) + (overlap.left - bounds.left);
            for (auto x = overlap.left; x < overlap.right; ++x, ++panel)
                dst[x] = blend_embedded_pixel(*panel, src[x]);
            std::copy_n(src + overlap.right, area.right - overlap.right, dst + overlap.right);
        }
    }
};

} // namespace domiro::player
