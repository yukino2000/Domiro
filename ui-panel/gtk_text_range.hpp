// SPDX-License-Identifier: MIT
#pragma once
#include "panel.hpp"
#include <gtk/gtk.h>
#include <algorithm>

namespace domiro::panel {
// Public selection ranges count UTF-16 code units; GtkLabel indexes scalars.
inline int gtk_scalar_at_utf16(const char* text, int offset) {
    if (offset < 0) return -1;
    int cp = 0;
    while (offset && *text) {
        offset -= g_utf8_get_char(text) > 0xffff ? 2 : 1;
        if (offset < 0) return -1;
        text = g_utf8_next_char(text); ++cp;
    }
    return offset == 0 ? cp : -1;
}
inline int gtk_utf16_span(const char* p, const char* end) {
    int n = 0;
    while (p < end) { n += g_utf8_get_char(p) > 0xffff ? 2 : 1; p = g_utf8_next_char(p); }
    return n;
}
inline void gtk_change_label(GtkLabel* label, const char* value) {
    if (!gtk_label_get_selectable(label)) { gtk_label_set_text(label, value); return; }
    int first = 0, last = 0;
    const bool selected = gtk_label_get_selection_bounds(label, &first, &last);
    gtk_label_set_text(label, value);
    const int length = static_cast<int>(g_utf8_strlen(value,-1));
    if (selected) gtk_label_select_region(label, std::min(first,length), std::min(last,length));
}
} // namespace domiro::panel
