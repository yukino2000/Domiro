#include "render.hpp"
#include "camera.hpp"
#include "packed_geometry.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace domiro {
namespace {

constexpr std::size_t max_triangles = 1'000'000;
constexpr int max_line_bytes = 512;
constexpr std::int64_t subpixel = 256;

[[noreturn]] void invalid_line(std::size_t number, const char* reason) {
    throw std::runtime_error("input line " + std::to_string(number) + ": " + reason);
}

bool read_line(std::ifstream& file, char (&buffer)[max_line_bytes + 2], std::size_t number,
               std::string_view& text) {
    if (!file.getline(buffer, sizeof(buffer))) {
        if (file.bad()) invalid_line(number, "failed to read input");
        if (file.eof() && file.gcount() == 0) return false;
        invalid_line(number, "line exceeds 512 bytes");
    }
    const auto size = static_cast<std::size_t>(file.gcount()) - (file.eof() ? 0 : 1);
    text = {buffer, size};
    if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
    if (text.size() > max_line_bytes) invalid_line(number, "line exceeds 512 bytes");
    return true;
}

float read_coordinate(std::string_view& text, std::size_t number) {
    const auto begin = text.find_first_not_of(" \t");
    if (begin == text.npos) invalid_line(number, "expected nine coordinates");
    text.remove_prefix(begin);
    const auto token = text.substr(0, text.find_first_of(" \t"));
    text.remove_prefix(token.size());
    auto first = token.data();
    const auto last = first + token.size();
    // Floating from_chars accepts a leading minus but not a leading plus.
    if (*first == '+') {
        ++first;
        if (first == last || *first == '-') invalid_line(number, "invalid coordinate");
    }
    float value = 0;
    const auto result = std::from_chars(first, last, value, std::chars_format::general);
    if (result.ec != std::errc{} || result.ptr != last || !std::isfinite(value)) {
        invalid_line(number, "coordinate must be a finite decimal float in range");
    }
    return value;
}

struct ScreenVertex {
    std::int64_t x, y;
    double z;
};

// Integer subpixels make the shared-edge decision exact and winding-independent.
struct Edge {
    std::int64_t x, y, dx, dy;
    bool inclusive;

    Edge(ScreenVertex a, ScreenVertex b)
        : x(a.x), y(a.y), dx(b.x - a.x), dy(b.y - a.y),
          inclusive(dy < 0 || (dy == 0 && dx > 0)) {}

