// SPDX-License-Identifier: MIT
#include "domiro_ui_layout.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

static void require(bool ok, const char *message) {
    if (!ok) {
        std::fprintf(stderr, "layout smoke: %s\n", message);
        std::exit(EXIT_FAILURE);
    }
}

static DomiroUiLayoutStyle defaults() {
    DomiroUiLayoutStyle style{};
    require(domiro_ui_layout_style_default(&style) == DOMIRO_UI_LAYOUT_OK, "default style");
    return style;
}

static DomiroUiLayoutNode append(DomiroUiLayout *layout, DomiroUiLayoutNode parent,
                                 const DomiroUiLayoutStyle &style) {
    DomiroUiLayoutNode node = 0;
    require(domiro_ui_layout_append(layout, parent, &style, &node) == DOMIRO_UI_LAYOUT_OK,
            "append node");
    return node;
}

static void geometry(DomiroUiLayout *layout, DomiroUiLayoutNode node, float x, float y,
                     float width, float height, uint32_t visibility = DOMIRO_UI_LAYOUT_VISIBLE) {
    DomiroUiLayoutBox box{};
    require(domiro_ui_layout_get_box(layout, node, &box) == DOMIRO_UI_LAYOUT_OK, "query box");
    const auto close = [](float a, float b) { return std::fabs(a - b) < 0.001f; };
    if (!close(box.x, x) || !close(box.y, y) || !close(box.width, width) ||
        !close(box.height, height) || box.visibility != visibility) {
        std::fprintf(stderr, "node %llu: got (%g,%g %gx%g, vis=%u), expected (%g,%g %gx%g, vis=%u)\n",
                     static_cast<unsigned long long>(node), box.x, box.y, box.width, box.height,
                     static_cast<unsigned>(box.visibility), x, y, width, height,
                     static_cast<unsigned>(visibility));
        std::exit(EXIT_FAILURE);
    }
}

int main() {
    const std::unique_ptr<DomiroUiLayout, decltype(&domiro_ui_layout_destroy)> layout(
        domiro_ui_layout_create(), domiro_ui_layout_destroy);
    require(layout != nullptr, "create layout");
    const auto root = domiro_ui_layout_root(layout.get());
    const auto compute = [&] {
        require(domiro_ui_layout_compute(layout.get(), 360.0f, 48.0f) == DOMIRO_UI_LAYOUT_OK,
                "compute layout");
    };
    const auto set_style = [&](DomiroUiLayoutNode node, const DomiroUiLayoutStyle &style) {
        require(domiro_ui_layout_set_style(layout.get(), node, &style) == DOMIRO_UI_LAYOUT_OK,
                "set style");
    };

    auto row = defaults();
    row.direction = DOMIRO_UI_LAYOUT_ROW;
    row.gap = 8.0f;
    set_style(root, row);

    auto fixed = defaults();
    fixed.width = 40.0f;
    fixed.height = 32.0f;
    fixed.shrink = 0.0f;
    auto attachment_style = fixed;
    const auto attachment = append(layout.get(), root, attachment_style);
    auto icon_style = defaults();
    icon_style.height = 16.0f;
    const auto icon = append(layout.get(), attachment, icon_style);
    auto input_style = defaults();
    input_style.height = 32.0f;
    input_style.grow = 1.0f;
    const auto input = append(layout.get(), root, input_style);
    fixed.width = 64.0f;
    const auto send = append(layout.get(), root, fixed);

    compute();
    geometry(layout.get(), root, 0, 0, 360, 48);
    geometry(layout.get(), attachment, 0, 8, 40, 32);
    geometry(layout.get(), icon, 0, 0, 40, 16);
    geometry(layout.get(), input, 48, 8, 240, 32);
    geometry(layout.get(), send, 296, 8, 64, 32);

    attachment_style.visibility = DOMIRO_UI_LAYOUT_HIDDEN;
    set_style(attachment, attachment_style);
    DomiroUiLayoutBox box{};
    require(domiro_ui_layout_get_box(layout.get(), input, &box) == DOMIRO_UI_LAYOUT_NEEDS_COMPUTE,
            "reject stale layout");
    compute();
    geometry(layout.get(), input, 48, 8, 240, 32);
    geometry(layout.get(), attachment, 0, 8, 40, 32, DOMIRO_UI_LAYOUT_HIDDEN);
    geometry(layout.get(), icon, 0, 0, 40, 16, DOMIRO_UI_LAYOUT_HIDDEN);

    attachment_style.visibility = DOMIRO_UI_LAYOUT_COLLAPSED;
    set_style(attachment, attachment_style);
    compute();
    geometry(layout.get(), input, 0, 8, 288, 32);
    require(domiro_ui_layout_get_box(layout.get(), attachment, &box) == DOMIRO_UI_LAYOUT_NO_BOX,
            "collapsed attachment has no box");
    require(domiro_ui_layout_get_box(layout.get(), icon, &box) == DOMIRO_UI_LAYOUT_NO_BOX,
            "collapsed ancestor excludes icon");

    require(domiro_ui_layout_remove(layout.get(), attachment) == DOMIRO_UI_LAYOUT_OK,
            "unmount attachment subtree");
    compute();
    geometry(layout.get(), input, 0, 8, 288, 32);
    geometry(layout.get(), send, 296, 8, 64, 32);
    require(domiro_ui_layout_get_box(layout.get(), attachment, &box) == DOMIRO_UI_LAYOUT_UNKNOWN_NODE,
            "unmount invalidates attachment handle");
    require(domiro_ui_layout_get_box(layout.get(), icon, &box) == DOMIRO_UI_LAYOUT_UNKNOWN_NODE,
            "unmount invalidates icon handle");

    std::puts("native Taffy layout OK: 360px row, input widths 240/240/288/288");
    return EXIT_SUCCESS;
}
