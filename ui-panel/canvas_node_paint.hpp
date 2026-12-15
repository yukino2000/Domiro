// SPDX-License-Identifier: MIT
#pragma once

#include "../runtime/canvas_item.hpp"
#include <functional>
#include <string_view>

namespace domiro::panel {

// A real node's rectangular background draw, in panel client pixels. Native
// controls still draw and process text, selection, keyboard and IME as before.
struct CanvasNodePaint {
    std::string_view id;
    CanvasRect box, dirty;
    int panel_width, panel_height;
    std::array<float,4> fill;
};
using CanvasNodePainter = std::function<std::optional<Frame>(const CanvasNodePaint&)>;

} // namespace domiro::panel
