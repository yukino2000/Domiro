// SPDX-License-Identifier: MIT
#pragma once
#include "panel.hpp"
#include <windows.h>
#include <algorithm>

namespace domiro::panel {

// Panel-coordinate geometry. Native child controls retain HWND/selection and
// a clip region representing the intersection of ancestor viewport clients.
struct ScrollViewport {
    POINT offset{}, maximum{};
    RECT area{};
    HWND horizontal{}, vertical{};
    bool ready = false;

    std::pair<bool, bool> layout(const ScrollOptions& options, RECT outer, POINT extent, SIZE bars, bool can_follow) {
        const bool x = options.axis != ScrollAxis::Vertical;
        const bool y = options.axis != ScrollAxis::Horizontal;
        const bool visible = options.bar != ScrollBar::Hidden;
        bool show_x = visible && x && options.bar == ScrollBar::Always;
        bool show_y = visible && y && options.bar == ScrollBar::Always;
        if (visible && options.bar == ScrollBar::Auto) {
            for (int i = 0; i < 2; ++i) {
                show_x = x && extent.x > outer.right - outer.left - (show_y ? bars.cx : 0);
                show_y = y && extent.y > outer.bottom - outer.top - (show_x ? bars.cy : 0);
            }
        }
        area = outer;
        if (show_y) area.right = std::max(area.left, area.right - bars.cx);
        if (show_x) area.bottom = std::max(area.top, area.bottom - bars.cy);
        const auto prior = maximum;
        maximum = {x && options.enabled ? std::max(0L, extent.x - (area.right - area.left)) : 0L,
                   y && options.enabled ? std::max(0L, extent.y - (area.bottom - area.top)) : 0L};
        offset.x = std::clamp(offset.x, 0L, maximum.x);
        offset.y = std::clamp(offset.y, 0L, maximum.y);
        if (can_follow && options.follow_end && y && (!ready || offset.y >= prior.y)) offset.y = maximum.y;
        if (can_follow && options.follow_end && !y && x && (!ready || offset.x >= prior.x)) offset.x = maximum.x;
        ready = true;
        return {show_x, show_y};
    }

    static bool scroll(HWND bar, WORD op, LONG& value, LONG maximum, LONG page, LONG line) {
        auto target = value;
        switch (op) {
        case SB_LINEUP: target -= line; break;
        case SB_LINEDOWN: target += line; break;
        case SB_PAGEUP: target -= page; break;
        case SB_PAGEDOWN: target += page; break;
        case SB_TOP: target = 0; break;
        case SB_BOTTOM: target = maximum; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: {
            SCROLLINFO info{sizeof(info), SIF_TRACKPOS, 0, 0, 0, 0, 0};
            if (!GetScrollInfo(bar, SB_CTL, &info)) return false;
            target = info.nTrackPos;
            break;
        }
        default: return false;
        }
        target = std::clamp(target, 0L, maximum);
        if (target == value) return false;
        value = target;
        return true;
    }
};

} // namespace domiro::panel
