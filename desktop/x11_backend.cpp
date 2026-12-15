#include "platform.hpp"

#include <gdk/gdkx.h>
#include <X11/Xatom.h>

#include <algorithm>
#include <memory>

namespace domiro::desktop::platform {


namespace {

constexpr char opaque_fullscreen_key[] = "domiro-x11-opaque-fullscreen-rendered";
bool supports(GdkScreen* screen, const char* atom) {
    return gdk_x11_screen_supports_net_wm_hint(screen, gdk_atom_intern_static_string(atom));
}

struct XFreeData {
    void operator()(unsigned char* data) const { if (data) XFree(data); }
};

struct Property32 {
    std::unique_ptr<unsigned char, XFreeData> data;
    unsigned long count = 0;
    bool valid = false;

    const unsigned long* values() const { return reinterpret_cast<const unsigned long*>(data.get()); }
    bool contains(unsigned long value) const {
        return count && std::find(values(), values() + count, value) != values() + count;
    }
};

Property32 read_property(Display* d, Window w, Atom property, Atom type) {
    unsigned char* bytes = nullptr;
    Atom actual = None;
    int format = 0;
    unsigned long count = 0, trailing = 0;
    const auto status = XGetWindowProperty(d, w, property, 0, 16384, False, type,
                                           &actual, &format, &count, &trailing, &bytes);
    return {std::unique_ptr<unsigned char, XFreeData>(bytes), count,
            status == Success && trailing == 0 && ((actual == type && format == 32) || actual == None)};
}

bool has_live_ewmh_manager(GdkScreen* screen) {
    auto* display = gdk_screen_get_display(screen);
    auto* d = gdk_x11_display_get_xdisplay(display);
    const auto root = gdk_x11_window_get_xid(gdk_screen_get_root_window(screen));
    const auto check = gdk_x11_get_xatom_by_name_for_display(display, "_NET_SUPPORTING_WM_CHECK");
    const auto published = read_property(d, root, check, XA_WINDOW);
    if (!published.valid || published.count != 1 || published.values()[0] == None ||
        published.values()[0] == root) return false;
    const auto wm = published.values()[0];
    gdk_x11_display_error_trap_push(display);
    const auto self = read_property(d, wm, check, XA_WINDOW);
    return gdk_x11_display_error_trap_pop(display) == 0 &&
           self.valid && self.count == 1 && self.values()[0] == wm;
}

bool intersects(const GdkRectangle& output, int x, int y, int width, int height) {
    const GdkRectangle window{x, y, width, height};
    return gdk_rectangle_intersect(&output, &window, nullptr);
}

} // namespace
bool is_x11(GdkDisplay* display) {
    return GDK_IS_X11_DISPLAY(display);
}

bool supports_x11_wallpaper(GdkScreen* screen) {
    return has_live_ewmh_manager(screen) && supports(screen, "_NET_WM_WINDOW_TYPE") &&
           supports(screen, "_NET_WM_WINDOW_TYPE_DESKTOP") &&
           supports(screen, "_NET_CLIENT_LIST_STACKING");
}

bool supports_x11_fullscreen(GdkScreen* screen, int outputs) {
    return supports(screen, "_NET_WM_STATE_FULLSCREEN") &&
           (outputs <= 1 || supports(screen, "_NET_WM_FULLSCREEN_MONITORS"));
}

void mark_x11_opaque_fullscreen(GdkWindow* window) {
    if (!g_object_get_data(G_OBJECT(window), opaque_fullscreen_key))
        g_object_set_data(G_OBJECT(window), opaque_fullscreen_key, GINT_TO_POINTER(1));
}

std::string_view x11_wallpaper_problem(GdkScreen* screen, GdkMonitor* monitor, GdkWindow* window,
                                      bool* presented, bool* covered) {
    if (presented) *presented = false;
    if (covered) *covered = false;
    if (!supports_x11_wallpaper(screen))
        return "X11 window manager does not advertise EWMH DESKTOP and client stacking";
    auto* display = gdk_screen_get_display(screen);
    auto* d = gdk_x11_display_get_xdisplay(display);
    const Window root = gdk_x11_window_get_xid(gdk_screen_get_root_window(screen));
    const Window own = window ? gdk_x11_window_get_xid(window) : None;
    // Xlib geometry is in device pixels; GDK monitor and client dimensions are logical.
    GdkRectangle output{};
    gdk_monitor_get_geometry(monitor, &output);
    const int scale = gdk_window_get_scale_factor(gdk_screen_get_root_window(screen));
    output = {output.x * scale, output.y * scale, output.width * scale, output.height * scale};

    const Atom stacking = gdk_x11_get_xatom_by_name_for_display(display, "_NET_CLIENT_LIST_STACKING");
    const Atom window_type = gdk_x11_get_xatom_by_name_for_display(display, "_NET_WM_WINDOW_TYPE");
    const Atom desktop = gdk_x11_get_xatom_by_name_for_display(display, "_NET_WM_WINDOW_TYPE_DESKTOP");
    const auto clients = read_property(d, root, stacking, XA_WINDOW);
    if (!clients.valid) return "X11 WM client stacking is unavailable or malformed";
    const bool managed = own != None && clients.contains(own);

    bool seen_own = false, exact_own = false;
    bool covering_peer = false;
    std::string_view problem;
    // Only inspect published managed clients. No root event selection, input grab or re-stacking.
    for (unsigned long i = 0; i < clients.count; ++i) {
        const auto candidate = clients.values()[i];
        XWindowAttributes attrs{};
        int x = 0, y = 0;
        Window ignored;
        gdk_x11_display_error_trap_push(display); // a client may withdraw between queries
        const bool mapped = XGetWindowAttributes(d, candidate, &attrs) && attrs.map_state == IsViewable &&
                            XTranslateCoordinates(d, candidate, root, 0, 0, &x, &y, &ignored);
        const bool overlaps = mapped && intersects(output, x, y, attrs.width, attrs.height);
        const auto roles = overlaps ? read_property(d, candidate, window_type, XA_ATOM) : Property32{};
        if (gdk_x11_display_error_trap_pop(display) != 0) continue;
        if (candidate == own) {
            seen_own = true;
            exact_own = overlaps && roles.valid && roles.contains(desktop) && !attrs.override_redirect &&
                        x == output.x && y == output.y && attrs.width == output.width && attrs.height == output.height;
        } else if (overlaps) {
            if (!roles.valid) return "X11 window roles could not be read; desktop-shell ordering is unknown";
            // EWMH cannot establish arbitrary client opacity. Consider only
            // a rendered opaque peer on this GDK connection above our window.
            if (covered && seen_own && attrs.depth == 24 && x == output.x && y == output.y &&
                attrs.width == output.width && attrs.height == output.height) {
                auto* peer = gdk_x11_window_lookup_for_display(display, candidate);
                if (peer && g_object_get_data(G_OBJECT(peer), opaque_fullscreen_key) &&
                    (gdk_window_get_state(peer) & GDK_WINDOW_STATE_FULLSCREEN)) {
                    const auto atom = gdk_x11_get_xatom_by_name_for_display(display, "_NET_WM_WINDOW_OPACITY");
                    gdk_x11_display_error_trap_push(display);
                    const auto opacity = read_property(d, candidate, atom, XA_CARDINAL);
                    const bool alive = gdk_x11_display_error_trap_pop(display) == 0;
                    covering_peer = covering_peer || (alive && opacity.valid &&
                        (opacity.count == 0 || (opacity.count == 1 && opacity.contains(0xffffffffUL))));
                }
            }
            if (roles.contains(desktop))
                return "X11 output already has a DESKTOP client; wallpaper and icon ordering is not guaranteed";
            if (managed && !seen_own) problem = "X11 DESKTOP window is not below other managed clients";
        }
    }
    if (presented) *presented = managed && exact_own && problem.empty();
    if (covered) *covered = managed && exact_own && problem.empty() && covering_peer;
    return problem;
}

void fit_x11_surface(GtkWindow* window, GdkMonitor* monitor, int width, int height) {
    GdkRectangle extent{};
    gdk_monitor_get_geometry(monitor, &extent);
    if (width > 0) extent.width = width;
    if (height > 0) extent.height = height;
    gtk_widget_set_size_request(GTK_WIDGET(window), extent.width, extent.height);
    gtk_window_move(window, extent.x, extent.y);
    gtk_window_resize(window, extent.width, extent.height);
}

} // namespace domiro::desktop::platform
