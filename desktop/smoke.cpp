#include "linux_window_backend.hpp"

#include <glib.h>

#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace desktop = domiro::desktop;

namespace {

int usage() {
    std::cerr << "usage: domiro-desktop-smoke {x11|wayland} {regular|overlay|wallpaper}"
                 " [--probe | --seconds N] [--output INDEX] [--fixed WIDTH HEIGHT | --monitor]"
                 " [--pair] [--pointer]\n"
                 "--pair is overlay-only; --output is for overlay/wallpaper or monitor extent.\n";
    return 2;
}

void paint_tile(cairo_t* cr, const desktop::Rect& hit, bool second) {
    // The visible halo is deliberately excluded from the input region.
    cairo_set_source_rgba(cr, 0.85, 0.88, 1, 0.36);
    cairo_rectangle(cr, hit.x - 12, hit.y - 12, hit.width + 24, hit.height + 24);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, second ? 0.96 : 0.10, second ? 0.58 : 0.87, 0.64, 0.88);
    cairo_rectangle(cr, hit.x, hit.y, hit.width, hit.height);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 0.05, 0.10, 0.13);
    cairo_set_font_size(cr, 14);
    cairo_move_to(cr, hit.x + 14, hit.y + 44);
    cairo_show_text(cr, second ? "B" : "A");
}

