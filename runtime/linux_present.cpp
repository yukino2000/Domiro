#include "render.hpp"
#include "linux_window_backend.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>

namespace domiro {
namespace {

std::string_view environment(const char* key) {
    const char* value = std::getenv(key);
    return value ? value : "";
}

desktop::Backend select_backend() {
    using enum desktop::Backend;
    const auto requested = environment("DOMIRO_DESKTOP_BACKEND");
    if (requested == "x11") return X11;
    if (requested == "wayland") return Wayland;
    if (!requested.empty()) throw std::runtime_error("DOMIRO_DESKTOP_BACKEND must be x11 or wayland");
#if defined(DOMIRO_RENDER_X11) && defined(DOMIRO_RENDER_WAYLAND)
    const auto session = environment("XDG_SESSION_TYPE");
    if (session == "wayland" || session == "x11") return session == "wayland" ? Wayland : X11;
    if (!environment("WAYLAND_DISPLAY").empty() || !environment("WAYLAND_SOCKET").empty() ||
        environment("DISPLAY").empty()) return Wayland;
    return X11;
#elif defined(DOMIRO_RENDER_WAYLAND)
    return Wayland;
#else
    return X11;
#endif
}

} // namespace

void show_window(const Frame& frame) {
    if constexpr (std::endian::native != std::endian::little) {
        throw std::runtime_error("Cairo window presentation requires a little-endian target");
    }
    const auto backend = select_backend();
    const std::string prefix = "Linux " + std::string(desktop::name(backend)) + " preview: ";
    std::string error;
    const auto display = desktop::Desktop::connect(backend, error);
    if (!display) throw std::runtime_error(prefix + error);
    desktop::Config config;
    config.title = "Domiro Render Preview";
    config.width = frame.width;
    config.height = frame.height;
    std::vector<Pixel> premultiplied;
    const auto* pixels = &frame.pixels;
    if (std::any_of(pixels->begin(), pixels->end(), [](Pixel p) {
            return p.a < 255 && (p.b || p.g || p.r);
        })) {
        premultiplied.resize(pixels->size());
        std::transform(pixels->begin(), pixels->end(), premultiplied.begin(), premultiply);
        pixels = &premultiplied;
    }
    const desktop::PixelFrame source{{reinterpret_cast<const unsigned char*>(pixels->data()),
                                     pixels->size() * sizeof(Pixel)},
                                    frame.width, frame.height, frame.width * 4};
    auto paint_status = CAIRO_STATUS_SUCCESS;
    const auto surface = display->create(config, [&](const desktop::Canvas& canvas) {
        const double scale = std::min(double(canvas.width) / frame.width, double(canvas.height) / frame.height);
        const int w = std::max(1, static_cast<int>(frame.width * scale));
        const int h = std::max(1, static_cast<int>(frame.height * scale));
        if (paint_status == CAIRO_STATUS_SUCCESS) {
            paint_status = desktop::paint_argb32(canvas, source,
                                                {(canvas.width - w) / 2, (canvas.height - h) / 2, w, h});
        }
    }, {}, error);
    if (!surface) throw std::runtime_error(prefix + error);
    surface->request_frame();
    while (surface->open() && paint_status == CAIRO_STATUS_SUCCESS) display->dispatch(true);
    if (paint_status != CAIRO_STATUS_SUCCESS) throw std::runtime_error(prefix + cairo_status_to_string(paint_status));
    if (!surface->failure().empty()) throw std::runtime_error(prefix + std::string(surface->failure()));
}

} // namespace domiro
