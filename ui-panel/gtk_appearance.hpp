// SPDX-License-Identifier: MIT
#pragma once
#include "panel_data.hpp"
#include <gtk/gtk.h>
#include <cstdio>

namespace domiro::panel {
inline void gtk_appearance(GtkWidget* widget, const Appearance& style) {
    if (!style.color && !style.font_size && style.font_family.empty()) return;
    std::string css = "* {";
    if (style.color) {
        char color[8]{};
        std::snprintf(color, sizeof(color), "#%06x", static_cast<unsigned>(*style.color));
        css += std::string("color:") + color + ";";
    }
    if (style.font_size) css += "font-size:" + std::to_string(style.font_size) + "px;";
    if (!style.font_family.empty()) css += "font-family:\"" + style.font_family + "\";";
    css += '}';
    auto* provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css.c_str(), -1, nullptr);
    gtk_style_context_add_provider(gtk_widget_get_style_context(widget), GTK_STYLE_PROVIDER(provider),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

}