    std::int64_t at(std::int64_t px, std::int64_t py) const {
        return dx * (py - y) - dy * (px - x);
    }
    bool covers(std::int64_t value) const {
        return value > 0 || (value == 0 && inclusive);
    }
};

Pixel shade(const Triangle& triangle, Vec3 to_camera = {0, 0, 1}) {
    const auto& [a, b, c] = triangle;
    const double ux = double(b.x) - a.x, uy = double(b.y) - a.y, uz = double(b.z) - a.z;
    const double vx = double(c.x) - a.x, vy = double(c.y) - a.y, vz = double(c.z) - a.z;
    const double nx = uy * vz - uz * vy;
    const double ny = uz * vx - ux * vz;
    const double nz = ux * vy - uy * vx;
    const double length = std::hypot(nx, ny, nz);
    const double facing = nx * to_camera.x + ny * to_camera.y + nz * to_camera.z;
    if (length == 0 || facing == 0) return {};
    const double ndotl = ((nx * -0.4 + ny * 0.3 + nz * 0.8660254037844386) / length) *
                         (facing < 0 ? -1.0 : 1.0);
    if (ndotl >= 0.70) return {240, 192, 100, 255};
    if (ndotl >= 0.35) return {179, 125, 63, 255};
    return {111, 70, 37, 255};
}

void rasterize(Pixel color, ScreenVertex a, ScreenVertex b, ScreenVertex c,
               Frame& frame, std::vector<double>& depth) {
    if (color.a == 0) return;
    auto area = Edge(a, b).at(c.x, c.y);
    if (area == 0) return;
    if (area < 0) {
        std::swap(b, c);
        area = -area;
    }
    const Edge e0(b, c), e1(c, a), e2(a, b);
    const auto x0 = std::max<std::int64_t>(0, std::min({a.x, b.x, c.x}) / subpixel);
    const auto y0 = std::max<std::int64_t>(0, std::min({a.y, b.y, c.y}) / subpixel);
    const auto x1 = std::min<std::int64_t>(frame.width - 1, std::max({a.x, b.x, c.x}) / subpixel);
    const auto y1 = std::min<std::int64_t>(frame.height - 1, std::max({a.y, b.y, c.y}) / subpixel);
    const auto px0 = x0 * subpixel + subpixel / 2;
    const double inv_area = 1.0 / static_cast<double>(area);
    const double dz1 = (b.z - a.z) * inv_area, dz2 = (c.z - a.z) * inv_area;
    for (auto y = y0; y <= y1; ++y) {
        const auto py = y * subpixel + subpixel / 2;
        auto w0 = e0.at(px0, py), w1 = e1.at(px0, py), w2 = e2.at(px0, py);
        auto index = static_cast<std::size_t>(y * frame.width + x0);
        for (auto x = x0; x <= x1; ++x, ++index) {
            if (e0.covers(w0) && e1.covers(w1) && e2.covers(w2)) {
                const double z = a.z + static_cast<double>(w1) * dz1 + static_cast<double>(w2) * dz2;
                if (z > depth[index]) {
                    depth[index] = z;
                    frame.pixels[index] = color;
                }
            }
            w0 -= e0.dy * subpixel;
            w1 -= e1.dy * subpixel;
            w2 -= e2.dy * subpixel;
        }
    }
}

double plane_distance(ClipPoint p, int plane) {
    switch (plane) {
    case 0: return p.w + p.x;
    case 1: return p.w - p.x;
    case 2: return p.w + p.y;
    case 3: return p.w - p.y;
    case 4: return p.w + p.z;
    default: return p.w - p.z;
    }
}

ClipPoint intersection(ClipPoint a, ClipPoint b, double da, double db) {
    const double t = da / (da - db);
    return {a.x + (b.x-a.x)*t, a.y + (b.y-a.y)*t,
            a.z + (b.z-a.z)*t, a.w + (b.w-a.w)*t};
}

void rasterize_camera(const Triangle& triangle, const CameraView& view,
                      Frame& frame, std::vector<double>& depth) {
    std::array<ClipPoint, 10> polygon{}, clipped{};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto p = view.clip(triangle[i]);
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(p.w)) {
            throw std::invalid_argument("non-finite camera clip coordinate");
        }
        polygon[i] = p;
    }
    std::size_t size = 3;
    for (int plane = 0; plane < 6; ++plane) {
        std::size_t output = 0;
        auto prev = polygon[size - 1];
        double dp = plane_distance(prev, plane);
        for (std::size_t i = 0; i < size; ++i) {
            const auto cur = polygon[i];
            const double dc = plane_distance(cur, plane);
            if ((dp > 0 && dc < 0) || (dp < 0 && dc > 0)) clipped[output++] = intersection(prev, cur, dp, dc);
            if (dc >= 0) clipped[output++] = cur;
            prev = cur;
            dp = dc;
        }
        if (output < 3) return;
        std::copy_n(clipped.begin(), output, polygon.begin());
        size = output;
    }
    const Pixel color = shade(triangle, view.to_camera(triangle[0]));
    const auto screen = [&](ClipPoint p) -> ScreenVertex {
        const double x = std::clamp(p.x / p.w, -1.0, 1.0);
        const double y = std::clamp(p.y / p.w, -1.0, 1.0);
        return {std::llround((x + 1) * frame.width * 0.5 * subpixel),
                std::llround((1 - y) * frame.height * 0.5 * subpixel), p.z / p.w};
    };
    if (std::any_of(polygon.begin(), polygon.begin() + size, [](ClipPoint p) { return !(p.w > 0); })) return;
    const auto first = screen(polygon[0]);
    auto prev = screen(polygon[1]);
    for (std::size_t i = 2; i < size; ++i) {
        const auto next = screen(polygon[i]);
        rasterize(color, first, prev, next, frame, depth);
        prev = next;
    }
}

} // namespace

