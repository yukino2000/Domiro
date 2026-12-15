#include "linux_window_backend.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>

int main() {
    namespace desktop = domiro::desktop;
    // Two source pixels per row with a padding word. Native-endian premultiplied ARGB32.
    const std::array<std::uint32_t, 6> pixels{0x00000000u, 0x80402010u, 0xdeadc0deu,
                                               0xffaabbccu, 0xffddeeffu, 0xdeadc0deu};
    const auto input = desktop::PixelFrame{{reinterpret_cast<const unsigned char*>(pixels.data()), sizeof(pixels)},
                                          2, 2, 12};
    auto* target = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    auto* cr = cairo_create(target);
    const desktop::Canvas canvas{cr, 4, 4, 1};
    const auto result = desktop::paint_argb32(canvas, input, {1, 1, 2, 2});
    auto invalid = input;
    invalid.stride = 7;
    const auto stride_result = desktop::paint_argb32(canvas, invalid, {0, 0, 2, 2});
    invalid = input;
    invalid.pixels = invalid.pixels.first(8);
    const auto size_result = desktop::paint_argb32(canvas, invalid, {0, 0, 2, 2});
    cairo_surface_flush(target);
    const auto* data = cairo_image_surface_get_data(target);
    const int stride = cairo_image_surface_get_stride(target);
    const auto at = [data, stride](int x, int y) {
        std::uint32_t value;
        std::memcpy(&value, data + y * stride + 4 * x, sizeof(value));
        return value;
    };
    const bool okay = result == CAIRO_STATUS_SUCCESS && stride_result == CAIRO_STATUS_INVALID_STRIDE &&
                      size_result == CAIRO_STATUS_INVALID_SIZE && at(0, 0) == 0 && at(1, 1) == pixels[0] &&
                      at(2, 1) == pixels[1] && at(1, 2) == pixels[3] && at(2, 2) == pixels[4] && at(3, 2) == 0;
    cairo_destroy(cr);
    cairo_surface_destroy(target);
    if (!okay) {
        std::cerr << "ARGB32 composition did not preserve alpha/stride or accepted invalid geometry\n";
        return 1;
    }
}
