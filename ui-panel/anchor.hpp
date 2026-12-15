// SPDX-License-Identifier: MIT
#pragma once
#include "popup.hpp"

#ifndef _WIN32
typedef struct _GtkWindow GtkWindow;
#endif

namespace domiro::panel {
struct AnchorHost {
#ifdef _WIN32
    HWND viewport = nullptr;
#else
    GtkWindow* viewport = nullptr;
#endif
    // Host attests this is its regular, focusable, input-enabled canvas; never
    // set this for wallpaper, passive layer-shell, or click-through surfaces.
    bool focusable_canvas = false;
};

// Viewport-local logical pixels (Win32 DIP / GDK units). Position may be off
// canvas; clipping/input belong to the native parent. Extents are positive.
struct AnchorRect { int x, y, width, height; };

class AnchoredPanel : public Popup {
public:
    // Placement and show never grab focus. Existing native controls remain
    // mounted; a pure translation doesn't change their internal layout.
    virtual void place(AnchorRect rectangle) = 0;
    // True only when the visible native child has reached this parent-local rectangle.
    virtual bool placed(AnchorRect rectangle) const = 0;
};

// Call only on the host UI thread. Win32 needs a conventional non-layered
// window on that thread. GTK needs a GtkWindow with a direct GtkOverlay whose
// main child is the scene viewport. No separate/global Wayland positioning.
std::string_view anchor_unsupported(AnchorHost host);

// Initially hidden; no event loop entered. Mount once per instance, before
// its first update/show. Anchoring is not a reparent of a standalone Popup.
std::unique_ptr<AnchoredPanel> mount_anchored(AnchorHost host, AnchorRect rectangle,
    std::string instance_id, std::shared_ptr<const Definition> definition, Emit emit);
}
