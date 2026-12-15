#include "platform.hpp"

#include <gdk/gdkwayland.h>
#include <gtk-layer-shell.h>
#include <linux/input-event-codes.h>
#include <wayland-client.h>

#include <cstdio>

namespace domiro::desktop::platform {

bool is_wayland(GdkDisplay* display) {
    return GDK_IS_WAYLAND_DISPLAY(display);
}

guint install_wayland_failure_diagnostic() {
    // GTK3 logs these failures at G_MESSAGE and immediately calls _exit(1).
    // Report synchronously: neither the event loop nor C++ teardown may resume.
    // A layer-shell unmap or monitor removal never takes this GDK I/O path.
    return g_log_set_handler("Gdk", G_LOG_LEVEL_MESSAGE,
        +[](const gchar* domain, GLogLevelFlags level, const gchar* message, gpointer) {
            const std::string_view detail(message ? message : "");
            if (detail == "Lost connection to Wayland compositor." ||
                detail.starts_with("Error reading events from display: ") ||
                detail.starts_with("Error flushing display: ") ||
                (detail.starts_with("Error ") && detail.ends_with(" dispatching to Wayland display."))) {
                std::fprintf(stderr, "Domiro: Wayland display connection lost; cannot continue (%s)\n", message);
                std::fflush(stderr);
                return;
            }
            g_log_default_handler(domain, level, message, nullptr);
        }, nullptr);
}

unsigned layer_shell_version() {
    return gtk_layer_is_supported() ? gtk_layer_get_protocol_version() : 0;
}

void configure_layer(GtkWindow* window, const Config& config, GdkMonitor* monitor) {
    const auto mode = config.mode;
    gtk_layer_init_for_window(window);
    gtk_layer_set_namespace(window, mode == Mode::Wallpaper ? "domiro-wallpaper" : "domiro-overlay");
    gtk_layer_set_layer(window, mode == Mode::Wallpaper ? GTK_LAYER_SHELL_LAYER_BACKGROUND
                                                       : GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_monitor(window, monitor);
    const bool stretch = config.extent != Extent::Fixed;
    gtk_layer_set_anchor(window, GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(window, GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(window, GTK_LAYER_SHELL_EDGE_RIGHT, stretch);
    gtk_layer_set_anchor(window, GTK_LAYER_SHELL_EDGE_BOTTOM, stretch);
    if (!stretch) {
        gtk_widget_set_size_request(GTK_WIDGET(window), config.width, config.height);
        gtk_window_set_default_size(window, config.width, config.height);
    }
    // Full output, including under panels; never reserve space or take keyboard focus.
    gtk_layer_set_exclusive_zone(window, -1);
    gtk_layer_set_keyboard_mode(window, GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
}

void stop_wayland_drag(WaylandDrag& drag) {
    if (auto* pointer = drag.pointer) {
        drag = {};
        if (wl_pointer_get_version(pointer) >= WL_POINTER_RELEASE_SINCE_VERSION)
            wl_pointer_release(pointer);
        else
            wl_pointer_destroy(pointer);
    }
}

void start_wayland_drag(WaylandDrag& drag, GdkWindow* window, const GdkEvent* event,
                        WaylandDragEvent handler, void* context) {
    auto* device = gdk_event_get_source_device(event);
    auto* gdk_seat = gdk_event_get_seat(event);
    if (!device || gdk_device_get_source(device) != GDK_SOURCE_MOUSE || !gdk_seat)
        return;
    guint gdk_button = 0;
    if (!gdk_event_get_button(event, &gdk_button)) return;
    unsigned button;
    switch (gdk_button) {
    case 1: button = BTN_LEFT; break;
    case 2: button = BTN_MIDDLE; break;
    case 3: button = BTN_RIGHT; break;
    default: return;
    }
    auto* target = gdk_wayland_window_get_wl_surface(window);
    auto* seat = gdk_wayland_seat_get_wl_seat(gdk_seat);
    if (!target || !seat) return;

    // GTK can drop held motion outside its hit-test bounds after Wayland has
    // delivered it. Listen on the original seat/client queue only for this
    // drag. No new display connection, device, or compositor grab request.
    auto* pointer = wl_seat_get_pointer(seat);
    if (!pointer) return;
    drag = {pointer, target, handler, context, button};
    static const wl_pointer_listener listener{
        .enter = +[](void* data, wl_pointer*, uint32_t, wl_surface* surface, wl_fixed_t x, wl_fixed_t y) {
            auto& drag = *static_cast<WaylandDrag*>(data);
            drag.focused = surface == drag.target;
            if (!drag.focused) return;
            drag.x = wl_fixed_to_double(x);
            drag.y = wl_fixed_to_double(y);
        },
        .leave = +[](void* data, wl_pointer*, uint32_t, wl_surface* surface) {
            auto& drag = *static_cast<WaylandDrag*>(data);
            if (!drag.focused || surface != drag.target) return;
            drag.focused = false;
            drag.handler(drag.context, PointerPhase::Cancel, drag.x, drag.y);
        },
        .motion = +[](void* data, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
            auto& drag = *static_cast<WaylandDrag*>(data);
            if (!drag.focused) return;
            drag.x = wl_fixed_to_double(x);
            drag.y = wl_fixed_to_double(y);
            drag.handler(drag.context, PointerPhase::Move, drag.x, drag.y);
        },
        .button = +[](void* data, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t state) {
            auto& drag = *static_cast<WaylandDrag*>(data);
            if (drag.focused && button == drag.button && state == WL_POINTER_BUTTON_STATE_RELEASED)
                drag.handler(drag.context, PointerPhase::Release, drag.x, drag.y);
        },
        .axis = +[](void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {},
        .frame = +[](void*, wl_pointer*) {},
        .axis_source = +[](void*, wl_pointer*, uint32_t) {},
        .axis_stop = +[](void*, wl_pointer*, uint32_t, uint32_t) {},
        .axis_discrete = +[](void*, wl_pointer*, uint32_t, int32_t) {},
    #ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
        .axis_value120 = +[](void*, wl_pointer*, uint32_t, int32_t) {},
    #endif
    #ifdef WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION
        .axis_relative_direction = +[](void*, wl_pointer*, uint32_t, uint32_t) {},
    #endif
    };
    if (wl_pointer_add_listener(pointer, &listener, &drag) != 0)
        stop_wayland_drag(drag);
}

} // namespace domiro::desktop::platform
