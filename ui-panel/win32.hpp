// SPDX-License-Identifier: MIT
#pragma once
#include "panel.hpp"
#include "anchor.hpp"
#include "canvas_node_paint.hpp"
#include <memory>
#include <array>
#include <windows.h>

namespace domiro::panel {
class Win32Panel {
public:
    virtual ~Win32Panel() = default;
    virtual HWND hwnd() const noexcept = 0;
    virtual void resize(const RECT& parent_client_pixels) = 0;
    virtual bool handle_message(const MSG&) = 0;
    virtual void focus_first() = 0;
};

// UI thread only. Definition must outlive the mount. Call handle_message
// before normal Translate/Dispatch; destroyed mounts return a null hwnd.
std::unique_ptr<Win32Panel> mount_win32(HWND parent, const Definition&, const RECT& parent_client_pixels,
                                       std::string instance_id, Emit);

// One real child panel on the existing desktop overlay input plane. Pixels
// are borrowed premultiplied BGRA in host-client physical coordinates.
struct EmbeddedFrame {
    const std::uint32_t* pixels{};
    RECT bounds{};
    int stride{};
    bool interactive{};
    int source_width{}, source_height{};
    std::optional<std::array<POINT, 4>> input_quad;
};
std::unique_ptr<Popup> mount_embedded_win32(HWND host, AnchorRect, std::string,
    std::shared_ptr<const Definition>, Emit, std::function<void()> repaint);
EmbeddedFrame embedded_win32_frame(Popup&);
bool embedded_win32_pointer(Popup&, HWND input, UINT, WPARAM, LPARAM);
void set_canvas_node_painter(Popup&, CanvasNodePainter);
void invalidate_canvas_nodes(Popup&);

// Standalone native surface; call on the UI thread. dpi-aware, standard
// EDIT/STATIC/BUTTON HWNDs. The metadata-only event sinks run here.
int run_win32(const Definition&, const RECT& initial_rect, std::string instance_id, Emit, LocalControlHandler = {});
}
