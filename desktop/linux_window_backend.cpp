#include "platform.hpp"

#include <algorithm>
#include <limits>
#include <utility>
#ifdef DOMIRO_DESKTOP_WAYLAND
#include <gtk-layer-shell.h>
#endif

namespace domiro::desktop {
namespace {

bool built(Backend backend) {
    switch (backend) {
#ifdef DOMIRO_DESKTOP_X11
    case Backend::X11: return true;
#endif
#ifdef DOMIRO_DESKTOP_WAYLAND
    case Backend::Wayland: return true;
#endif
    default: return false;
    }
}

bool matches(Backend backend, GdkDisplay* display) {
    switch (backend) {
#ifdef DOMIRO_DESKTOP_X11
    case Backend::X11: return platform::is_x11(display);
#endif
#ifdef DOMIRO_DESKTOP_WAYLAND
    case Backend::Wayland: return platform::is_wayland(display);
#endif
    default: return false;
    }
}

bool valid_rectangle(const Rect& rect) {
    return rect.width > 0 && rect.height > 0 &&
           static_cast<long long>(rect.x) + rect.width <= std::numeric_limits<int>::max() &&
           static_cast<long long>(rect.y) + rect.height <= std::numeric_limits<int>::max();
}

} // namespace

std::string_view name(Backend backend) {
    switch (backend) {
    case Backend::X11: return "x11";
    case Backend::Wayland: return "wayland";
    }
    return "unknown";
}

std::string_view name(Mode mode) {
    switch (mode) {
    case Mode::Regular: return "regular";
    case Mode::Overlay: return "overlay";
    case Mode::Wallpaper: return "wallpaper";
    }
    return "unknown";
}

namespace {

bool targets_output(const Config& config) {
    return config.mode != Mode::Regular || config.extent == Extent::Monitor;
}

bool fixed_extent(const Config& config) {
    return config.extent == Extent::Fixed ||
           (config.extent == Extent::Default && config.mode == Mode::Regular);
}

GdkMonitor* selected_monitor(GdkDisplay* display, const Config& config) {
    if (config.output) return gdk_display_get_monitor(display, *config.output);
    if (auto* primary = gdk_display_get_primary_monitor(display)) return primary;
    return gdk_display_get_monitor(display, 0);
}

} // namespace

std::string_view Capabilities::unsupported(Mode mode, bool transparent) const {
    if (mode == Mode::Wallpaper && backend == Backend::X11 && !x11_desktop_role)
        return "X11 window manager does not advertise EWMH DESKTOP and client stacking";
    if (mode != Mode::Regular && backend == Backend::Wayland && layer_shell_version == 0)
        return "Wayland compositor does not advertise zwlr_layer_shell_v1";
    if (mode != Mode::Regular && !transparent)
        return "layered surfaces require transparency support";
    if (transparent && !alpha)
        return backend == Backend::X11 ? "X11 transparency requires an RGBA visual and an active compositing manager"
                                       : "Wayland display has no RGBA visual";
    if (mode != Mode::Regular && !input_regions)
        return "native input regions unavailable (X11 requires SHAPE 1.1)";
    if (mode != Mode::Regular && outputs <= 0)
        return "no desktop output available for the requested layer";
    return {};
}

std::string_view Capabilities::unsupported(const Config& config) const {
    if (const auto problem = unsupported(config.mode, config.transparent); !problem.empty()) return problem;
    if (config.mode == Mode::Wallpaper && config.extent == Extent::Fixed)
        return "wallpaper must cover a monitor";
    if (config.decorated && (config.mode != Mode::Regular || config.transparent))
        return "native decorations require an opaque regular window";
    if (fixed_extent(config) && (config.width <= 0 || config.height <= 0))
        return "fixed extent must be positive";
    if (!targets_output(config) && config.output)
        return "output selection requires a layer or monitor extent";
    if (targets_output(config) && outputs <= 0)
        return "no desktop output available";
    if (config.output && (*config.output < 0 || *config.output >= outputs))
        return "selected output index is not available";
    if (config.mode == Mode::Regular && config.extent == Extent::Monitor && !regular_fullscreen)
        return "window manager cannot request fullscreen on a selected monitor";
    return {};
}

struct Surface::State {
    Mode mode;
    bool shapes;
    bool transparent;
    bool decorated;
    GtkWidget* widget;
    GtkWidget* content;
    GtkWidget* panel_host = nullptr;
    Paint paint;
    Button button;
    Pointer scoped_pointer;
    std::function<bool(GtkWidget*, GdkEvent*)> web_input;
    std::function<void()> pointer_captured;
    PointerEvent active_pointer{};
#ifdef DOMIRO_DESKTOP_WAYLAND
    bool native_wayland_layer = false;
    platform::WaylandDrag drag;
    unsigned web_drag_button = 0, web_drag_state = 0;
#endif
    GdkDevice* active_device = nullptr;
    unsigned cancel_epoch = 0;
    GdkDisplay* display;
    GdkScreen* screen;
    GdkMonitor* monitor;
    bool destroyed = false;
    bool closing = false;
    bool showing = false;
    bool platform_verified = true;
    bool wallpaper_full_frame_queued = false;
    bool wallpaper_covered = false;
    bool wallpaper_has_painted = false;
#ifdef DOMIRO_DESKTOP_X11
    bool x11_opaque_fullscreen = false;
#endif
    guint platform_check = 0;
    gint64 shown_at = 0;
    int fixed_width = 0, fixed_height = 0;
    std::string failure;
    bool recoverable_host_loss = false;

