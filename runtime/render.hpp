#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace domiro {

struct Vec3 {
    float x, y, z;
};
using Triangle = std::array<Vec3, 3>;

// Top-down, BGRA byte order with straight alpha. Desktop compositors that
// consume premultiplied alpha must convert on presentation, not on TGA export.
struct Pixel {
    std::uint8_t b, g, r, a;
};
static_assert(sizeof(Pixel) == 4);

inline Pixel premultiply(Pixel p) {
    if (p.a == 255) return p;
    if (p.a == 0) return {};
    const auto scale = [a = p.a](std::uint8_t c) { return static_cast<std::uint8_t>((c * a + 127) / 255); };
    return {scale(p.b), scale(p.g), scale(p.r), p.a};
}

inline constexpr int default_extent = 512;
inline constexpr int max_extent = 8192;
inline constexpr std::uint64_t max_pixels = 16'777'216;

struct Frame {
    int width, height;
    std::vector<Pixel> pixels;
};

std::vector<Triangle> read_triangles(const std::filesystem::path& path);
struct Camera;
Frame render(const std::vector<Triangle>& triangles, int width, int height);
Frame render(const std::vector<Triangle>& triangles, int width, int height, const Camera& camera);
void write_tga(const std::filesystem::path& path, const Frame& frame);

#ifdef DOMIRO_RENDER_WINDOW
void show_window(const Frame& frame);
#endif

} // namespace domiro
