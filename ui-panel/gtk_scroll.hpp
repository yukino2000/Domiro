// SPDX-License-Identifier: MIT
#pragma once
#include "panel.hpp"
#include <gtk/gtk.h>
#include <algorithm>

namespace domiro::panel {
// GtkLayout owns the real controls and clips them through its bin window.
// Its adjustment moves child windows and their event targets together.
struct GtkScrollViewport {
    GtkWidget* viewport{};
    GtkLayout* content{};
    struct Axis { bool enabled{}, follow{}, at_end{true}; } x, y;

    static GtkPolicyType policy(bool allowed, ScrollBar bar) {
        if (!allowed) return GTK_POLICY_NEVER;
        if (bar == ScrollBar::Always) return GTK_POLICY_ALWAYS;
        if (bar == ScrollBar::Hidden) return GTK_POLICY_EXTERNAL;
        return GTK_POLICY_AUTOMATIC;
    }
    static void value_changed(GtkAdjustment* adj, gpointer ctx) {
        auto& axis = *static_cast<Axis*>(ctx);
        const double value = gtk_adjustment_get_value(adj);
        if (!axis.enabled && value != gtk_adjustment_get_lower(adj)) {
            gtk_adjustment_set_value(adj, gtk_adjustment_get_lower(adj));
            return;
        }
        axis.at_end = value + gtk_adjustment_get_page_size(adj) >= gtk_adjustment_get_upper(adj) - 1.;
    }
    static void extent_changed(GtkAdjustment* adj, gpointer ctx) {
        const auto& axis = *static_cast<Axis*>(ctx);
        if (axis.enabled && axis.follow && axis.at_end)
            gtk_adjustment_set_value(adj, gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj));
    }
    static void bind_axis(GtkAdjustment* adj, Axis& axis, bool enabled, bool follow) {
        axis = {enabled, follow, true};
        g_signal_connect(adj, "changed", G_CALLBACK(extent_changed), &axis);
        g_signal_connect(adj, "value-changed", G_CALLBACK(value_changed), &axis);
    }
    GtkWidget* create(const ScrollOptions& scroll) {
        viewport = gtk_scrolled_window_new(nullptr, nullptr);
        auto* sw = GTK_SCROLLED_WINDOW(viewport);
        const bool horizontal = scroll.enabled && scroll.axis != ScrollAxis::Vertical;
        const bool vertical = scroll.enabled && scroll.axis != ScrollAxis::Horizontal;
        gtk_scrolled_window_set_policy(sw, policy(horizontal, scroll.bar), policy(vertical, scroll.bar));
        content = GTK_LAYOUT(gtk_layout_new(nullptr, nullptr));
        gtk_container_add(GTK_CONTAINER(viewport), GTK_WIDGET(content));
        bind_axis(gtk_scrolled_window_get_hadjustment(sw), x, horizontal, scroll.follow_end && !vertical);
        bind_axis(gtk_scrolled_window_get_vadjustment(sw), y, vertical, scroll.follow_end);
        gtk_widget_show(GTK_WIDGET(content));
        return viewport;
    }
    void extent(int w, int h) const {
        guint old_w{}, old_h{};
        gtk_layout_get_size(content, &old_w, &old_h);
        const auto new_w = static_cast<guint>(std::max(1,w)), new_h = static_cast<guint>(std::max(1,h));
        if (old_w != new_w || old_h != new_h) gtk_layout_set_size(content, new_w, new_h);
    }
    void reveal(int left, int top, int width, int height) const {
        auto* sw = GTK_SCROLLED_WINDOW(viewport);
        auto reveal_axis = [](GtkAdjustment* a, int start, int length) {
            const double page = gtk_adjustment_get_page_size(a), value = gtk_adjustment_get_value(a);
            if (start < value || length >= page) gtk_adjustment_set_value(a, start);
            else if (start + length > value + page) gtk_adjustment_set_value(a, start + length - page);
        };
        if (x.enabled) reveal_axis(gtk_scrolled_window_get_hadjustment(sw), left, width);
        if (y.enabled) reveal_axis(gtk_scrolled_window_get_vadjustment(sw), top, height);
    }
};
} // namespace domiro::panel