void paint_background(const desktop::Canvas& canvas) {
    auto* cr = canvas.context;
    const double phase = (g_get_monotonic_time() % 6'000'000) / 6'000'000.0;
    const double offset = std::sin(phase * 6.283185307) * canvas.width * 0.12;
    cairo_set_source_rgb(cr, 0.08, 0.14, 0.22);
    cairo_paint(cr);
    cairo_set_source_rgb(cr, 0.17, 0.40, 0.51);
    cairo_arc(cr, canvas.width / 2.0 + offset, canvas.height / 2.0,
              canvas.height * 0.28, 0, 6.283185307);
    cairo_fill(cr);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) return usage();
    const std::string_view backend_arg = argv[1], mode_arg = argv[2];
    desktop::Backend backend;
    if (backend_arg == "x11") backend = desktop::Backend::X11;
    else if (backend_arg == "wayland") backend = desktop::Backend::Wayland;
    else return usage();
    desktop::Config config;
    if (mode_arg == "regular") config.mode = desktop::Mode::Regular;
    else if (mode_arg == "overlay") config.mode = desktop::Mode::Overlay;
    else if (mode_arg == "wallpaper") config.mode = desktop::Mode::Wallpaper;
    else return usage();

    bool probe = false, pair = false, pointer = false;
    int seconds = 0;
    for (int i = 3; i < argc; ++i) {
        const std::string_view option = argv[i];
        if (option == "--probe") probe = true;
        else if (option == "--pair") pair = true;
        else if (option == "--pointer") pointer = true;
        else if (option == "--monitor" && config.extent == desktop::Extent::Default)
            config.extent = desktop::Extent::Monitor;
        else if (option == "--fixed" && config.extent == desktop::Extent::Default && i + 2 < argc) {
            const auto parse = [](const char* arg, int& value) {
                const std::string_view text = arg;
                const auto [end, error] = std::from_chars(text.begin(), text.end(), value);
                return error == std::errc{} && end == text.end() && value > 0;
            };
            if (!parse(argv[++i], config.width) || !parse(argv[++i], config.height)) return usage();
            config.extent = desktop::Extent::Fixed;
        }
        else if ((option == "--seconds" || option == "--output") && i + 1 < argc) {
            // Parse the single-value options below.
            const std::string_view text = argv[++i];
            int value;
            const auto [end, error] = std::from_chars(text.begin(), text.end(), value);
            if (error != std::errc{} || end != text.end() || value < 0) return usage();
            if (option == "--seconds") {
                if (value < 1 || value > 3600) return usage();
                seconds = value;
            } else config.output = value;
        } else return usage();
    }
    if ((probe && (pair || seconds || pointer)) || (pair && config.mode != desktop::Mode::Overlay) ||
        (pointer && config.mode == desktop::Mode::Wallpaper)) return usage();

    std::string error;
    auto host = desktop::Desktop::connect(backend, error);
    if (!host) {
        std::cerr << backend_arg << '/' << mode_arg << ": " << error << '\n';
        return 2;
    }
    const auto caps = host->capabilities();
    const char* session = std::getenv("XDG_SESSION_TYPE");
    std::cout << "backend=" << backend_arg << " session=" << (session ? session : "unknown")
              << " alpha=" << caps.alpha << " input-regions=" << caps.input_regions
              << " outputs=" << caps.outputs << " zwlr_layer_shell_v1=" << caps.layer_shell_version
              << " ewmh-desktop=" << caps.x11_desktop_role << " fullscreen=" << caps.regular_fullscreen << std::endl;
    if (const auto reason = host->unsupported(config); !reason.empty()) {
        std::cerr << backend_arg << '/' << mode_arg << ": unsupported: " << reason << '\n';
        return 2;
    }
    if (probe) {
        std::cout << mode_arg << ": prerequisites available (no windows created)\n";
        return 0;
    }

    const bool wallpaper = config.mode == desktop::Mode::Wallpaper;
    const int surface_count = pair ? 2 : 1;
    std::array<bool, 2> drawn{};
    std::array<std::unique_ptr<desktop::Surface>, 2> surfaces;
    for (int i = 0; i < surface_count; ++i) {
        const desktop::Rect hit{64 + 184 * i, 100, 120, 80};
        const char id = i == 0 ? 'A' : 'B';
        config.title = std::string("Domiro adapter smoke ") + id;
        if (config.mode == desktop::Mode::Overlay)
            config.input = desktop::InputRegion{.rectangles = std::span(&hit, 1)};
        if (pointer) config.pointer = [id](const desktop::PointerEvent& event) {
            constexpr std::array phases{"press", "move", "release", "cancel"};
            std::cout << phases[static_cast<unsigned>(event.phase)] << ' ' << id << ' '
                      << event.button << ' ' << event.x << ',' << event.y << std::endl;
            return event.button == 1;
        };
        surfaces[i] = host->create(config, [&, i, id, hit](const desktop::Canvas& canvas) {
            if (wallpaper) paint_background(canvas);
            else paint_tile(canvas.context, hit, i != 0);
            if (!drawn[i]) {
                drawn[i] = true;
                std::cout << "drawn " << id << ' ' << canvas.width << 'x' << canvas.height
                          << " scale=" << canvas.buffer_scale << std::endl;
            }
        }, [id](const desktop::PointerButton& event) {
            std::cout << (event.pressed ? "press " : "release ") << id << ' ' << event.button << ' '
                      << event.x << ',' << event.y << std::endl;
        }, error);
        config.input.reset(); // create copies the input geometry, not the borrowed span.
        if (!surfaces[i]) {
            std::cerr << backend_arg << '/' << mode_arg << ": " << error << '\n';
            return 2;
        }
    }

    bool elapsed = false;
    const guint timeout = seconds ? g_timeout_add_seconds(seconds, +[](gpointer data) -> gboolean {
        *static_cast<bool*>(data) = true;
        return G_SOURCE_REMOVE;
    }, &elapsed) : 0;
    const guint animation = wallpaper ? g_timeout_add(33, +[](gpointer data) -> gboolean {
        static_cast<desktop::Surface*>(data)->request_frame();
        return G_SOURCE_CONTINUE;
    }, surfaces[0].get()) : 0;

    while (!elapsed && (surfaces[0]->open() || (pair && surfaces[1]->open()))) {
        host->dispatch(true);
        if (!surfaces[0]->failure().empty() || (pair && !surfaces[1]->failure().empty())) break;
    }
    if (animation) g_source_remove(animation);
    if (timeout && !elapsed) g_source_remove(timeout);

    for (int i = 0; i < surface_count; ++i) {
        if (!surfaces[i]->failure().empty()) {
            std::cerr << backend_arg << '/' << mode_arg << ": " << surfaces[i]->failure() << '\n';
            return 1;
        }
        if (!drawn[i]) {
            std::cerr << backend_arg << '/' << mode_arg << ": surface closed/timed out before any frame was drawn\n";
            return 1;
        }
    }
}