    ~State() {
        g_signal_handlers_disconnect_by_data(display, this);
        g_signal_handlers_disconnect_by_data(screen, this);
        if (monitor) {
            g_signal_handlers_disconnect_by_data(monitor, this);
            g_object_unref(monitor);
        }
        close();
        g_object_unref(widget);
    }

    bool can_queue_frame() const {
        // A covered Wayland wallpaper may wait indefinitely for a frame callback.
        // Only a full invalidation subsumes all subsequent damage until draw.
        return mode != Mode::Wallpaper || (showing && !wallpaper_covered && !wallpaper_full_frame_queued);
    }

    static gboolean draw(GtkWidget* widget, cairo_t* target, gpointer data) {
        auto& state = *static_cast<State*>(data);
        state.wallpaper_full_frame_queued = false;
        if (state.wallpaper_covered) return TRUE;
        // Preserve GTK's actual dirty clip for both the clear and the retained frame.
        cairo_save(target);
        cairo_set_operator(target, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(target, 0, 0, 0, state.transparent ? 0 : 1);
        cairo_paint(target);
        cairo_set_operator(target, CAIRO_OPERATOR_OVER);
        if (state.platform_verified) {
            state.paint({target, gtk_widget_get_allocated_width(widget), gtk_widget_get_allocated_height(widget),
                         gtk_widget_get_scale_factor(widget)});
            state.wallpaper_has_painted = state.mode == Mode::Wallpaper;
        }
        cairo_restore(target);
        if (const auto status = cairo_status(target); status != CAIRO_STATUS_SUCCESS) {
            state.failure = cairo_status_to_string(status);
            state.cancel_pointer();
        }
#ifdef DOMIRO_DESKTOP_X11
        else if (state.x11_opaque_fullscreen && state.platform_verified)
            platform::mark_x11_opaque_fullscreen(gtk_widget_get_window(state.widget));
#endif
        return TRUE; // Do not paint GTK's themed background over the RGBA frame.
    }

    void end_web_drag() {
#ifdef DOMIRO_DESKTOP_WAYLAND
        if (std::exchange(web_drag_button, 0u)) platform::stop_wayland_drag(drag);
#endif
    }

    static gboolean web_event(GtkWidget* widget, GdkEvent* event, gpointer data) {
        auto& state = *static_cast<State*>(data);
        switch (event->type) {
        case GDK_FOCUS_CHANGE:
            if (!event->focus_change.in) state.end_web_drag();
            break;
        case GDK_GRAB_BROKEN:
            state.end_web_drag();
            break;
        case GDK_KEY_PRESS: case GDK_KEY_RELEASE: break;
        case GDK_BUTTON_PRESS: case GDK_BUTTON_RELEASE: case GDK_MOTION_NOTIFY:
        case GDK_ENTER_NOTIFY: case GDK_LEAVE_NOTIFY: case GDK_SCROLL:
            if (state.active_pointer.button || event->any.window != gtk_widget_get_window(widget)) return FALSE;
#ifdef DOMIRO_DESKTOP_WAYLAND
            if (state.web_drag_button) {
                if (event->type == GDK_MOTION_NOTIFY) {
                    state.web_drag_state = event->motion.state;
                    if (state.drag.focused) return TRUE;
                } else if (event->type == GDK_BUTTON_RELEASE && event->button.button == state.web_drag_button) {
                    if (state.drag.focused) return TRUE;
                    state.end_web_drag();
                }
            }
#endif
            break;
        default: return FALSE;
        }
        if (!state.web_input(widget, event)) return FALSE;
#ifdef DOMIRO_DESKTOP_X11
        // Let the WM arbitrate focus only for a consumed, local web press.
        if (event->type == GDK_BUTTON_PRESS && state.mode != Mode::Regular && platform::is_x11(state.display))
            gdk_window_focus(gtk_widget_get_window(widget), event->button.time);
#endif
#ifdef DOMIRO_DESKTOP_WAYLAND
        // A shaped layer may stop receiving GDK motion outside its islands.
        // Share the scene's seat-local drag path, never deliver both streams.
        if (event->type == GDK_BUTTON_PRESS && state.native_wayland_layer && !state.web_drag_button) {
            platform::start_wayland_drag(state.drag, gtk_widget_get_window(widget), event,
                +[](void* context, PointerPhase phase, double x, double y) {
                    auto& state = *static_cast<State*>(context);
                    GdkEvent local{};
                    if (phase == PointerPhase::Move) {
                        local.motion.type = GDK_MOTION_NOTIFY;
                        local.motion.x = x;
                        local.motion.y = y;
                        local.motion.state = state.web_drag_state;
                    } else {
                        local.button.type = phase == PointerPhase::Release ? GDK_BUTTON_RELEASE : GDK_GRAB_BROKEN;
                        local.button.button = state.web_drag_button;
                        local.button.x = x;
                        local.button.y = y;
                        local.button.state = state.web_drag_state;
                        state.end_web_drag();
                    }
                    state.web_input(state.content, &local);
                }, &state);
            if (state.drag.pointer) {
                state.web_drag_state = event->button.state;
                state.web_drag_button = event->button.button;
            }
        }
#endif
        return TRUE;
    }

    static gboolean button_event(GtkWidget*, GdkEventButton* event, gpointer data) {
        auto& state = *static_cast<State*>(data);
        if (event->type != GDK_BUTTON_PRESS && event->type != GDK_BUTTON_RELEASE) return FALSE;
        const bool press = event->type == GDK_BUTTON_PRESS;
        if (!state.scoped_pointer) {
            if (!state.button) return FALSE;
            state.button({event->x, event->y, event->button, press});
            return TRUE;
        }
        auto* device = gdk_event_get_source_device(reinterpret_cast<GdkEvent*>(event));
        if (press) {
            if (state.active_pointer.button || !state.showing || state.closing || state.destroyed)
                return FALSE;
            const PointerEvent first{PointerPhase::Press, event->x, event->y, event->button};
            const unsigned epoch = state.cancel_epoch;
            // The callback's answer controls app capture, not GTK propagation of
            // this already-delivered button event (which can redispatch on Wayland).
            if (!state.scoped_pointer(first)) return TRUE;
            if (epoch != state.cancel_epoch) {
                // Hide/close/cancel may have run synchronously inside the acceptance callback.
                state.scoped_pointer({PointerPhase::Cancel, first.x, first.y, first.button});
            } else {
                state.active_pointer = first;
                g_set_object(&state.active_device, device);
#ifdef DOMIRO_DESKTOP_WAYLAND
                if (state.native_wayland_layer) {
                    platform::start_wayland_drag(state.drag,
                        gtk_widget_get_window(state.widget), reinterpret_cast<GdkEvent*>(event),
                        +[](void* data, PointerPhase phase, double x, double y) {
                            auto& state = *static_cast<State*>(data);
                            if (!state.active_pointer.button) return;
                            if (phase == PointerPhase::Move) state.move_pointer(x, y);
                            else if (phase == PointerPhase::Release) state.finish_pointer(phase, x, y);
                            else state.cancel_pointer();
                        }, &state);
                }
#endif
                if (state.pointer_captured) state.pointer_captured();
            }
            return TRUE;
        }
        if (!state.matches_pointer(device) || event->button != state.active_pointer.button) return FALSE;
#ifdef DOMIRO_DESKTOP_WAYLAND
        if (state.drag.focused) return TRUE;
#endif
        state.finish_pointer(PointerPhase::Release, event->x, event->y);
        return TRUE;
    }

    static gboolean move_event(GtkWidget*, GdkEventMotion* event, gpointer data) {
        auto& state = *static_cast<State*>(data);
        if (!state.matches_pointer(gdk_event_get_source_device(reinterpret_cast<GdkEvent*>(event)))) return FALSE;
#ifdef DOMIRO_DESKTOP_WAYLAND
        if (state.drag.focused) return TRUE;
#endif
        state.move_pointer(event->x, event->y);
        return TRUE;
    }

    void move_pointer(double x, double y) {
        active_pointer.x = x;
        active_pointer.y = y;
        scoped_pointer({PointerPhase::Move, x, y, active_pointer.button});
    }

    bool matches_pointer(GdkDevice* device) const {
        return active_pointer.button && device == active_device;
    }

    void finish_pointer(PointerPhase phase, double x, double y) {
        const unsigned button = std::exchange(active_pointer.button, 0);
#ifdef DOMIRO_DESKTOP_WAYLAND
        platform::stop_wayland_drag(drag);
#endif
        g_clear_object(&active_device);
        scoped_pointer({phase, x, y, button});
    }

    void cancel_pointer() {
        ++cancel_epoch;
        if (active_pointer.button) finish_pointer(PointerPhase::Cancel, active_pointer.x, active_pointer.y);
    }

    void set_visible(bool visible) {
        if (destroyed || !failure.empty() || showing == visible) return;
        showing = visible;
        wallpaper_full_frame_queued = false;
        wallpaper_covered = false;
        wallpaper_has_painted = false;
        if (!visible) cancel_pointer();
        if (destroyed || !failure.empty() || showing != visible) return;
        if (platform_check) {
            platform_verified = false;
            shown_at = g_get_monotonic_time();
        }
        gtk_widget_set_visible(widget, visible);
    }

    void close() {
        if (destroyed || closing) return;
        closing = true;
        cancel_pointer();
        if (platform_check) {
            g_source_remove(platform_check);
            platform_check = 0;
        }
        gtk_widget_destroy(widget);
    }

    void fail(std::string_view reason) {
        if (destroyed || closing) return;
        failure = reason;
        close();
    }

    void fail_role(std::string_view reason, bool in_unmap = false, bool alpha_host_lost = false) {
        if (destroyed || closing || !failure.empty()) return;
        recoverable_host_loss = (mode == Mode::Wallpaper || alpha_host_lost) && !gdk_display_is_closed(display);
        // Avoid re-entering GTK when the layer shell is already unmapping us.
        if (in_unmap) failure = reason;
        else fail(reason);
    }
};

Surface::Surface(std::unique_ptr<State> state) : state_(std::move(state)) {}
Surface::~Surface() = default;

bool Surface::set_input_region(InputRegion input, std::string& error) {
    error.clear();
    auto& state = *state_;
    if (!open()) {
        error = "surface is closed";
        return false;
    }
    if (input.whole_surface && !input.rectangles.empty()) {
        error = "whole-surface input cannot be combined with rectangles";
        return false;
    }
    if (state.mode == Mode::Wallpaper && (input.whole_surface || (!state.web_input && !input.rectangles.empty()))) {
        error = "wallpaper only accepts explicit web input regions";
        return false;
    }
    if (state.decorated && !input.whole_surface) {
        error = "custom input regions require an undecorated window";
        return false;
    }
    if (input.whole_surface) {
        gtk_widget_input_shape_combine_region(state.widget, nullptr);
    } else {
        if (!state.shapes) {
            error = "native input regions unavailable (X11 requires SHAPE 1.1)";
            return false;
        }
        const std::unique_ptr<cairo_region_t, decltype(&cairo_region_destroy)> region(
            cairo_region_create(), cairo_region_destroy);
        for (const auto& rect : input.rectangles) {
            if (!valid_rectangle(rect)) {
                error = "invalid input rectangle";
                return false;
            }
            const cairo_rectangle_int_t box{rect.x, rect.y, rect.width, rect.height};
            cairo_region_union_rectangle(region.get(), &box);
        }
        if (const auto status = cairo_region_status(region.get()); status != CAIRO_STATUS_SUCCESS) {
            error = cairo_status_to_string(status);
            return false;
        }
        gtk_widget_input_shape_combine_region(state.widget, region.get());
    }
    request_frame(); // Wayland applies pending input state on surface commit.
    return true;
}

void Surface::request_frame() {
    if (!open() || !state_->can_queue_frame()) return;
    if (state_->mode == Mode::Wallpaper) state_->wallpaper_full_frame_queued = true;
    gtk_widget_queue_draw(state_->content);
}

void Surface::request_frame(Rect logical_damage) {
    if (!open() || !state_->can_queue_frame() || logical_damage.width <= 0 || logical_damage.height <= 0)
        return;
    auto* content = state_->content;
    // Both GtkWindow and GtkDrawingArea own a GdkWindow. GTK applies the
    // buffer scale; intersect in logical coordinates before narrowing edges.
    const int x = std::max(0, logical_damage.x);
    const int y = std::max(0, logical_damage.y);
    const auto right = std::min<long long>(gtk_widget_get_allocated_width(content),
                                           static_cast<long long>(logical_damage.x) + logical_damage.width);
    const auto bottom = std::min<long long>(gtk_widget_get_allocated_height(content),
                                            static_cast<long long>(logical_damage.y) + logical_damage.height);
    if (right <= x || bottom <= y) return;
    gtk_widget_queue_draw_area(content, x, y, static_cast<int>(right - x), static_cast<int>(bottom - y));
}

void Surface::cancel_pointer() { state_->cancel_pointer(); }

void Surface::set_visible(bool visible) { state_->set_visible(visible); }

bool Surface::visible() const { return open() && gtk_widget_get_visible(state_->widget); }

void Surface::close() {
    state_->close();
}

bool Surface::open() const { return !state_->destroyed && state_->failure.empty(); }
std::string_view Surface::failure() const { return state_->failure; }
bool Surface::recoverable_host_loss() const { return state_->recoverable_host_loss; }

GtkWindow* Surface::native_panel_host() const {
    return open() && state_->panel_host ? GTK_WINDOW(state_->widget) : nullptr;
}

std::unique_ptr<Desktop> Desktop::connect(Backend backend, std::string& error) {
    error.clear();
    if (!built(backend)) {
        error = "backend not built";
        return {};
    }
    auto* display = gdk_display_get_default();
    if (!display) {
        gdk_set_allowed_backends(name(backend).data());
        if (!gtk_init_check(nullptr, nullptr)) {
            error = "cannot connect to the requested display; check the session and DISPLAY/WAYLAND_DISPLAY";
            return {};
        }
        display = gdk_display_get_default();
    }
    if (!display || !matches(backend, display)) {
        error = "GTK is already connected to a different display backend";
        return {};
    }
    return std::unique_ptr<Desktop>(new Desktop(backend, display));
}

Desktop::Desktop(Backend backend, GdkDisplay* display)
    : backend_(backend), display_(GDK_DISPLAY(g_object_ref(display))) {
#ifdef DOMIRO_DESKTOP_WAYLAND
    if (backend_ == Backend::Wayland)
        wayland_failure_diagnostic_ = platform::install_wayland_failure_diagnostic();
#endif
}

Desktop::~Desktop() {
    if (wayland_failure_diagnostic_) g_log_remove_handler("Gdk", wayland_failure_diagnostic_);
    g_object_unref(display_);
}

bool Desktop::connection_open() const {
    return gdk_display_get_default() == display_ && !gdk_display_is_closed(display_);
}

Capabilities Desktop::capabilities() const {
    auto* display = gdk_display_get_default();
    auto* screen = gdk_display_get_default_screen(display);
    Capabilities result{
        .alpha = gdk_screen_get_rgba_visual(screen) != nullptr &&
                 (backend_ == Backend::Wayland || gdk_screen_is_composited(screen)),
        .input_regions = backend_ == Backend::Wayland || gdk_display_supports_input_shapes(display),
        .outputs = gdk_display_get_n_monitors(display),
        .layer_shell_version = 0,
        .backend = backend_,
    };
#ifdef DOMIRO_DESKTOP_WAYLAND
    if (backend_ == Backend::Wayland) {
        result.layer_shell_version = platform::layer_shell_version();
        result.regular_fullscreen = true;
    }
#endif
#ifdef DOMIRO_DESKTOP_X11
    if (backend_ == Backend::X11) {
        result.x11_desktop_role = platform::supports_x11_wallpaper(screen);
        result.regular_fullscreen = platform::supports_x11_fullscreen(screen, result.outputs);
    }
#endif
    return result;
}

std::string_view Desktop::unsupported(const Config& config) const {
    if (!connection_open()) return "GTK display connection closed; native surfaces cannot be recreated";
    if (const auto problem = capabilities().unsupported(config); !problem.empty()) return problem;
    if (config.mode == Mode::Overlay && config.extent == Extent::Fixed) {
        auto* monitor = selected_monitor(gdk_display_get_default(), config);
        if (!monitor) return "selected output is unavailable";
        GdkRectangle output{};
        gdk_monitor_get_geometry(monitor, &output);
        if (config.width > output.width || config.height > output.height)
            return "fixed overlay does not fit on the selected monitor";
    }
#ifdef DOMIRO_DESKTOP_X11
    if (backend_ == Backend::X11 && config.mode == Mode::Wallpaper) {
        auto* display = gdk_display_get_default();
        if (auto* monitor = selected_monitor(display, config))
            return platform::x11_wallpaper_problem(gdk_display_get_default_screen(display), monitor);
        return "no desktop output available";
    }
#endif
    return {};
}

std::unique_ptr<Surface> Desktop::create(const Config& config, Paint paint, Button button,
                                         std::string& error) const {
    error = unsupported(config);
    if (!error.empty()) return {};
    const bool layered = config.mode != Mode::Regular;
    const bool regular_fullscreen = !layered && config.extent == Extent::Monitor;
    if (!paint) {
        error = "paint callback is required";
        return {};
    }

    auto* display = gdk_display_get_default();
    auto* screen = gdk_display_get_default_screen(display);
    auto* monitor = targets_output(config) ? selected_monitor(display, config) : nullptr;
    if (targets_output(config) && !monitor) {
        error = "no desktop output available";
        return {};
    }

    const bool x11_overlay = backend_ == Backend::X11 && config.mode == Mode::Overlay;
    const bool x11_wallpaper = backend_ == Backend::X11 && config.mode == Mode::Wallpaper;
    auto state = std::make_unique<Surface::State>();
    // A GTK_WINDOW_POPUP is override-redirect and cannot participate in
    // normal keyboard focus. Keep it for non-interactive/scene overlays.
    auto* widget = gtk_window_new(x11_overlay && !config.web_input ? GTK_WINDOW_POPUP : GTK_WINDOW_TOPLEVEL);
    // GtkWindow holds its own ref until destroy; keep the object's storage alive until State ends.
    g_object_ref(widget);
    if (monitor) g_object_ref(monitor);
    state->mode = config.mode;
#ifdef DOMIRO_DESKTOP_X11
    state->x11_opaque_fullscreen = backend_ == Backend::X11 && regular_fullscreen && !config.transparent;
#endif
#ifdef DOMIRO_DESKTOP_WAYLAND
    state->native_wayland_layer = backend_ == Backend::Wayland && layered;
#endif
    state->shapes = backend_ == Backend::Wayland || gdk_display_supports_input_shapes(display);
    state->transparent = config.transparent;
    state->decorated = config.decorated;
    state->widget = widget;
    const bool panel_host = !layered && !config.transparent;
    state->content = panel_host ? gtk_drawing_area_new() : widget;
    if (panel_host) {
        state->panel_host = gtk_overlay_new();
        gtk_container_add(GTK_CONTAINER(state->panel_host), state->content);
        gtk_container_add(GTK_CONTAINER(widget), state->panel_host);
        if (!config.resizable && !regular_fullscreen)
            gtk_widget_set_size_request(state->content, config.width, config.height);
        gtk_widget_show(state->content);
        gtk_widget_show(state->panel_host);
    }
    state->paint = std::move(paint);
    state->button = std::move(button);
    state->web_input = config.web_input;
    if (config.mode != Mode::Wallpaper) {
        state->scoped_pointer = config.pointer;
        state->pointer_captured = config.pointer_captured;
    }
    state->display = display;
    state->screen = screen;
    state->monitor = monitor;
    state->platform_verified = !x11_wallpaper;
    if (layered && config.extent == Extent::Fixed) {
        state->fixed_width = config.width;
        state->fixed_height = config.height;
    }
    auto* data = state.get();
    auto surface = std::unique_ptr<Surface>(new Surface(std::move(state)));

    auto* window = GTK_WINDOW(widget);
    gtk_window_set_title(window, config.title.c_str());
    gtk_window_set_decorated(window, config.decorated);
    // Layer-shell needs GTK to accept the compositor's configured size.
    gtk_window_set_resizable(window, regular_fullscreen || (layered ? !(x11_overlay || x11_wallpaper) : config.resizable));
    gtk_window_set_accept_focus(window, !layered || static_cast<bool>(data->web_input));
    gtk_window_set_focus_on_map(window, !layered);
    if (!layered && !regular_fullscreen) gtk_window_set_default_size(window, config.width, config.height);
    if (regular_fullscreen) {
        int index = 0;
        while (index < gdk_display_get_n_monitors(display) && gdk_display_get_monitor(display, index) != monitor)
            ++index;
        gtk_window_fullscreen_on_monitor(window, screen, index);
    }
    if (x11_wallpaper || (x11_overlay && data->web_input)) {
        gtk_window_set_type_hint(window, x11_wallpaper ? GDK_WINDOW_TYPE_HINT_DESKTOP : GDK_WINDOW_TYPE_HINT_UTILITY);
        if (x11_overlay) gtk_window_set_keep_above(window, TRUE);
        gtk_window_set_skip_taskbar_hint(window, TRUE);
        gtk_window_set_skip_pager_hint(window, TRUE);
        gtk_window_stick(window);
    }
    if (config.transparent) gtk_widget_set_visual(widget, gdk_screen_get_rgba_visual(screen));
    auto* content = data->content;
    gtk_widget_set_app_paintable(content, TRUE);
    if (data->button || data->scoped_pointer)
        gtk_widget_add_events(content, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);

    g_signal_connect(content, "draw", G_CALLBACK(Surface::State::draw), data);
    if (data->web_input) {
        if (content != widget) gtk_widget_set_can_focus(content, TRUE);
        gtk_widget_add_events(content, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
            GDK_POINTER_MOTION_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK |
            GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_FOCUS_CHANGE_MASK |
            GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK);
        g_signal_connect(content, "event", G_CALLBACK(Surface::State::web_event), data);
        g_signal_connect(content, "unmap", G_CALLBACK(+[](GtkWidget* widget, gpointer data) {
            auto& state = *static_cast<Surface::State*>(data);
            state.end_web_drag();
            state.web_input(widget, nullptr);
        }), data);
    }
    g_signal_connect(content, "button-press-event", G_CALLBACK(Surface::State::button_event), data);
    g_signal_connect(content, "button-release-event", G_CALLBACK(Surface::State::button_event), data);
    if (data->scoped_pointer) {
        // Native implicit grab; leaving the input region doesn't cancel the drag.
        // Do not install an explicit grab or global filter.
        gtk_widget_add_events(content, GDK_POINTER_MOTION_MASK);
        gtk_widget_add_events(widget, GDK_FOCUS_CHANGE_MASK);
        g_signal_connect(content, "motion-notify-event", G_CALLBACK(Surface::State::move_event), data);
        g_signal_connect(content, "grab-broken-event", G_CALLBACK(+[](GtkWidget*, GdkEventGrabBroken* event,
                                                                       gpointer data) -> gboolean {
            if (!event->keyboard) static_cast<Surface::State*>(data)->cancel_pointer();
            return FALSE;
        }), data);
        g_signal_connect(widget, "focus-out-event", G_CALLBACK(+[](GtkWidget*, GdkEventFocus*,
                                                                    gpointer data) -> gboolean {
            static_cast<Surface::State*>(data)->cancel_pointer();
            return FALSE;
        }), data);
        g_signal_connect(widget, "unmap", G_CALLBACK(+[](GtkWidget*, gpointer data) {
            static_cast<Surface::State*>(data)->cancel_pointer();
        }), data);
    }
    if (config.hide_on_user_close) {
        g_signal_connect(widget, "delete-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer data) -> gboolean {
            static_cast<Surface::State*>(data)->set_visible(false);
            return TRUE;
        }), data);
    }
    if (config.mode == Mode::Wallpaper) {
        g_signal_connect(widget, "unmap", G_CALLBACK(+[](GtkWidget*, gpointer data) {
            static_cast<Surface::State*>(data)->wallpaper_full_frame_queued = false;
        }), data);
    }
    g_signal_connect(widget, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer data) {
        auto& state = *static_cast<Surface::State*>(data);
        state.destroyed = true;
        state.cancel_pointer();
        if (state.platform_check) {
            g_source_remove(state.platform_check);
            state.platform_check = 0;
        }
    }), data);

