#pragma once

#include <cairo.h>

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

typedef struct _GtkWindow GtkWindow;
typedef struct _GdkDisplay GdkDisplay;
typedef struct _GtkWidget GtkWidget;
typedef union _GdkEvent GdkEvent;

namespace domiro::desktop {

enum class Backend { X11, Wayland };
enum class Mode { Regular, Overlay, Wallpaper };
enum class Extent { Default, Fixed, Monitor };

std::string_view name(Backend backend);
std::string_view name(Mode mode);

struct Rect {
    int x, y, width, height;
};

// Surface-local logical units, independent of pixels or visual alpha. An empty
// explicit region receives no pointer input; whole_surface restores the default.
struct InputRegion {
    bool whole_surface = false;
    std::span<const Rect> rectangles{};
};

enum class PointerPhase { Press, Move, Release, Cancel };

struct PointerEvent {
    PointerPhase phase;
    double x, y; // drawing-area logical units; can be outside during a drag
    unsigned button; // initiating GDK button number for every event in the sequence
};

// True accepts Press; other return values are ignored. An accepted sequence has
// exactly one Release or Cancel. No hover events; a rejected press is not routed.
using Pointer = std::function<bool(const PointerEvent&)>;

struct Config {
    Mode mode = Mode::Regular;
    std::string title = "Domiro";
    int width = 480, height = 320; // logical units; used for Fixed extent
    std::optional<int> output; // layers or Monitor extent; default primary or first output
    std::optional<InputRegion> input; // default: full regular, empty overlay/wallpaper
    bool transparent = true; // alpha is required for layer surfaces
    bool decorated = false, resizable = true; // regular window only
    bool initially_visible = true;
    // Default preserves legacy regular-window / full-output-layer behavior.
    Extent extent = Extent::Default;
    Pointer pointer{}; // if set, takes precedence over the legacy Button callback
    bool hide_on_user_close = false; // native delete request only; explicit close destroys
    std::function<void()> pointer_captured; // after native scoped Press is accepted
    // Content-local GTK events, before the scene drag handler. Return true
    // to consume. A null event revokes ownership on unmap. Layered web
    // surfaces opt into click focus and explicit input islands only.
    std::function<bool(GtkWidget*, GdkEvent*)> web_input;
};

struct Canvas {
    cairo_t* context; // borrowed GTK target; only the dirty clip is cleared to transparent or opaque black
    int width, height; // logical units, like input
    int buffer_scale; // integer scale reported by GDK, not fractional compositor scale
};

struct PixelFrame {
    std::span<const unsigned char> pixels;
    int width, height, stride; // physical pixels and bytes per row
};

// Paint top-down premultiplied Cairo ARGB32 (BGRA bytes on little-endian)
// into a logical destination rectangle. Source pixels are borrowed and not
// copied; their storage need only outlive the call.
cairo_status_t paint_argb32(const Canvas& canvas, PixelFrame frame, Rect destination);

struct PointerButton {
    double x, y; // surface-local logical units
    unsigned button;
    bool pressed;
};

using Paint = std::function<void(const Canvas&)>;
using Button = std::function<void(const PointerButton&)>;

struct Capabilities {
    bool alpha, input_regions;
    int outputs;
    unsigned layer_shell_version;
    // Empty means the platform prerequisites were found, not that stacking or
    // visible presentation has been verified on this desktop.
    std::string_view unsupported(Mode mode, bool transparent = true) const;
    Backend backend;
    bool x11_desktop_role = false; // WM advertises it; selected output still needs validation
    bool regular_fullscreen = false;
    std::string_view unsupported(const Config& config) const;
};

// All calls and callbacks are on the GTK main thread. Callbacks must not throw
// or destroy their surface. There is no global event subscription or capture.
class Surface {
public:
    ~Surface();
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;

    // Copies the supplied geometry to the native window. The span can be released
    // after the call. Wallpaper defaults to click-through; only a web-enabled
    // wallpaper can install explicit islands, never whole-surface input.
    bool set_input_region(InputRegion input, std::string& error);
    void request_frame();
    // Content-local logical units. GTK may merge damage with exposes; paint
    // the retained frame through the supplied clip, not just this rectangle.
    void request_frame(Rect logical_damage);
    // Cancels app delivery, not the compositor/server's implicit button grab.
    void cancel_pointer();
    void set_visible(bool visible);
    bool visible() const;
    void close();
    bool open() const;
    std::string_view failure() const;
    // A native wallpaper role or X11 alpha host was lost; the caller may
    // recreate it on the same still-open display. Not a renderer failure.
    bool recoverable_host_loss() const;
    // Borrowed native window with a direct GtkOverlay; opaque regular surfaces only.
    GtkWindow* native_panel_host() const;

private:
    struct State;
    explicit Surface(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
    friend class Desktop;
};

class Desktop {
public:
    ~Desktop();
    Desktop(const Desktop&) = delete;
    Desktop& operator=(const Desktop&) = delete;
    // GTK display selection is process-wide; no automatic backend fallback.
    static std::unique_ptr<Desktop> connect(Backend backend, std::string& error);
    bool connection_open() const;
    Capabilities capabilities() const;
    // Checks runtime prerequisites, including known desktop-shell conflicts on the selected output.
    std::string_view unsupported(const Config& config) const;
    std::unique_ptr<Surface> create(const Config& config, Paint paint, Button button,
                                    std::string& error) const;
    void dispatch(bool wait) const;
    // Thread-safe scheduling; only the thread dispatching the GTK main context runs the callback.
    // The callback must not throw and may outlive the Desktop handle.
    void post(std::function<void()> callback) const;

private:
    Desktop(Backend backend, GdkDisplay* display);
    Backend backend_;
    GdkDisplay* display_;
    unsigned wayland_failure_diagnostic_ = 0;
};

} // namespace domiro::desktop