std::vector<Triangle> read_triangles(const std::filesystem::path& path) {
    if(auto shared=packed::load(path)) return packed::expand(*shared);
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open triangle input");
    char buffer[max_line_bytes + 2];
    std::string_view text;
    if (!read_line(file, buffer, 1, text) || text != "DOMIRO_TRIANGLES 1") {
        invalid_line(1, "expected DOMIRO_TRIANGLES 1");
    }
    std::vector<Triangle> triangles;
    for (std::size_t number = 2; read_line(file, buffer, number, text); ++number) {
        if (triangles.size() == max_triangles) invalid_line(number, "triangle limit exceeded");
        Triangle triangle;
        for (auto& v : triangle) {
            v.x = read_coordinate(text, number);
            v.y = read_coordinate(text, number);
            v.z = read_coordinate(text, number);
        }
        if (text.find_first_not_of(" \t") != text.npos) invalid_line(number, "unexpected trailing data");
        triangles.push_back(triangle);
    }
    return triangles;
}

Frame render(const std::vector<Triangle>& triangles, int width, int height) {
    if (width < 1 || height < 1 || width > max_extent || height > max_extent ||
        static_cast<std::uint64_t>(width) * height > max_pixels) {
        throw std::runtime_error("invalid frame size");
    }
    const auto size = static_cast<std::size_t>(width) * height;
    Frame frame{width, height, std::vector<Pixel>(size)};
    if (triangles.empty()) return frame;

    double min_x = std::numeric_limits<double>::infinity(), min_y = min_x;
    double max_x = -min_x, max_y = -min_y;
    for (const auto& triangle : triangles) {
        for (const auto& v : triangle) {
            min_x = std::min(min_x, double(v.x));
            min_y = std::min(min_y, double(v.y));
            max_x = std::max(max_x, double(v.x));
            max_y = std::max(max_y, double(v.y));
        }
    }
    if (min_x == max_x || min_y == max_y) return frame;
    const double mid_x = (min_x + max_x) * 0.5, mid_y = (min_y + max_y) * 0.5;
    const double scale = 0.9 / std::max((max_x - min_x) / width, (max_y - min_y) / height);
    const auto project = [&](Vec3 v) -> ScreenVertex {
        return {std::llround((width * 0.5 + (v.x - mid_x) * scale) * subpixel),
                std::llround((height * 0.5 - (v.y - mid_y) * scale) * subpixel), v.z};
    };
    std::vector<double> depth(size, -std::numeric_limits<double>::infinity());
    for (const auto& t : triangles) rasterize(shade(t), project(t[0]), project(t[1]), project(t[2]), frame, depth);
    return frame;
}

Frame render(const std::vector<Triangle>& triangles, int width, int height, const Camera& camera) {
    if (width < 1 || height < 1 || width > max_extent || height > max_extent ||
        static_cast<std::uint64_t>(width) * height > max_pixels) {
        throw std::runtime_error("invalid frame size");
    }
    const CameraView view(camera, {width, height});
    const auto size = static_cast<std::size_t>(width) * height;
    Frame frame{width, height, std::vector<Pixel>(size)};
    if (triangles.empty()) return frame;
    std::vector<double> depth(size, -std::numeric_limits<double>::infinity());
    for (const auto& triangle : triangles) rasterize_camera(triangle, view, frame, depth);
    return frame;
}

void write_tga(const std::filesystem::path& path, const Frame& frame) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) throw std::runtime_error("cannot open TGA output");
    const auto low = [](int n) { return static_cast<unsigned char>(n & 0xff); };
    const std::array<unsigned char, 18> header{
        0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        low(frame.width), low(frame.width >> 8), low(frame.height), low(frame.height >> 8),
        32, 0x28, // Eight attribute bits (alpha), top-left origin.
    };
    file.write(reinterpret_cast<const char*>(header.data()), header.size());
    file.write(reinterpret_cast<const char*>(frame.pixels.data()),
               static_cast<std::streamsize>(frame.pixels.size() * sizeof(Pixel)));
    file.close();
    if (!file) throw std::runtime_error("failed to write TGA output");
}

} // namespace domiro