#ifdef DOMIRO_DESKTOP_X11
    if (backend_ == Backend::X11 && config.transparent) {
        g_signal_connect(screen, "composited-changed", G_CALLBACK(+[](GdkScreen* screen, gpointer data) {
            if (!gdk_screen_is_composited(screen))
                static_cast<Surface::State*>(data)->fail_role("X11 compositing manager disappeared", false, true);
        }), data);
    }
    if (x11_overlay || x11_wallpaper) {
        platform::fit_x11_surface(window, monitor, data->fixed_width, data->fixed_height);
        g_signal_connect(monitor, "notify::geometry", G_CALLBACK(+[](GdkMonitor* monitor, GParamSpec*, gpointer data) {
            auto& state = *static_cast<Surface::State*>(data);
            if (!state.destroyed)
                platform::fit_x11_surface(GTK_WINDOW(state.widget), monitor, state.fixed_width, state.fixed_height);
        }), data);
    }
#endif
    if (x11_wallpaper || regular_fullscreen) {
        data->platform_check = g_timeout_add(150, +[](gpointer data) -> gboolean {
            auto& state = *static_cast<Surface::State*>(data);
            if (state.destroyed) { state.platform_check = 0; return G_SOURCE_REMOVE; }
#ifdef DOMIRO_DESKTOP_X11
            if (state.mode == Mode::Wallpaper && !gdk_screen_is_composited(state.screen)) {
                state.platform_check = 0;
                state.fail_role("X11 compositing manager disappeared");
                return G_SOURCE_REMOVE;
            }
#endif
            if (!state.showing) {
#ifdef DOMIRO_DESKTOP_X11
                if (state.mode == Mode::Wallpaper && !platform::supports_x11_wallpaper(state.screen)) {
                    state.platform_check = 0;
                    state.fail_role("X11 EWMH DESKTOP role disappeared");
                    return G_SOURCE_REMOVE;
                }
#endif
                return G_SOURCE_CONTINUE;
            }
            bool presented = false;
            bool covered = false;
            std::string_view reason;
            auto* native = gtk_widget_get_window(state.widget);
            if (state.mode == Mode::Regular) {
                GdkRectangle extent{};
                gdk_monitor_get_geometry(state.monitor, &extent);
                presented = native && (gdk_window_get_state(native) & GDK_WINDOW_STATE_FULLSCREEN) &&
                            gdk_display_get_monitor_at_window(state.display, native) == state.monitor &&
                            gtk_widget_get_allocated_width(state.content) == extent.width &&
                            gtk_widget_get_allocated_height(state.content) == extent.height;
            }
#ifdef DOMIRO_DESKTOP_X11
            else {
                reason = platform::x11_wallpaper_problem(state.screen, state.monitor, native, &presented, &covered);
            }
#endif
            if (reason.empty() && !presented &&
                ((state.mode == Mode::Wallpaper && state.platform_verified) ||
                 g_get_monotonic_time() - state.shown_at > 2 * G_TIME_SPAN_SECOND))
                reason = state.mode == Mode::Regular ? "fullscreen was not granted on the selected monitor"
                                                    : "X11 window manager did not map DESKTOP at the requested monitor geometry";
            if (!reason.empty()) {
                state.platform_check = 0;
                state.fail_role(reason);
                return G_SOURCE_REMOVE;
            }
            const bool revealed = state.wallpaper_covered && !covered;
            state.wallpaper_covered = covered && state.wallpaper_has_painted;
            if (revealed || presented != state.platform_verified) {
                state.platform_verified = presented;
                gtk_widget_queue_draw(state.content);
            }
            if (presented) state.shown_at = g_get_monotonic_time();
            return G_SOURCE_CONTINUE;
        }, data);
    }
