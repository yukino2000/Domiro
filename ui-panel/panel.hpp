// SPDX-License-Identifier: MIT
#pragma once

#include "domiro_ui_layout.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#include <map>
#include <memory>

namespace domiro::panel {

enum class Kind { Panel, Row, Column, Text, TextInput, Button, ScrollList };
enum class Presence { Visible, Hidden, Collapsed, Unmounted };
std::optional<Presence> parse_presence(std::string_view) noexcept;
inline constexpr std::size_t none = static_cast<std::size_t>(-1);

enum class PositionSpace { Relative, Travel };
struct PanelTransform {
    double x = 0, y = 0, scale_x = 1, scale_y = 1, rotation = 0;
    PositionSpace space = PositionSpace::Relative;
};
enum class TransformMode { Live, Snapshot };
bool valid_node_transform(const PanelTransform&) noexcept;

struct SurfaceStyle {
    struct Shadow {
        std::uint32_t rgba;
        float offset_x, offset_y, blur; // Logical pixels.
    };
    std::optional<std::uint32_t> background, border, focus_border; // RGB.
    std::optional<std::uint32_t> hover_background, pressed_background, disabled_background;
    std::optional<Shadow> shadow;
    float border_width = 0, radius = 0, padding = 0; // Logical pixels.
};

struct Appearance {
    std::string font_family; // Empty uses the native system face.
    int font_size = 0; // Logical pixels; 0 uses native default.
    std::optional<std::uint32_t> color; // RGB; legacy Win32 buttons use native colors.
    std::optional<SurfaceStyle> surface; // Only typography inherits.
};

struct SetText { std::string target, text; };
struct AppendNodeText { std::string target, text; };
// Leaf buttons support runtime presence. Unmount destroys
// the native button; any later mounted state creates a fresh button.
struct SetPresence { std::string target; Presence state; };
using Mutation = std::variant<SetText, SetPresence, AppendNodeText>;
enum class MutationStatus { Applied, Invalid, Limit, UnknownTarget, WrongKind, UnknownKey };

enum class ScrollAxis { Vertical, Horizontal, Both };
enum class ScrollBar { Auto, Always, Hidden };
struct ScrollOptions {
    bool enabled = true, follow_end = false;
    ScrollAxis axis = ScrollAxis::Vertical;
    ScrollBar bar = ScrollBar::Auto;
};
enum class LocalControlSignal { Changed, Submitted, Pressed };
struct LocalControlEvent { std::string_view target; LocalControlSignal signal; bool reverse = false; };
using LocalControlHandler = std::function<void(const LocalControlEvent&)>;
struct TextMatch { std::string node; std::int32_t start, end; std::uint64_t token = 0; };
inline std::uint64_t new_text_match_token() noexcept {
    static std::atomic<std::uint64_t> sequence{1};
    return sequence.fetch_add(1, std::memory_order_relaxed);
}

struct Definition;

struct Node {
    Kind kind;
    std::string id, label;
    std::size_t parent;
    DomiroUiLayoutStyle style;
    std::optional<bool> multiline; // Keep presence for platform gating.
    Appearance appearance;
    std::optional<ScrollOptions> scroll;
    bool selectable = false;
    std::map<std::string, std::shared_ptr<const Definition>, std::less<>> templates;
    std::optional<PanelTransform> transform;
    std::optional<TransformMode> transform_mode;
    bool local_pointer = false;
    bool control() const;
    bool focusable() const;
};
bool can_set_presence(const Node&) noexcept;

// Authoring source is immutable; incoming UTF-8 must be valid. IDs are unique
// in this definition. No scripts, callbacks or runtime identities in authoring JSON.
struct Definition {
    std::string id, title;
    std::vector<Node> nodes; // Preorder: parents precede their descendants.
    static Definition parse(std::string_view json);
};

// Resolved definition-time style values and their sources, as JSON. No
// layout, window creation, or runtime state is consulted.
std::string inspect_styles(std::string_view json);

struct Box { float x, y, width, height; bool visible; };
class Layout {
public:
    explicit Layout(const Definition& definition);
    ~Layout();
    Layout(const Layout&) = delete;
    Layout& operator=(const Layout&) = delete;
    void compute(float width, float height);
    void set_presence(std::size_t index, Presence state);
    void set_text_height(std::size_t index, float height);
    void append_node(std::size_t index);
    void remove_nodes(std::size_t first, std::size_t count);
    const Box& box(std::size_t index) const { return boxes_.at(index); }
private:
    DomiroUiLayout* tree_ = nullptr;
    std::vector<DomiroUiLayoutNode> handles_;
    std::vector<std::size_t> parents_;
    std::vector<Box> boxes_;
    const Definition& definition_;
};

// UI-thread focus diagnostics only; never exposed on the Run event stream.
using Emit = std::function<void(std::string_view)>;

enum class PointerPhase { Press, Move, Release, Cancel };
struct LocalPointer {
    std::string_view node;
    PointerPhase phase;
    // Current node-local coordinates, and displacement since press in the
    // unrotated host axes, both in DIP. Cancel reuses the last sample.
    double x, y, dx, dy;
};
using PointerSink = std::function<void(const LocalPointer&)>;

class Interaction {
public:
    Interaction(const Definition&, std::string instance_id, Emit);
    void focus(std::size_t node, bool gained);
private:
    const Definition& def_;
    std::string id_;
    Emit emit_;
    std::uint64_t seq_ = 0;
    std::size_t focus_ = none;
};

} // namespace domiro::panel
