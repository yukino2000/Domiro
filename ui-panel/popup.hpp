// SPDX-License-Identifier: MIT
#pragma once
#include "panel.hpp"
#include <array>
#include <memory>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#endif

namespace domiro::panel {
// UI-thread owned. The independent native window is created once, initially
// hidden. User close hides it; destruction unmounts it. Hiding clears focus and
// cancels preedit without changing committed text or native control identity.
class Popup {
public:
    virtual ~Popup() = default;
    virtual void show() = 0;
    virtual void hide() = 0;
    virtual bool visible() const = 0;
    // Owner-thread notification for OS dismissal only, not programmatic hide/teardown.
    void set_user_dismissed(std::function<void()> handler) { user_dismissed_ = std::move(handler); }
    virtual void resize(int width, int height) = 0; // Client size in logical pixels.
    // Moves in DIP from the rest top-left, or in normalized work-area travel.
    // Scale and clockwise degrees use the panel center; visibility is unchanged.
    virtual void apply_transform(const PanelTransform&, bool snapshot = false) = 0;
    // Current presented center displacement from rest in DIP, not desktop coordinates.
    virtual std::optional<std::array<double, 2>> relative_panel_position() const { return std::nullopt; }
    // Nonroot node, relative DIP only. The panel's visibility is unchanged.
    virtual void apply_node_transform(std::string_view, const PanelTransform&, bool = false) {
        throw std::invalid_argument("node transforms require a Windows native panel");
    }
    virtual void set_pointer_sink(PointerSink) {
        throw std::invalid_argument("local pointer input requires a Windows native panel");
    }
    // UI-thread local intent only. Handler may read/write node text, but may
    // not destroy or remount this popup. A write never emits a local intent.
    virtual void set_local_handler(LocalControlHandler) = 0;
    virtual std::optional<std::string> read_node_text(std::string_view) const = 0;
    // Current UI-thread state only; does not reserve capacity or mutate the control.
    virtual bool can_write_node_text(std::string_view, std::string_view) const = 0;
    virtual bool write_node_text(std::string_view, std::string_view) = 0;
    bool clear_node_text(std::string_view node) { return write_node_text(node, {}); }
    virtual std::optional<TextMatch> find_text(std::string_view, std::string_view,
        const std::optional<TextMatch>& = {}, bool = false) const { return std::nullopt; }
    virtual bool select_text(const TextMatch&) { return false; }
    virtual bool clear_text_selection(const TextMatch&) { return false; }
    virtual bool scroll_to_node(std::string_view) { return false; }
    virtual bool scroll_to_text(const TextMatch&) { return false; }
    virtual bool contains_node(std::string_view, std::string_view) const { return false; }
    virtual MutationStatus put_child(std::string_view, std::string_view, std::string_view) { return MutationStatus::WrongKind; }
    virtual MutationStatus remove_child(std::string_view, std::string_view) { return MutationStatus::WrongKind; }
    virtual std::optional<std::string> child_node(std::string_view, std::string_view, std::string_view) const {
        return std::nullopt;
    }
    // Trusted UI-thread batches, max 64 operations. Validates the whole batch
    // before touching native widgets. Never changes a draft or emits events.
    virtual MutationStatus apply(const std::vector<Mutation>& batch) = 0;
#ifdef _WIN32
    // Call before TranslateMessage/DispatchMessage; true consumes the message.
    virtual bool handle_message(const MSG&) = 0;
#endif
protected:
    void notify_user_dismissed() { if (user_dismissed_) user_dismissed_(); }
private:
    std::function<void()> user_dismissed_;
};

// instance_id is the stable player-assigned ID; Definition::id identifies
// the reusable definition. Linux requires an already initialized GTK display.
// No event loop is entered. Emit receives focus metadata only and may not
// reenter the popup; draft text is never passed to an event sink.
// borderless is Windows-only: full-window client, native resizing, and dragging
// from unoccupied client space in the top 48 DIP.
std::unique_ptr<Popup> mount_popup(std::string instance_id, std::shared_ptr<const Definition> definition,
                                   Emit emit, int width = 480, int height = 220,
                                   bool borderless = false);
}