#ifdef DOMIRO_DESKTOP_WAYLAND
    if (layered && backend_ == Backend::Wayland) {
        platform::configure_layer(window, config, monitor);
        if (data->web_input && platform::layer_shell_version() >= 4)
            gtk_layer_set_keyboard_mode(window, GTK_LAYER_SHELL_KEYBOARD_MODE_ON_DEMAND);
        g_signal_connect(widget, "unmap", G_CALLBACK(+[](GtkWidget*, gpointer data) {
            auto& state = *static_cast<Surface::State*>(data);
            if (state.showing)
                state.fail_role("Wayland compositor unmapped the configured layer", true);
        }), data);
    }
#endif
    if (monitor) {
        g_signal_connect(display, "monitor-removed", G_CALLBACK(+[](GdkDisplay*, GdkMonitor* monitor, gpointer data) {
            auto& state = *static_cast<Surface::State*>(data);
            if (state.monitor == monitor) state.fail_role("selected output was removed");
        }), data);
    }

    const InputRegion input = config.input.value_or(InputRegion{.whole_surface = !layered});
    if (!surface->set_input_region(input, error)) return {};
    if (config.transparent) {
        gtk_widget_realize(widget);
        gdk_window_set_opaque_region(gtk_widget_get_window(widget), nullptr);
    }
    surface->set_visible(config.initially_visible);
    return surface;
}

void Desktop::dispatch(bool wait) const { g_main_context_iteration(nullptr, wait); }

void Desktop::post(std::function<void()> callback) const {
    if (!callback) return;
    auto* source = g_idle_source_new();
    g_source_set_callback(source, +[](gpointer data) -> gboolean {
        (*static_cast<std::function<void()>*>(data))();
        return G_SOURCE_REMOVE;
    }, new std::function<void()>(std::move(callback)), +[](gpointer data) {
        delete static_cast<std::function<void()>*>(data);
    });
    g_source_attach(source, g_main_context_default());
    g_source_unref(source);
}

} // namespace domiro::desktop
