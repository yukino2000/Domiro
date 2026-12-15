#pragma once

#include "linux_window_backend.hpp"

#include <gtk/gtk.h>

#ifdef DOMIRO_DESKTOP_WAYLAND
struct wl_pointer;
struct wl_surface;
#endif

namespace domiro::desktop::platform {

#ifdef DOMIRO_DESKTOP_X11
bool is_x11(GdkDisplay* display);
bool supports_x11_wallpaper(GdkScreen* screen);
bool supports_x11_fullscreen(GdkScreen* screen, int outputs);
std::string_view x11_wallpaper_problem(GdkScreen* screen, GdkMonitor* monitor,
                                      GdkWindow* window = nullptr, bool* presented = nullptr,
                                      bool* covered = nullptr);
void mark_x11_opaque_fullscreen(GdkWindow* window);
void fit_x11_surface(GtkWindow* window, GdkMonitor* monitor, int width = 0, int height = 0);
#endif

#ifdef DOMIRO_DESKTOP_WAYLAND
bool is_wayland(GdkDisplay* display);
// Normalize GTK3's fatal Wayland I/O diagnostics before GDK exits the process.
guint install_wayland_failure_diagnostic();
unsigned layer_shell_version();
void configure_layer(GtkWindow* window, const Config& config, GdkMonitor* monitor);

using WaylandDragEvent = void (*)(void*, PointerPhase, double, double);
struct WaylandDrag {
    wl_pointer* pointer = nullptr;
    wl_surface* target = nullptr;
    WaylandDragEvent handler = nullptr;
    void* context = nullptr;
    unsigned button = 0;
    bool focused = false;
    double x = 0, y = 0;
};
void start_wayland_drag(WaylandDrag& drag, GdkWindow* window, const GdkEvent* event,
                        WaylandDragEvent handler, void* context);
void stop_wayland_drag(WaylandDrag& drag);
#endif

} // namespace domiro::desktop::platform
