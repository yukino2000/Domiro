/* SPDX-License-Identifier: MIT */
#ifndef DOMIRO_UI_LAYOUT_H
#define DOMIRO_UI_LAYOUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One layout per panel. C++ owns component identities, focus, painting, hit
 * testing, text measurement, IME, events and mount lifetimes. No callbacks.
 * Serialize all access to a layout. Pass only live handles from the same
 * layout; pointers must be valid, aligned and non-overlapping. */
typedef struct DomiroUiLayout DomiroUiLayout;
typedef uint64_t DomiroUiLayoutNode; /* 0 is invalid; no reuse in a layout. */
typedef int32_t DomiroUiLayoutStatus;

enum {
    DOMIRO_UI_LAYOUT_OK = 0,
    DOMIRO_UI_LAYOUT_INVALID_ARGUMENT = 1,
    DOMIRO_UI_LAYOUT_UNKNOWN_NODE = 2,
    DOMIRO_UI_LAYOUT_NEEDS_COMPUTE = 3,
    DOMIRO_UI_LAYOUT_NO_BOX = 4,
    DOMIRO_UI_LAYOUT_INTERNAL = 5 /* Destroy this layout and rebuild it. */
};

enum {
    DOMIRO_UI_LAYOUT_COLUMN = 0, /* Cross axis stretches auto-sized children. */
    DOMIRO_UI_LAYOUT_ROW = 1 /* Cross axis centers children. */
};

enum {
    DOMIRO_UI_LAYOUT_VISIBLE = 0,
    DOMIRO_UI_LAYOUT_HIDDEN = 1, /* Retains box, excludes paint and hit input. */
    DOMIRO_UI_LAYOUT_COLLAPSED = 2 /* Retains node, excludes subtree and gap. */
};

#define DOMIRO_UI_LAYOUT_AUTO (-1.0f)

typedef struct DomiroUiLayoutStyle {
    uint32_t direction;
    uint32_t visibility;
    float width;
    float height;
    float min_width;
    float min_height;
    float max_width;
    float max_height;
    float gap;
    float grow;
    float shrink;
    float basis;
} DomiroUiLayoutStyle;

typedef struct DomiroUiLayoutBox {
    float x;
    float y;
    float width;
    float height;
    uint32_t visibility; /* Effective VISIBLE or HIDDEN, including ancestors. */
} DomiroUiLayoutBox;

/* Start with this style: visible column, auto dimensions/min/max/basis, zero
 * gap and grow, shrink 1. Sizes are logical pixels (no rounding); width,
 * height, min/max and basis accept AUTO, otherwise values must be finite and
 * nonnegative. Gap is on the main axis, no wrap. Supply the resolved theme
 * gap explicitly. Unmeasured leaves have no intrinsic size. No percentages,
 * overlay positioning, text shaping or implicit DPI conversion. */
DomiroUiLayoutStatus domiro_ui_layout_style_default(DomiroUiLayoutStyle *out);

/* NULL indicates create failed; destroy(NULL) is harmless. */
DomiroUiLayout *domiro_ui_layout_create(void);
void domiro_ui_layout_destroy(DomiroUiLayout *layout);
DomiroUiLayoutNode domiro_ui_layout_root(const DomiroUiLayout *layout);

/* Append at end in sibling order. NULL style selects the default. Maximum
 * tree depth is 64 levels including the root. */
DomiroUiLayoutStatus domiro_ui_layout_append(
    DomiroUiLayout *layout, DomiroUiLayoutNode parent,
    const DomiroUiLayoutStyle *style, DomiroUiLayoutNode *out);
/* Whole-style replacement. Root size and min/max are overridden by compute. */
DomiroUiLayoutStatus domiro_ui_layout_set_style(
    DomiroUiLayout *layout, DomiroUiLayoutNode node, const DomiroUiLayoutStyle *style);
/* Uniform inner inset in logical pixels, independent of set_style. */
DomiroUiLayoutStatus domiro_ui_layout_set_padding(
    DomiroUiLayout *layout, DomiroUiLayoutNode node, float padding);
/* Unmount a subtree; all its adapter handles become invalid. Root is permanent. */
DomiroUiLayoutStatus domiro_ui_layout_remove(
    DomiroUiLayout *layout, DomiroUiLayoutNode node);

/* Compute at an exact finite, nonnegative host size. Call once after batched
 * mutations; scene transforms alone do not need new layout. */
DomiroUiLayoutStatus domiro_ui_layout_compute(DomiroUiLayout *layout, float width, float height);
/* Parent-relative box (root starts at 0,0). NO_BOX if node or ancestor is
 * collapsed. NEEDS_COMPUTE for live nodes after mutation and before compute.
 * Outputs are written only for OK. */
DomiroUiLayoutStatus domiro_ui_layout_get_box(
    DomiroUiLayout *layout, DomiroUiLayoutNode node, DomiroUiLayoutBox *out);

#ifdef __cplusplus
} /* extern "C" */
#endif
#endif
