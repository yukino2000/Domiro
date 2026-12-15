#pragma once

#include <cstdint>
#include <array>
#include <string_view>

namespace domiro {

enum class SpatialBlend : std::uint8_t { Mix, Add, Subtract, Multiply, Premultiplied };
enum class SpatialAlphaToCoverage : std::uint8_t { Off, Coverage, CoverageAndOne };
inline constexpr std::array<std::string_view,5> spatial_blend_names{
    "blend_mix", "blend_add", "blend_sub", "blend_mul", "blend_premul_alpha"
};

struct SpatialColorPolicy {
    SpatialBlend blend = SpatialBlend::Mix;
    // Bits match SPATIAL_COVERAGE's authenticated coverage field.
    enum : unsigned { Scissor = 1u, Hash = 2u, Edge = 4u };
    unsigned flags = 0;
    SpatialAlphaToCoverage samples = SpatialAlphaToCoverage::Off;

    bool cutout() const { return (flags & (Scissor | Hash)) != 0; }
    bool sample_coverage() const { return samples != SpatialAlphaToCoverage::Off; }
    bool nondefault() const { return blend != SpatialBlend::Mix || flags != 0 || sample_coverage(); }
    bool alpha_queue(bool uses_alpha) const {
        return blend != SpatialBlend::Mix || sample_coverage() || (uses_alpha && !cutout());
    }
};

} // namespace domiro
