#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace domiro::packed {
// Render vertices are already split at attribute seams. Preserve source precision
// for pose and affine evaluation; the rasterizer consumes the rounded result.
struct Vertex {
    std::array<double,3> position{}, normal{};
    std::array<double,2> uv{};
    std::array<float,2> uv2{};
};
struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<std::array<std::uint32_t,3>> triangles;
    std::array<std::vector<std::array<float,4>>,5> attributes;
    std::array<std::vector<std::array<std::uint16_t,4>>,2> skin;
    bool points = false;
};
} // namespace domiro::packed
