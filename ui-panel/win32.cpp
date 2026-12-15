// SPDX-License-Identifier: MIT
#include "win32.hpp"
#include "popup.hpp"
#include "anchor.hpp"
#include "panel_data.hpp"
#include "child_instances.hpp"
#include "surface_win32.hpp"
#include "node_transform_win32.hpp"
#include "scroll_tree_win32.hpp"
#include "win32_text.hpp"
#include "panel_transform.hpp"
#include "toss_surface_win32.hpp"
#include "toss_gpu_win32.hpp"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <imm.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <utility>

namespace domiro::panel {
namespace {
constexpr wchar_t window_class[] = L"Domiro.NativePanel";
constexpr int first_control = 100;
constexpr DWORD top_level_style = WS_CLIPCHILDREN | WS_OVERLAPPEDWINDOW;
// Keep the shell's resize and system-menu behaviors, but make the entire
// rectangle client area. The caption, maximize button and topmost are absent.
constexpr DWORD borderless_popup_style = WS_CLIPCHILDREN | WS_POPUP | WS_THICKFRAME | WS_SYSMENU;
constexpr int drag_band_dip = 48;
constexpr UINT transform_position_flags = SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;

RECT client_extent(int width, int height, UINT dpi, bool borderless) {
    if (width <= 0 || height <= 0 || width > 100000 || height > 100000)
        throw std::invalid_argument("invalid popup client size");
    RECT rect{0, 0, MulDiv(width, dpi, 96), MulDiv(height, dpi, 96)};
    if (!borderless && !AdjustWindowRectExForDpi(&rect, top_level_style, FALSE, 0, dpi))
        throw std::runtime_error("cannot calculate popup window bounds");
    return rect;
}

std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    int count = static_cast<int>(value.size());
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), count, nullptr, 0);
    if (!size) throw std::runtime_error("invalid UTF-8");
    std::wstring out(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), count, out.data(), size);
    return out;
}

std::string utf8(std::wstring_view value) {
    if (value.empty()) return {};
    int count = static_cast<int>(value.size());
    int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), count, nullptr, 0, nullptr, nullptr);
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), count, out.data(), size, nullptr, nullptr);
    return out;
}

class Panel final : public Win32Panel, public AnchoredPanel {
public:
    Panel(const Definition& definition, std::string id, Emit emit)
        : def(definition), layout(def), interaction(def, std::move(id), std::move(emit)),
          controls(def.nodes.size()), composing(def.nodes.size()), entry_values(def.nodes.size()),
          cues(def.nodes.size()), fonts(def.nodes.size()), data(def),
          scrolls(def.nodes.size()), scroll_parent(def.nodes.size(), none),
          scroll_offsets(def.nodes.size()), scroll_clips(def.nodes.size()), text_heights(def.nodes.size()) {
        for (std::size_t i = 0; i < def.nodes.size(); ++i) {
            if (def.nodes[i].appearance.surface) surfaces.push_back(i);
            const auto parent = def.nodes[i].parent;
            if (parent != none) scroll_parent[i] = def.nodes[parent].scroll ? parent : scroll_parent[parent];
            if (def.nodes[i].scroll) viewports.push_back(i);
        }
        for (std::size_t i = 1; i < def.nodes.size(); ++i) {
            if (!def.nodes[i].transform) continue;
            if (node_transforms.empty()) node_transforms.resize(def.nodes.size());
            node_transforms[i].value = *def.nodes[i].transform;
        }
        if (!surfaces.empty()) {
            surface_pixels.resize(SurfaceTile::width * SurfaceTile::height);
            surface_brushes.resize(def.nodes.size());
        }
    }

    ~Panel() {
        pointer_sink = {};
        cancel_pointer();
        release_transform();
        if (window) DestroyWindow(window);
        for (auto font : fonts) if (font) DeleteObject(font);
        for (auto brush : surface_brushes) if (brush) DeleteObject(brush);
    }

    void show() override {
        check_popup();
        if (presentation || embedded_transform_active) return;
        if (requested_transform && present_transform(*requested_transform, true, requested_snapshot)) return;
        if (anchor_position) {
            ShowWindow(window, SW_SHOWNA);
            invalidate_embedded();
            check_popup();
            return;
        }
        const bool was_visible = visible();
        ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
        if (!was_visible && GetActiveWindow() == window) {
            if (eligible(restore_focus)) SetFocus(controls[restore_focus]);
            else focus_first();
        }
        check_popup();
    }
    void hide() override {
        cancel_pointer();
        if (!window || !(GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE)) {
            release_transform();
            return;
        }
        const auto focus = control_index(GetFocus());
        if (focus != none) restore_focus = focus;
        for (std::size_t i = 0; i < composing.size(); ++i)
            if (composing[i]) end_composition(i, controls[i]);
        if (focus != none) SetFocus(nullptr);
        suppress_return = false;
        ShowWindow(window, SW_HIDE);
        invalidate_embedded();
        release_transform();
    }
    bool visible() const override { return window && (presentation || embedded_transform_active || IsWindowVisible(window)); }
    std::optional<std::array<double, 2>> relative_panel_position() const override {
        if (!visible()) return std::nullopt;
        const auto dpi = GetDpiForWindow(window);
        RECT native{};
        if (!dpi || !GetWindowRect(window, &native)) return std::nullopt;
        if (anchor_position) {
            POINT origin{native.left, native.top};
            if (!ScreenToClient(GetParent(window), &origin)) return std::nullopt;
            OffsetRect(&native, origin.x - native.left, origin.y - native.top);
        }
        const auto rest = anchor_position ?
            POINT{MulDiv(anchor_position->x, dpi, 96), MulDiv(anchor_position->y, dpi, 96)} :
            transform_rest.value_or(POINT{native.left, native.top});
        double x = native.left, y = native.top;
        if (presentation || embedded_transform_active) {
            const auto& frame = embedded_transform_frame;
            x = frame.x + (frame.width - (native.right - native.left)) / 2.0;
            y = frame.y + (frame.height - (native.bottom - native.top)) / 2.0;
        }
        return std::array{(x - rest.x) * 96 / dpi, (y - rest.y) * 96 / dpi};
    }
    void set_pointer_sink(PointerSink sink) override {
        cancel_pointer();
        pointer_sink = std::move(sink);
    }
    void resize(int width, int height) override {
        check_popup();
        if (anchor_position) {
            place({anchor_position->x, anchor_position->y, width, height});
            return;
        }
        const RECT r = client_extent(width, height, presentation_dpi(), borderless);
        if (!SetWindowPos(window, nullptr, 0, 0, r.right - r.left, r.bottom - r.top,
                          SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
            throw std::runtime_error("cannot resize popup");
        check_popup();
    }
    void apply_transform(const PanelTransform& pose, bool snapshot) override {
        check_popup();
        validate_transform(pose);
        if (!embedded_repaint && !popup && (!anchor_position || pose.space != PositionSpace::Relative ||
            pose.scale_x != 1 || pose.scale_y != 1 || std::remainder(pose.rotation, 360.) != 0 || snapshot))
            throw std::invalid_argument("regular anchored panels support only live relative panel position");
        if (IsIconic(window) || IsZoomed(window))
            throw std::invalid_argument("panel transform requires a restored native window");
        const auto dpi = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(window));
        if (!dpi) throw std::runtime_error("cannot use panel transform DPI context");
        struct Restore { DPI_AWARENESS_CONTEXT dpi; ~Restore() { SetThreadDpiAwarenessContext(dpi); } } restore{dpi};
        present_transform(pose, false, snapshot);
        requested_transform = pose;
        requested_snapshot = snapshot;
    }

    void place(AnchorRect rectangle) override {
        check_popup();
        if (!anchor_position) throw std::logic_error("Win32 panel is not anchored");
        if (rectangle.width <= 0 || rectangle.height <= 0 || rectangle.width > 100000 ||
            rectangle.height > 100000 || rectangle.x < -100000 || rectangle.x > 100000 ||
            rectangle.y < -100000 || rectangle.y > 100000)
            throw std::invalid_argument("invalid anchored panel rectangle");
        const auto dpi = GetDpiForWindow(window);
        const auto previous = *anchor_position;
        const bool moved = rectangle.x != previous.x || rectangle.y != previous.y || dpi != anchor_dpi;
        const bool resized = rectangle.width != previous.width || rectangle.height != previous.height || dpi != anchor_dpi;
        if (!moved && !resized) return;
        // No owner/child focus, z-order or native control changes on pure translation.
        const auto relative_anchor = !embedded_repaint && requested_transform
            ? *requested_transform : PanelTransform{};
        if (!SetWindowPos(window, nullptr,
                          static_cast<int>(std::lround((rectangle.x + relative_anchor.x) * dpi / 96.0)),
                          static_cast<int>(std::lround((rectangle.y + relative_anchor.y) * dpi / 96.0)),
                          MulDiv(rectangle.width, dpi, 96), MulDiv(rectangle.height, dpi, 96),
                          SWP_NOZORDER | SWP_NOACTIVATE | (moved ? 0u : SWP_NOMOVE) | (resized ? 0u : SWP_NOSIZE)))
            throw std::runtime_error("cannot place anchored panel");
        anchor_position = rectangle;
        anchor_dpi = dpi;
        invalidate_embedded();
        check_popup();
    }
    bool placed(AnchorRect rectangle) const override {
        if (!window || !anchor_position || !IsWindowVisible(window)) return false;
        RECT bounds{};
        POINT origin{};
        if (!GetWindowRect(window, &bounds) || !ClientToScreen(GetParent(window), &origin)) return false;
        const auto dpi = GetDpiForWindow(window);
        return bounds.left - origin.x == MulDiv(rectangle.x, dpi, 96) &&
               bounds.top - origin.y == MulDiv(rectangle.y, dpi, 96) &&
               bounds.right - bounds.left == MulDiv(rectangle.width, dpi, 96) &&
               bounds.bottom - bounds.top == MulDiv(rectangle.height, dpi, 96);
    }

    void apply_node_transform(std::string_view id, const PanelTransform& transform, bool animating) override {
        check_popup();
        if (!valid_node_transform(transform)) throw std::invalid_argument("invalid node transform");
        const auto found = std::find_if(def.nodes.begin() + 1, def.nodes.end(), [&](const Node& node) { return node.id == id; });
        if (found == def.nodes.end()) throw std::invalid_argument("node transform needs a declared nonroot target");
        if (node_transforms.empty()) node_transforms.resize(def.nodes.size());
        auto& state = node_transforms[static_cast<std::size_t>(found - def.nodes.begin())];
        state.value = transform;
        state.animating = animating;
        position_controls(static_cast<float>(presentation_dpi()) / 96);
    }

    MutationStatus apply(const std::vector<Mutation>& batch) override {
        check_popup();
        bool resized_text = false;
        const auto result = data.apply(batch, [&](std::size_t i, std::string_view text) {
            if (def.nodes[i].selectable) {
                selection_owners.erase(i);
                write_panel_text(controls[i], wide(text), false);
                text_heights[i].width = 0;
                resized_text = true;
            } else {
                if (!SetWindowTextW(controls[i], wide(text).c_str())) throw std::runtime_error("label update failed");
                if (styled_label(i)) InvalidateRect(controls[i], nullptr, FALSE);
            }
        }, [&](const auto& changes) {
            for (const auto& [i, state] : changes) {
                layout.set_presence(i, state);
                if (state == Presence::Unmounted) unmount_control(i);
                else if (!controls[i]) {
                    if (next_control_id > 0xffff) throw std::runtime_error("native button mount ID limit reached");
                    mount_control(i, next_control_id++);
                    set_font(i);
                }
            }
            reflow();
        }, [&](std::size_t i, std::string_view old, std::string_view suffix) {
            if (!old.empty() && old.back() == '\r' && !suffix.empty() && suffix.front() == '\n') suffix.remove_prefix(1);
            SelectionWrite writing(selection_write);
            write_panel_text(controls[i], wide(suffix), true);
            text_heights[i].width = 0;
            resized_text = true;
        });
        if (result == MutationStatus::Applied) {
            if (resized_text) reflow();
            if (!node_layers.empty()) InvalidateRect(window, nullptr, FALSE);
            invalidate_embedded();
        }
        return result;
    }

    std::size_t tree_index(std::string_view id) const {
        if (id.empty()) return none;
        const auto found = std::find_if(def.nodes.begin(), def.nodes.end(), [&](const Node& n) { return n.id == id; });
        return found == def.nodes.end() ? none : static_cast<std::size_t>(found - def.nodes.begin());
    }

    MutationStatus put_child(std::string_view target, std::string_view type, std::string_view key) override {
        check_popup();
        const auto status = child_instances.put(def, layout, data, tree_index(target), type, key, [&](std::size_t i) {
            const auto n = def.nodes.size();
            controls.resize(n); composing.resize(n); entry_values.resize(n); cues.resize(n); fonts.resize(n);
            scrolls.resize(n); scroll_parent.resize(n, none); scroll_offsets.resize(n);
            scroll_clips.resize(n); text_heights.resize(n); surface_brushes.resize(n);
            const auto& node = def.nodes[i];
            scroll_parent[i] = def.nodes[node.parent].scroll ? node.parent : scroll_parent[node.parent];
            if (node.scroll) { viewports.push_back(i); std::sort(viewports.begin(), viewports.end()); }
            if (node.appearance.surface) {
                surfaces.push_back(i);
                if (surface_pixels.empty()) surface_pixels.resize(SurfaceTile::width * SurfaceTile::height);
            }
            if (!node_transforms.empty() || node.transform) {
                node_transforms.resize(n);
                node_transforms[i].value = node.transform.value_or(PanelTransform{});
            }
            if (node.control()) {
                if (next_control_id > 0xffff) throw std::runtime_error("native control mount ID limit reached");
                mount_control(i, next_control_id++);
                set_font(i);
            }
        });
        if (status == MutationStatus::Applied) reflow();
        return status;
    }

    MutationStatus remove_child(std::string_view target, std::string_view key) override {
        check_popup();
        const auto status = child_instances.remove(def, layout, data, tree_index(target), key, [&](std::size_t i) {
            if (pointer_capture && pointer_capture->node == i) cancel_pointer();
            selection_owners.erase(i);
            unmount_control(i);
            if (scrolls[i].horizontal) DestroyWindow(scrolls[i].horizontal);
            if (scrolls[i].vertical) DestroyWindow(scrolls[i].vertical);
            scrolls[i] = {};
            scroll_offsets[i] = {};
            scroll_clips[i].reset();
            scroll_parent[i] = none;
            text_heights[i] = {};
            entry_values[i].clear();
            cues[i].clear();
            if (surface_brushes[i]) DeleteObject(std::exchange(surface_brushes[i], nullptr));
            surfaces.erase(std::remove(surfaces.begin(), surfaces.end(), i), surfaces.end());
            viewports.erase(std::remove(viewports.begin(), viewports.end(), i), viewports.end());
            if (!node_transforms.empty()) node_transforms[i] = {};
        });
        if (status == MutationStatus::Applied) reflow();
        return status;
    }

    std::optional<std::string> child_node(std::string_view target, std::string_view key,
                                          std::string_view local) const override {
        return child_instances.node(def, tree_index(target), key, local);
    }

    std::optional<TextMatch> find_text(std::string_view scope, std::string_view query,
        const std::optional<TextMatch>& anchor, bool reverse) const override {
        check_popup();
        const auto root = tree_index(scope);
        if (root == none || query.empty() || !valid_selectable_text(query)) return {};
        const auto term = normalized_panel_text(wide(query));
        std::vector<std::size_t> targets;
        for (std::size_t i = root; i < def.nodes.size(); ++i) {
            if (!controls[i] || !layout.box(i).visible || !def.nodes[i].selectable) continue;
            for (auto p = i; p != none; p = def.nodes[p].parent) {
                if (p == root) { targets.push_back(i); break; }
            }
        }
        if (targets.empty()) return {};
        if (reverse) std::reverse(targets.begin(), targets.end());
        const auto active = anchor ? std::find(targets.begin(), targets.end(), tree_index(anchor->node)) : targets.end();
        if (active != targets.end()) std::rotate(targets.begin(), active, targets.end());
        auto search = [&](std::size_t i, LONG from, LONG to) -> std::optional<TextMatch> {
            FINDTEXTEXW find{{from, to}, term.c_str(), {}};
            if (SendMessageW(controls[i], EM_FINDTEXTEXW, reverse ? 0 : FR_DOWN, reinterpret_cast<LPARAM>(&find)) < 0)
                return {};
            return TextMatch{def.nodes[i].id, find.chrgText.cpMin, find.chrgText.cpMax, new_text_match_token()};
        };
        for (std::size_t k = 0; k < targets.size(); ++k) {
            const auto i = targets[k];
            const auto end = text_length(controls[i]);
            const LONG from = k == 0 && active != targets.end() ?
                std::clamp<LONG>(reverse ? anchor->start : anchor->end, 0, end) : reverse ? end : 0;
            if (auto match = search(i, from, reverse ? 0 : end)) return match;
        }
        if (active != targets.end()) {
            const auto i = targets.front();
            const auto end = text_length(controls[i]);
            return search(i, reverse ? end : 0, reverse ? 0 : end);
        }
        return {};
    }

    bool contains_node(std::string_view scope, std::string_view target) const override {
        const auto root = tree_index(scope);
        if (root == none) return false;
        for (auto i = tree_index(target); i != none; i = def.nodes[i].parent)
            if (i == root) return true;
        return false;
    }

    bool select_text(const TextMatch& match) override {
        check_popup();
        const auto i = tree_index(match.node);
        if (i == none || !def.nodes[i].selectable || !controls[i] || match.start < 0 ||
            match.end < match.start || match.end > text_length(controls[i])) return false;
        CHARRANGE range{match.start, match.end};
        SelectionWrite writing(selection_write);
        SendMessageW(controls[i], EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
        SendMessageW(controls[i], EM_SCROLLCARET, 0, 0);
        if (match.token != 0 && match.start < match.end) selection_owners[i] = match;
        else selection_owners.erase(i);
        invalidate_embedded();
        return true;
    }

    bool clear_text_selection(const TextMatch& match) override {
        check_popup();
        const auto i = tree_index(match.node);
        const auto owner = selection_owners.find(i);
        if (owner == selection_owners.end() || owner->second.token != match.token ||
            owner->second.start != match.start || owner->second.end != match.end) return false;
        selection_owners.erase(owner);
        CHARRANGE current{};
        SendMessageW(controls[i], EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&current));
        if (current.cpMin != match.start || current.cpMax != match.end) return false;
        current.cpMin = current.cpMax;
        SelectionWrite writing(selection_write);
        SendMessageW(controls[i], EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&current));
        invalidate_embedded();
        return true;
    }

    bool scroll_to_node(std::string_view target) override {
        check_popup();
        const auto index = tree_index(target);
        return scroll_to_region(index);
    }

    bool scroll_to_text(const TextMatch& match) override {
        check_popup();
        const auto index = tree_index(match.node);
        if (index == none || !def.nodes[index].selectable || !controls[index] || match.start < 0 ||
            match.end <= match.start || match.end > text_length(controls[index])) return false;
        POINT point{LONG_MIN, LONG_MIN};
        SendMessageW(controls[index], EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), match.start);
        if (point.x == LONG_MIN || point.y == LONG_MIN) return false;
        const auto line = MulDiv(std::max(16, def.nodes[index].appearance.font_size + 4), presentation_dpi(), 96);
        return scroll_to_region(index, RECT{point.x, point.y, point.x + 1, point.y + line});
    }

    bool scroll_to_region(std::size_t index, std::optional<RECT> relative = {}) {
        if (index == none || !layout.box(index).visible) return false;
        const auto scale = static_cast<float>(presentation_dpi()) / 96;
        for (auto i = scroll_parent[index]; i != none; i = scroll_parent[i]) {
            auto& state = scrolls[i];
            auto rect = pixel_box(index, scale);
            if (relative) {
                auto match = *relative;
                OffsetRect(&match, rect.left, rect.top);
                rect = match;
            }
            auto bring = [](LONG low, LONG high, LONG visible_low, LONG visible_high, LONG& offset, LONG max) {
                if (low < visible_low || high - low > visible_high - visible_low) offset += low - visible_low;
                else if (high > visible_high) offset += high - visible_high;
                offset = std::clamp(offset, 0L, max);
            };
            const auto previous = state.offset;
            bring(rect.left, rect.right, state.area.left, state.area.right, state.offset.x, state.maximum.x);
            bring(rect.top, rect.bottom, state.area.top, state.area.bottom, state.offset.y, state.maximum.y);
            if (state.offset.x != previous.x || state.offset.y != previous.y) scroll_changed(i, scale);
        }
        return true;
    }

    void check_popup() const {
        if (failure) std::rethrow_exception(failure);
        if (!window) throw std::runtime_error("Win32 panel window was destroyed");
    }

    void set_local_handler(LocalControlHandler handler) override { local_handler = std::move(handler); }

    std::optional<std::string> read_node_text(std::string_view id) const override {
        const auto i = text_node_index(id);
        if (i == none) return std::nullopt;
        return composing[i] ? entry_values[i] : read(i);
    }

    bool can_write_node_text(std::string_view id, std::string_view value) const override {
        return accepts_text_write(text_node_index(id), value);
    }

    bool accepts_text_write(std::size_t i, std::string_view value) const {
        if (i == none || failure || composing[i]) return false;
        if (def.nodes[i].kind == Kind::Text) return data.set_text_status(i, value) == MutationStatus::Applied;
        const bool multiline = def.nodes[i].multiline.value_or(false);
        if (value.size() > 4096 * 3 || !valid_utf8_display(value, multiline)) return false;
        if (value.empty()) return true;
        const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                              static_cast<int>(value.size()), nullptr, 0);
        if (units <= 0 || units > 4096) return false;
        int native_units = units;
        if (multiline) {
            for (std::size_t j = 0; j < value.size(); ++j) {
                if (value[j] == '\r' && j + 1 < value.size() && value[j + 1] == '\n') ++j;
                else if (value[j] == '\r' || value[j] == '\n') ++native_units;
            }
        }
        return native_units <= 4096;
    }

    bool write_node_text(std::string_view id, std::string_view value) override {
        const auto i = text_node_index(id);
        if (!accepts_text_write(i, value)) return false;
        if (def.nodes[i].kind == Kind::Text)
            return apply({SetText{std::string(id), std::string(value)}}) == MutationStatus::Applied;
        const bool multiline = def.nodes[i].multiline.value_or(false);
        auto text = wide(value);
        if (multiline) {
            std::wstring native;
            native.reserve(text.size());
            for (std::size_t j = 0; j < text.size(); ++j) {
                const auto ch = text[j];
                if (ch == L'\r' || ch == L'\n') {
                    if (ch == L'\r' && j + 1 < text.size() && text[j + 1] == L'\n') ++j;
                    native.append(L"\r\n");
                } else native.push_back(ch);
            }
            text = std::move(native);
        }
        auto edit = controls[i];
        if (read_edit(edit) == text) return true;
        const auto restore = std::exchange(writing_entry, i);
        struct Restore { std::size_t& slot, prior; ~Restore() { slot = prior; } } guard{writing_entry, restore};
        if (!SetWindowTextW(edit, text.c_str())) return false;
        entry_values[i] = read(i);
        if (!cues[i].empty()) InvalidateRect(edit, nullptr, TRUE);
        return true;
    }

    std::size_t text_node_index(std::string_view id) const {
        if (!window) return none;
        for (std::size_t i = 0; i < controls.size(); ++i)
            if (controls[i] && def.nodes[i].id == id &&
                (def.nodes[i].kind == Kind::TextInput || def.nodes[i].kind == Kind::Text)) return i;
        return none;
    }

    HWND hwnd() const noexcept override { return window; }
    void resize(const RECT& r) override {
        if (!window) return;
        if (!SetWindowPos(window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                          SWP_NOZORDER | SWP_NOACTIVATE)) throw std::runtime_error("cannot position panel");
        if (failure) std::rethrow_exception(failure);
    }
    bool handle_message(const MSG& msg) override {
        if (!visible()) return false;
        if (failure) std::rethrow_exception(failure);
        return key(msg);
    }
    void focus_first() override { if (window) move_focus(none, false); }

    std::shared_ptr<const Definition> owned_definition;
    Definition def;
    Layout layout;
    Interaction interaction;
    HWND window = nullptr;
    std::vector<HWND> controls;
    int next_control_id = 0;
    std::vector<bool> composing;
    std::vector<std::string> entry_values;
    std::size_t writing_entry = none;
    LocalControlHandler local_handler;
    std::vector<std::wstring> cues;
    bool suppress_return = false;
    bool mounted = false;
    bool standalone = false;
    bool popup = false;
    bool borderless = false;
    std::size_t restore_focus = none;
    std::exception_ptr failure;
    std::vector<HFONT> fonts;
    Data data;
    struct SelectionWrite {
        explicit SelectionWrite(bool& active) : active(active), previous(std::exchange(active, true)) {}
        ~SelectionWrite() { active = previous; }
        bool& active;
        bool previous;
    };
    bool selection_write = false;
    std::map<std::size_t, TextMatch> selection_owners;
    ChildInstances child_instances;
    std::vector<ScrollViewport> scrolls;
    struct ScrollMove { HWND child; LONG x, y; };
    std::vector<ScrollMove> scroll_moves;
    HWND hovered_button = nullptr;
    std::vector<std::size_t> scroll_parent, viewports;
    std::vector<POINT> scroll_offsets;
    std::vector<std::optional<RECT>> scroll_clips;
    UINT scroll_geometry_dpi = 0; // DPI of retained scroll offsets and layout projection.
    struct TextMeasure { LONG width = 0; float height = 0; };
    std::vector<TextMeasure> text_heights;
    HWND measuring = nullptr;
    LONG requested_height = 0;
    std::optional<AnchorRect> anchor_position;
    UINT anchor_dpi = 0;
    std::vector<std::size_t> surfaces;
    std::vector<std::uint32_t> surface_pixels;
    std::vector<HBRUSH> surface_brushes;
    UINT message_dpi = 0;
    struct NodeGeometry {
        double x = 0, y = 0;
        std::size_t layer = none;
        std::size_t snapshot = none;
    };
    struct NodeLayer {
        NodeAffine affine;
        NodeAffine in_snapshot;
        RECT source{};
        std::size_t owner = none, snapshot = none;
    };
    struct NodeState {
        PanelTransform value;
        bool animating = false, diverted = false;
        std::size_t frozen_by = none;
        PanelTransform frozen;
        std::unique_ptr<NodePixels> frozen_pixels;
        RECT frozen_source{};
        POINT frozen_pivot{};
    };
    std::vector<NodeState> node_transforms;
    std::vector<NodeGeometry> node_geometry;
    std::vector<NodeLayer> node_layers;
    std::unique_ptr<NodePixels> node_output, node_dark, node_light;
    HWND node_restore_focus = nullptr;
    bool node_forwarding = false;

    struct PointerCapture {
        std::size_t node;
        HWND owner;
        POINT origin;
        double dpi_scale;
        LocalPointer last;
    };
    PointerSink pointer_sink;
    std::optional<PointerCapture> pointer_capture;

    std::optional<PanelTransform> requested_transform;
    bool requested_snapshot = false, root_snapshot = false, source_dirty = true, source_parked = false;
    bool sending_pointer = false;
    static constexpr UINT refresh_transform_message = WM_APP + 62;
    std::optional<POINT> transform_rest;

    std::unique_ptr<TossPresentation> presentation;
    bool source_cloaked = false;
    std::function<void()> embedded_repaint;
    std::unique_ptr<TossDib> embedded_image;
    std::unique_ptr<GpuPanelTransform> embedded_gpu;
    std::unique_ptr<TossDib> embedded_source;
    bool embedded_transform_active = false;
    TransformFrame embedded_transform_frame{};
    HWND embedded_focus{};
    bool embedded_dirty = true, embedded_capturing = false;

    CanvasNodePainter canvas_node_painter;

    void invalidate_canvas() {
        if (window) RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE);
        invalidate_embedded();
    }
    void invalidate_embedded() {
        if (embedded_capturing) return;
        const bool was_dirty = std::exchange(source_dirty, true);
        embedded_dirty = true;
        if (embedded_repaint) embedded_repaint();
        if (presentation && !root_snapshot && !was_dirty)
            PostMessageW(window, refresh_transform_message, 0, 0);
    }

    bool transformed_live() const noexcept {
        return (presentation || embedded_transform_active) && !root_snapshot;
    }

    POINT source_point(HWND input, POINT point, bool proxy) const noexcept {
        const auto& f = embedded_transform_frame;
        RECT outer{};
        POINT client{};
        GetWindowRect(window, &outer);
        ClientToScreen(window, &client);
        if (proxy) ClientToScreen(input, &point);
        const double x = point.x + .5 - f.x - f.width / 2.0;
        const double y = point.y + .5 - f.y - f.height / 2.0;
        const double c = std::cos(f.radians), s = std::sin(f.radians);
        const auto pixel = [](double v) { return static_cast<LONG>(std::clamp(std::floor(v), -32768.0, 32767.0)); };
        return {pixel((outer.right - outer.left) / 2.0 + (c * x + s * y) / f.scale_x) + outer.left - client.x,
                pixel((outer.bottom - outer.top) / 2.0 + (-s * x + c * y) / f.scale_y) + outer.top - client.y};
    }

    POINT display_point(HWND child, POINT point) const noexcept {
        RECT outer{};
        GetWindowRect(window, &outer);
        ClientToScreen(child, &point);
        const auto& f = embedded_transform_frame;
        const double x = (point.x - outer.left - (outer.right - outer.left) / 2.0) * f.scale_x;
        const double y = (point.y - outer.top - (outer.bottom - outer.top) / 2.0) * f.scale_y;
        const double c = std::cos(f.radians), s = std::sin(f.radians);
        POINT out{f.x + std::lround(f.width / 2.0 + c * x - s * y),
                  f.y + std::lround(f.height / 2.0 + s * x + c * y)};
        if (embedded_repaint) ClientToScreen(GetParent(window), &out);
        return out;
    }

    bool route_pointer(HWND input, UINT msg, WPARAM w, LPARAM l, bool proxy = false) noexcept {
        if (route_local_pointer(input, msg, w, l)) return true;
        if (transformed_live() && msg == WM_CANCELMODE) {
            if (const auto capture = GetCapture(); capture && IsChild(window, capture)) {
                SendMessageW(capture, WM_CANCELMODE, 0, 0);
                if (GetCapture() == capture) ReleaseCapture();
            }
            return false;
        }
        if (!transformed_live() || msg < WM_MOUSEFIRST || msg > WM_MOUSELAST) return false;
        const bool wheel = msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL;
        POINT position{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (wheel) ScreenToClient(input, &position);
        POINT local = source_point(input, position, proxy);
        RECT bounds{};
        if (!GetClientRect(window, &bounds) || !PtInRect(&bounds, local)) return false;
        if (wheel) {
            auto screen = local;
            ClientToScreen(window, &screen);
            try { if (route_scroll(window, msg, w, MAKELPARAM(screen.x, screen.y))) return true; }
            catch (...) { fail(); return true; }
        }
        if (node_hit(local) != none) {
            auto point = local;
            if (wheel) ClientToScreen(window, &point);
            return route_node_mouse(msg, w, MAKELPARAM(point.x, point.y)).has_value();
        }
        HWND target = ChildWindowFromPointEx(window, local, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);
        if (!target || target == window) return true;
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) {
            const auto parent = embedded_repaint ? GetAncestor(window, GA_ROOT) : window;
            if (GetActiveWindow() != parent) SetActiveWindow(parent);
            const auto i = control_index(target);
            if (eligible(i)) SetFocus(target);
        }
        MapWindowPoints(window, target, &local, 1);
        if (wheel) ClientToScreen(target, &local);
        const bool old = std::exchange(sending_pointer, true);
        SendMessageW(target, msg, w, MAKELPARAM(local.x, local.y));
        sending_pointer = old;
        return true;
    }

    static bool proxy_pointer(void* self, HWND input, UINT msg, WPARAM w, LPARAM l) noexcept {
        return static_cast<Panel*>(self)->route_pointer(input, msg, w, l, true);
    }

    void sync_ime(HWND edit) noexcept {
        if (!transformed_live() || GetFocus() != edit) return;
        POINT caret{};
        if (!GetCaretPos(&caret)) return;
        caret = display_point(edit, caret);
        ScreenToClient(edit, &caret);
        if (auto context = ImmGetContext(edit)) {
            CANDIDATEFORM candidate{};
            candidate.dwStyle = CFS_CANDIDATEPOS;
            candidate.ptCurrentPos = caret;
            ImmSetCandidateWindow(context, &candidate);
            ImmReleaseContext(edit, context);
        }
    }

    EmbeddedFrame embedded_frame() {
        if (!embedded_repaint || !window) return {};
        if (embedded_transform_active) {
            const auto& frame = embedded_transform_frame;
            if (!root_snapshot && source_dirty) {
                RECT screen{};
                if (!GetWindowRect(window, &screen)) throw std::runtime_error("cannot refresh embedded transform source");
                refresh_embedded_transform(frame, screen);
            }
            const RECT bounds{frame.x, frame.y, frame.x + frame.width, frame.y + frame.height};
            std::optional<std::array<POINT, 4>> quad;
            if (!root_snapshot) {
                const auto& source = *embedded_source;
                const auto c = std::cos(frame.radians), s = std::sin(frame.radians);
                const double a = c * frame.scale_x, b = s * frame.scale_x, d = -s * frame.scale_y, e = c * frame.scale_y;
                const auto x = frame.x + frame.width / 2.0 - a * source.width / 2.0 - d * source.height / 2.0;
                const auto y = frame.y + frame.height / 2.0 - b * source.width / 2.0 - e * source.height / 2.0;
                const auto corner = [&](int u, int v) -> POINT {
                    return {std::lround(x + a * u + d * v), std::lround(y + b * u + e * v)};
                };
                quad = std::array{corner(0, 0), corner(source.width, 0),
                    corner(source.width, source.height), corner(0, source.height)};
            }
            return {embedded_gpu->pixels(), bounds, frame.width, !root_snapshot, frame.width, frame.height, quad};
        }
        if (!(GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE)) return {};
        RECT screen{}, client{};
        if (!GetWindowRect(window, &screen) || !GetClientRect(window, &client) || IsRectEmpty(&client)) return {};
        POINT origin{screen.left, screen.top};
        if (!ScreenToClient(GetParent(window), &origin)) return {};
        if (!embedded_image || embedded_image->width != client.right || embedded_image->height != client.bottom) {
            if (client.right > 4096 || client.bottom > 4096) throw std::runtime_error("embedded panel exceeds raster bounds");
            embedded_image = std::make_unique<TossDib>(client.right, client.bottom);
            embedded_dirty = true;
        }
        auto& image = *embedded_image;
        if (embedded_dirty) {
            embedded_capturing = true;
            struct End { bool& flag; ~End() { flag = false; } } end{embedded_capturing};
            capture_toss(image, screen);
            paint_transform_caret(image, screen);
            GdiFlush();
            const auto count = static_cast<std::size_t>(image.width) * image.height;
            for (std::size_t i = 0; i < count; ++i) image.pixels[i] |= 0xff000000u;
            embedded_dirty = false;
        }
        return {image.pixels, {origin.x, origin.y, origin.x + image.width, origin.y + image.height}, image.width,
                true, image.width, image.height, std::nullopt};
    }

    // Apply one authored sample. A hidden source is never shown by a sample;
    // show() alone requests a first nonidentity visual.
    bool present_transform(const PanelTransform& pose, bool showing, bool snapshot) {
        RECT screen{}, work{};
        if (!GetWindowRect(window, &screen) || IsRectEmpty(&screen))
            throw std::runtime_error("cannot query panel transform source");
        POINT origin{};
        const auto host = anchor_position ? GetParent(window) : nullptr;
        const auto dpi = GetDpiForWindow(window);
        if (!dpi) throw std::runtime_error("cannot query panel transform DPI");
        if (host && !ClientToScreen(host, &origin))
            throw std::runtime_error("cannot query panel transform viewport");
        const auto rest = host ? POINT{MulDiv(anchor_position->x, dpi, 96), MulDiv(anchor_position->y, dpi, 96)}
                               : transform_rest.value_or(POINT{screen.left, screen.top});
        if (pose.space == PositionSpace::Travel) {
            const POINT center{rest.x + (screen.right - screen.left) / 2, rest.y + (screen.bottom - screen.top) / 2};
            const auto monitor = host ? MonitorFromWindow(host, MONITOR_DEFAULTTONEAREST)
                                      : MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
            MONITORINFO info{sizeof(info)};
            if (!monitor || !GetMonitorInfoW(monitor, &info))
                throw std::runtime_error("cannot query panel transform work area");
            work = info.rcWork;
            if (host) {
                RECT area{};
                if (!GetClientRect(host, &area)) throw std::runtime_error("cannot query panel transform viewport extent");
                OffsetRect(&area, origin.x, origin.y);
                if (!IntersectRect(&work, &work, &area))
                    throw std::runtime_error("overlay has no panel transform travel area");
                OffsetRect(&work, -origin.x, -origin.y);
            }
        }
        const int width = screen.right - screen.left, height = screen.bottom - screen.top;
        const auto frame = resolve_transform(pose, rest.x, rest.y, width, height, dpi / 96.0,
                                             work.left, work.top, work.right, work.bottom);
        if (snapshot && (width > 4096 || height > 4096))
            throw std::invalid_argument("native panel snapshot exceeds raster extent");
        if (!host) transform_rest = rest;
        if (frame.native() && !snapshot) {
            if (frame.x != screen.left - origin.x || frame.y != screen.top - origin.y) {
                if (!SetWindowPos(window, nullptr, frame.x, frame.y, 0, 0, transform_position_flags))
                    throw std::runtime_error("cannot place native panel transform");
                invalidate_embedded();
            }
            source_parked = false;
            release_transform(true);
            return false;
        }
        if (!showing && !visible()) return false;
        const bool first = !(presentation || embedded_transform_active);
        const bool mode_changed = first || root_snapshot != snapshot;
        if (host) {
            if (!embedded_source || embedded_source->width != width || embedded_source->height != height)
                embedded_source = std::make_unique<TossDib>(width, height);
            if (first || mode_changed || (!snapshot && source_dirty)) refresh_embedded_transform(frame, screen);
            else if (!paint_embedded_transform(frame, false))
                throw std::runtime_error("cannot render embedded panel transform");
            if (!source_parked) {
                // The actual child remains a visible, focusable native window, clipped by its parent.
                RECT host_client{};
                if (!GetClientRect(host, &host_client) ||
                    !SetWindowPos(window, nullptr, host_client.right, host_client.bottom, 0, 0, transform_position_flags))
                    throw std::runtime_error("cannot park embedded transform child");
                source_parked = true;
            }
            if (!IsWindowVisible(window)) ShowWindow(window, SW_SHOWNOACTIVATE);
            embedded_transform_active = true;
        } else if (presentation) {
            if (mode_changed || (!snapshot && source_dirty)) {
                capture_toss(presentation->source, screen);
                paint_transform_caret(presentation->source, screen);
                presentation->source_changed();
            }
            if (!presentation->paint(frame)) throw std::runtime_error("cannot render popup panel transform");
        } else {
            auto layer = std::make_unique<TossPresentation>(width, height);
            capture_toss(layer->source, screen);
            paint_transform_caret(layer->source, screen);
            layer->launch(frame);
            const BOOL cloak = TRUE;
            if (FAILED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak))))
                throw std::runtime_error("cannot cloak native popup for transform");
            source_cloaked = true;
            if (!IsWindowVisible(window)) ShowWindow(window, SW_SHOWNOACTIVATE);
            presentation = std::move(layer);
        }
        embedded_transform_frame = frame;
        source_dirty = false;
        root_snapshot = snapshot;
        if (snapshot) cancel_pointer();
        if (mode_changed && snapshot) {
            if (const auto capture = GetCapture(); capture && IsChild(window, capture)) ReleaseCapture();
            const auto focused = GetFocus();
            if (control_index(focused) != none) {
                embedded_focus = focused;
                SetFocus(host ? host : window);
            }
        } else if (mode_changed) restore_transform_focus();
        if (presentation) {
            presentation->input(proxy_pointer, this, !snapshot);
            if (first) presentation->show();
        }
        if (embedded_repaint) embedded_repaint();
        if (const auto focused = GetFocus(); !snapshot && control_index(focused) != none)
            sync_ime(focused);
        return true;
    }

    bool paint_embedded_transform(const TransformFrame& frame, bool refreshed) {
        if (!embedded_gpu) embedded_gpu = std::make_unique<GpuPanelTransform>();
        if (refreshed || !embedded_gpu->fits(frame)) {
            const auto& source = *embedded_source;
            embedded_gpu->upload(source.pixels, source.width, source.height, std::max(frame.width, frame.height));
        }
        return embedded_gpu->paint(frame);
    }

    void refresh_embedded_transform(const TransformFrame& frame, RECT screen) {
        auto& source = *embedded_source;
        capture_toss(source, screen);
        paint_transform_caret(source, screen);
        GdiFlush();
        const auto count = static_cast<std::size_t>(source.width) * source.height;
        for (std::size_t i = 0; i < count; ++i) source.pixels[i] |= 0xff000000u;
        if (!paint_embedded_transform(frame, true))
            throw std::runtime_error("cannot render embedded panel transform");
        source_dirty = false;
    }

    void restore_transform_focus() noexcept {
        const auto saved = std::exchange(embedded_focus, nullptr);
        const auto host = embedded_repaint ? GetAncestor(window, GA_ROOT) : window;
        if (saved && IsWindow(saved) && GetActiveWindow() == host &&
            (!GetFocus() || GetFocus() == host || GetFocus() == window))
            SetFocus(saved);
    }

    void paint_transform_caret(TossDib& dib, RECT source) {
        GUITHREADINFO info{sizeof(info)};
        if (!GetGUIThreadInfo(GetCurrentThreadId(), &info) || !info.hwndCaret || !IsChild(window, info.hwndCaret) ||
            !(info.flags & GUI_CARETBLINKING)) return;
        auto caret = info.rcCaret;
        MapWindowPoints(info.hwndCaret, HWND_DESKTOP, reinterpret_cast<POINT*>(&caret), 2);
        OffsetRect(&caret, -source.left, -source.top);
        FillRect(dib.dc, &caret, GetSysColorBrush(COLOR_WINDOWTEXT));
    }

    void capture_toss(TossDib& dib, RECT bounds) {
        const auto was_capturing = std::exchange(embedded_capturing, true);
        struct EndCapture { bool& flag; bool old; ~EndCapture() { flag = old; } } end{embedded_capturing, was_capturing};
        RECT area{0, 0, dib.width, dib.height};
        FillRect(dib.dc, &area, GetSysColorBrush(COLOR_WINDOW));
        if (!borderless)
            SendMessageW(window, WM_PRINT, reinterpret_cast<WPARAM>(dib.dc), PRF_NONCLIENT);

        POINT client{};
        if (!ClientToScreen(window, &client)) throw std::runtime_error("cannot locate popup snapshot client");
        client.x -= bounds.left;
        client.y -= bounds.top;
        auto native_paint = [&](HWND child, POINT offset, auto draw) {
            RECT rect{};
            if (!GetClientRect(child, &rect) || IsRectEmpty(&rect)) return;
            const auto saved = SaveDC(dib.dc);
            if (!saved) throw std::runtime_error("cannot configure popup snapshot DC");
            struct Restore { HDC dc; int saved; ~Restore() { RestoreDC(dc, saved); } } restore{dib.dc, saved};
            SetViewportOrgEx(dib.dc, offset.x, offset.y, nullptr);
            IntersectClipRect(dib.dc, 0, 0, rect.right, rect.bottom);
            draw(rect);
        };
        native_paint(window, client, [&](RECT rect) {
            paint_client(dib.dc, rect);
        });

        // Paint only this panel's own controls, including mounted children of
        // a hidden parent. Never read the screen or any other window pixels.
        auto child = GetWindow(window, GW_CHILD);
        for (child = child ? GetWindow(child, GW_HWNDLAST) : nullptr; child;
             child = GetWindow(child, GW_HWNDPREV)) {
            const auto i = control_index(child);
            if (!(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE)) continue;
            if (i != none && node_layer(i) != none) continue;
            if (i == none && scroll_bar_owner(child) == none) continue;
            POINT offset{};
            if (!ClientToScreen(child, &offset)) continue;
            offset.x -= bounds.left;
            offset.y -= bounds.top;
            const auto target = reinterpret_cast<WPARAM>(dib.dc);
            if (i == none) {
                native_paint(child, offset, [&](RECT) { SendMessageW(child, WM_PRINT, target, PRF_CLIENT | PRF_ERASEBKGND); });
                continue;
            }
            const auto& node = def.nodes[i];
            if (embedded_repaint && (GetWindowLongPtrW(child, GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL))) {
                RECT outer{};
                if (GetWindowRect(child, &outer)) {
                    const int saved = SaveDC(dib.dc);
                    if (!saved) throw std::runtime_error("cannot configure scrollbar snapshot DC");
                    struct Restore { HDC dc; int saved; ~Restore() { RestoreDC(dc, saved); } } restore{dib.dc, saved};
                    SetViewportOrgEx(dib.dc, outer.left - bounds.left, outer.top - bounds.top, nullptr);
                    IntersectClipRect(dib.dc, 0, 0, outer.right - outer.left, outer.bottom - outer.top);
                    SendMessageW(child, WM_PRINT, target, PRF_NONCLIENT);
                }
            }
            native_paint(child, offset, [&](RECT rect) {
                if (scroll_clips[i]) {
                    auto clipped = *scroll_clips[i];
                    OffsetRect(&clipped, client.x - offset.x, client.y - offset.y);
                    if (IntersectClipRect(dib.dc, clipped.left, clipped.top, clipped.right, clipped.bottom) == NULLREGION)
                        return;
                }
                if (node.selectable) {
                    SendMessageW(child, WM_PAINT, target, 0);
                    SendMessageW(child, WM_PRINTCLIENT, target, PRF_CLIENT);
                } else if (node.kind == Kind::TextInput && edit_surface(i) == none) {
                    FillRect(dib.dc, &rect, GetSysColorBrush(COLOR_WINDOW));
                    SendMessageW(child, WM_PAINT, target, 0);
                } else {
                    SendMessageW(child, WM_PRINT, target, PRF_CLIENT | PRF_ERASEBKGND);
                }
            });
        }
    }

    std::size_t scroll_bar_owner(HWND child) const {
        for (auto i : viewports) {
            const auto& state = scrolls[i];
            if (child == state.vertical || child == state.horizontal) return i;
        }
        return none;
    }

    void release_transform(bool reveal = false) noexcept {
        auto layer = std::move(presentation);
        const auto embedded = std::exchange(embedded_transform_active, false);
        if (!window || (!layer && !embedded)) return;
        if (std::exchange(source_parked, false)) {
            const auto dpi = GetDpiForWindow(window);
            const auto x = reveal ? embedded_transform_frame.x : MulDiv(anchor_position->x, dpi, 96);
            const auto y = reveal ? embedded_transform_frame.y : MulDiv(anchor_position->y, dpi, 96);
            SetWindowPos(window, nullptr, x, y, 0, 0, transform_position_flags);
        }
        root_snapshot = false;
        if (reveal) restore_transform_focus();
        else embedded_focus = nullptr;
        if (embedded) {
            invalidate_embedded();
            return;
        }
        if (reveal && !IsWindowVisible(window)) {
            ShowWindow(window, SW_SHOWNOACTIVATE);
        }
        if (std::exchange(source_cloaked, false)) {
            const BOOL cloak = FALSE;
            DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
        }
    }

    UINT presentation_dpi() const { return message_dpi ? message_dpi : GetDpiForWindow(window); }

    LRESULT popup_hit_test(LPARAM screen) const {
        POINT point{GET_X_LPARAM(screen), GET_Y_LPARAM(screen)};
        RECT client{};
        if (!ScreenToClient(window, &point) || !GetClientRect(window, &client) || !PtInRect(&client, point))
            return HTNOWHERE;

        const auto dpi = presentation_dpi();
        if (!IsZoomed(window)) {
            const auto padded = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            const auto band_x = std::min((client.right - client.left) / 2,
                static_cast<LONG>(GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + padded));
            const auto band_y = std::min((client.bottom - client.top) / 2,
                static_cast<LONG>(GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + padded));
            const bool left = point.x < client.left + band_x, right = point.x >= client.right - band_x;
            if (point.y < client.top + band_y) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
            if (point.y >= client.bottom - band_y) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
        }
        if (pointer_target(point) != none) return HTCLIENT;
        if (node_hit(point) != none) return HTCLIENT;
        if (point.y < MulDiv(drag_band_dip, dpi, 96)) {
            const auto child = ChildWindowFromPointEx(window, point, CWP_SKIPINVISIBLE);
            if (!child || child == window) return HTCAPTION;
            const auto index = control_index(child);
            // The native Static labels are display-only (no SS_NOTIFY). Text
            // inputs, buttons and selectable text retain client hits.
            if (index != none && def.nodes[index].kind == Kind::Text && !def.nodes[index].selectable) return HTCAPTION;
        }
        return HTCLIENT;
    }

    RECT pixel_box(std::size_t i, float scale, bool scrolled = true) const {
        const auto& b = layout.box(i);
        const auto x = node_geometry.empty() ? 0.0 : node_geometry[i].x;
        const auto y = node_geometry.empty() ? 0.0 : node_geometry[i].y;
        auto round = [scale](double value) { return std::lround(value * scale); };
        RECT result{round(b.x + x), round(b.y + y), round(b.x + b.width + x), round(b.y + b.height + y)};
        if (scrolled && !viewports.empty()) OffsetRect(&result, -scroll_offsets[i].x, -scroll_offsets[i].y);
        return result;
    }

    struct ViewAnchor { std::size_t node = none; LONG edge{}; bool horizontal = false; };
    std::vector<ViewAnchor> take_view_anchors(UINT old_dpi) const {
        const auto scale = static_cast<float>(old_dpi) / 96;
        std::vector<ViewAnchor> anchors;
        anchors.reserve(viewports.size());
        for (auto i : viewports) {
            const auto& state = scrolls[i];
            const auto& options = *def.nodes[i].scroll;
            const bool horizontal = options.axis == ScrollAxis::Horizontal;
            const auto position = horizontal ? state.offset.x : state.offset.y;
            const auto maximum = horizontal ? state.maximum.x : state.maximum.y;
            ViewAnchor anchor{none, 0, horizontal};
            if (state.ready && position > 0 && (!options.follow_end || position < maximum)) {
                const auto origin = pixel_box(i, scale, false);
                LONG best = LONG_MAX;
                for (std::size_t j = i + 1; j < def.nodes.size(); ++j) {
                    if (def.nodes[j].parent != i || !layout.box(j).visible) continue;
                    const auto child = pixel_box(j, scale, false);
                    const auto start = horizontal ? child.left - origin.left : child.top - origin.top;
                    const auto end = horizontal ? child.right - origin.left : child.bottom - origin.top;
                    if (end > position && start < best) { anchor = {j, start - position, horizontal}; best = start; }
                }
            }
            anchors.push_back(anchor);
        }
        return anchors;
    }

    bool scroll_selection(std::size_t i) const {
        for (std::size_t j = i + 1; j < def.nodes.size(); ++j) {
            if (!def.nodes[j].selectable || !controls[j] || !layout.box(j).visible) continue;
            for (auto scope = scroll_parent[j]; scope != none; scope = scroll_parent[scope]) {
                if (scope != i) continue;
                CHARRANGE chosen{};
                SendMessageW(controls[j], EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&chosen));
                if (chosen.cpMin != chosen.cpMax) return true;
                break;
            }
        }
        return false;
    }

    void update_scroll_geometry(float scale, const std::vector<ViewAnchor>& anchors) {
        if (viewports.empty()) return;
        std::fill(scroll_offsets.begin(), scroll_offsets.end(), POINT{});
        const auto dpi = presentation_dpi();
        const auto old_dpi = scroll_geometry_dpi ? scroll_geometry_dpi : dpi;
        const SIZE bars{GetSystemMetricsForDpi(SM_CXVSCROLL, dpi), GetSystemMetricsForDpi(SM_CYHSCROLL, dpi)};
        std::size_t anchor_index = 0;
        for (auto i : viewports) {
            const auto raw = pixel_box(i, scale, false);
            auto& state = scrolls[i];
            const LONG padding = def.nodes[i].appearance.surface
                ? std::lround(def.nodes[i].appearance.surface->padding * scale) : 0;
            POINT extent{0, 0};
            for (std::size_t j = i + 1; j < def.nodes.size(); ++j) {
                if (scroll_parent[j] != i || !layout.box(j).visible) continue;
                const auto content = pixel_box(j, scale, false);
                extent.x = std::max(extent.x, content.right - raw.left + padding);
                extent.y = std::max(extent.y, content.bottom - raw.top + padding);
            }
            const auto parent = scroll_parent[i];
            if (parent != none) {
                scroll_offsets[i] = scroll_offsets[parent];
                scroll_offsets[i].x += scrolls[parent].offset.x;
                scroll_offsets[i].y += scrolls[parent].offset.y;
            }
            const auto outer = pixel_box(i, scale);
            if (old_dpi != dpi) {
                const auto convert = [=](LONG pixels) { return MulDiv(pixels, dpi, old_dpi); };
                state.offset = {convert(state.offset.x), convert(state.offset.y)};
                state.maximum = {convert(state.maximum.x), convert(state.maximum.y)};
            }
            const auto [horizontal, vertical] = state.layout(*def.nodes[i].scroll, outer, extent, bars,
                !def.nodes[i].scroll->follow_end || !scroll_selection(i));
            if (anchor_index < anchors.size()) {
                const auto& anchor = anchors[anchor_index];
                if (anchor.node != none && layout.box(anchor.node).visible) {
                    const auto child = pixel_box(anchor.node, scale, false);
                    const auto edge = MulDiv(anchor.edge, dpi, old_dpi);
                    if (anchor.horizontal) state.offset.x = std::clamp(child.left - raw.left - edge, 0L, state.maximum.x);
                    else state.offset.y = std::clamp(child.top - raw.top - edge, 0L, state.maximum.y);
                }
            }
            ++anchor_index;
            auto bar = [&](HWND& child, bool show, bool is_vertical, RECT rect) {
                if (!show || !layout.box(i).visible) { if (child) ShowWindow(child, SW_HIDE); return; }
                if (parent != none && !IntersectRect(&rect, &rect, &scrolls[parent].area)) {
                    if (child) ShowWindow(child, SW_HIDE);
                    return;
                }
                if (!child) child = CreateWindowExW(0, L"SCROLLBAR", L"", WS_CHILD | WS_CLIPSIBLINGS |
                    (is_vertical ? SBS_VERT : SBS_HORZ), 0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), nullptr);
                if (!child) throw std::runtime_error("cannot mount scroll bar");
                const auto page = std::max(0L, is_vertical ? state.area.bottom - state.area.top : state.area.right - state.area.left);
                const auto limit = is_vertical ? state.maximum.y : state.maximum.x;
                const auto pos = is_vertical ? state.offset.y : state.offset.x;
                SCROLLINFO scroll{sizeof(scroll), SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL,
                    0, std::max(0L, limit + page - 1), static_cast<UINT>(page), pos, 0};
                SetScrollInfo(child, SB_CTL, &scroll, TRUE);
                SetWindowPos(child, HWND_TOP, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
            };
            bar(state.vertical, vertical, true, {state.area.right, outer.top, outer.right, state.area.bottom});
            bar(state.horizontal, horizontal, false, {outer.left, state.area.bottom, state.area.right, outer.bottom});
            if (parent != none) IntersectRect(&state.area, &state.area, &scrolls[parent].area);
        }
        for (std::size_t i = 0; i < controls.size(); ++i) {
            const auto parent = scroll_parent[i];
            if (parent == none) continue;
            scroll_offsets[i] = scroll_offsets[parent];
            scroll_offsets[i].x += scrolls[parent].offset.x;
            scroll_offsets[i].y += scrolls[parent].offset.y;
            scroll_clips[i] = scrolls[parent].area;
        }
        scroll_geometry_dpi = dpi;
    }

    // Scrolling a leaf viewport changes neither layout nor text metrics. Keep
    // the logical positions for search, but leave fully clipped HWNDs parked.
    void scroll_changed(std::size_t index, float scale) {
        if (!node_transforms.empty() || std::any_of(viewports.begin(), viewports.end(),
                [&](std::size_t other) { return scroll_parent[other] == index; })) {
            // Nested bars and transformed layers can change their own bounds.
            position_controls(scale);
            return;
        }
        const auto& state = scrolls[index];
        const POINT offset{scroll_offsets[index].x + state.offset.x, scroll_offsets[index].y + state.offset.y};
        auto& moves = scroll_moves;
        moves.clear();
        for (std::size_t i = index + 1; i < controls.size(); ++i) {
            if (scroll_parent[i] != index) continue;
            const auto child = controls[i];
            if (!child || !layout.box(i).visible) {
                scroll_offsets[i] = offset;
                continue;
            }
            const auto old = pixel_box(i, scale);
            scroll_offsets[i] = offset;
            const auto box = pixel_box(i, scale);
            RECT was{}, now{};
            const bool was_visible = IntersectRect(&was, &state.area, &old) != FALSE;
            const bool now_visible = IntersectRect(&now, &state.area, &box) != FALSE;
            if (!was_visible && !now_visible) continue;
            if (was_visible) OffsetRect(&was, -old.left, -old.top);
            if (now_visible) OffsetRect(&now, -box.left, -box.top);
            if (!EqualRect(&was, &now)) {
                const auto region = CreateRectRgnIndirect(&now);
                if (!region || !SetWindowRgn(child, region, FALSE)) {
                    if (region) DeleteObject(region);
                    throw std::runtime_error("cannot clip scrolling control");
                }
            }
            if (now_visible) moves.push_back({child, box.left, box.top});
        }
        if (!moves.empty()) {
            auto batch = BeginDeferWindowPos(static_cast<int>(moves.size()));
            for (const auto& move : moves) {
                if (!batch) break;
                batch = DeferWindowPos(batch, move.child, nullptr, move.x, move.y, 0, 0,
                    SWP_NOREDRAW | SWP_NOCOPYBITS | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE);
            }
            if (!batch || !EndDeferWindowPos(batch)) throw std::runtime_error("cannot move scrolling controls");
        }
        if (state.vertical) SetScrollPos(state.vertical, SB_CTL, state.offset.y, TRUE);
        if (state.horizontal) SetScrollPos(state.horizontal, SB_CTL, state.offset.x, TRUE);
        if (pointer_capture) {
            double x{}, y{};
            if (!pointer_local(pointer_capture->node, {}, false, x, y)) cancel_pointer();
        }
        if (!IsRectEmpty(&state.area))
            RedrawWindow(window, &state.area, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW |
                         (paints_client() ? RDW_NOERASE : RDW_ERASE));
        invalidate_embedded();
    }

    bool route_scroll(HWND source, UINT msg, WPARAM w, LPARAM l) {
        if (viewports.empty() || root_snapshot) return false;
        const auto scale = static_cast<float>(presentation_dpi()) / 96;
        const auto line = MulDiv(20, presentation_dpi(), 96);
        if (msg == WM_VSCROLL || msg == WM_HSCROLL) {
            const auto bar = reinterpret_cast<HWND>(l);
            const bool vertical = msg == WM_VSCROLL;
            if (!bar) return false;
            for (auto i : viewports) {
                auto& state = scrolls[i];
                if (bar != (vertical ? state.vertical : state.horizontal)) continue;
                const auto page = vertical ? state.area.bottom - state.area.top : state.area.right - state.area.left;
                if (ScrollViewport::scroll(bar, LOWORD(w), vertical ? state.offset.y : state.offset.x,
                    vertical ? state.maximum.y : state.maximum.x, page, line)) scroll_changed(i, scale);
                return true;
            }
            return false;
        }
        if (msg != WM_MOUSEWHEEL && msg != WM_MOUSEHWHEEL) return false;
        POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(window, &point);
        const auto index = control_index(source);
        auto deepest = index != none ? scroll_parent[index] : none;
        if (deepest == none) {
            for (auto i : viewports) if (layout.box(i).visible && PtInRect(&scrolls[i].area, point)) deepest = i;
        }
        for (auto i = deepest; i != none; i = scroll_parent[i]) {
            auto& state = scrolls[i];
            const bool horizontal = msg == WM_MOUSEHWHEEL || (LOWORD(w) & MK_SHIFT) || state.maximum.y == 0;
            auto& offset = horizontal ? state.offset.x : state.offset.y;
            const auto max = horizontal ? state.maximum.x : state.maximum.y;
            const auto direction = msg == WM_MOUSEHWHEEL ? 1 : -1;
            const auto target = std::clamp(offset + direction * GET_WHEEL_DELTA_WPARAM(w) * line * 3 / WHEEL_DELTA, 0L, max);
            if (offset == target) continue;
            offset = target;
            scroll_changed(i, scale);
            return true;
        }
        return false;
    }

    std::size_t node_layer(std::size_t i) const noexcept {
        return node_geometry.empty() ? none : node_geometry[i].layer;
    }

    void update_node_geometry(float scale) {
        node_layers.clear();
        if (node_transforms.empty()) return;
        node_geometry.resize(def.nodes.size());
        for (std::size_t i = 1; i < def.nodes.size(); ++i) {
            const auto& node = def.nodes[i];
            auto& state = node_transforms[i];
            const auto& b = layout.box(i);
            auto& g = node_geometry[i];
            g = node_geometry[node.parent];
            const auto inherited = g.snapshot;
            const bool freeze = state.animating && node.transform_mode == TransformMode::Snapshot;
            g.snapshot = inherited == none && freeze ? i : inherited;
            if (state.frozen_by != g.snapshot) {
                state.frozen_by = g.snapshot;
                state.frozen = state.value;
                state.frozen_pixels.reset();
            }
            const auto& t = inherited == none ? state.value : state.frozen;
            g.x += t.x;
            g.y += t.y;
            if (!b.visible) continue;
            if (node_off_axis(t) || g.snapshot == i) {
                const auto local = NodeAffine::around((b.x + g.x + b.width / 2.0) * scale,
                    (b.y + g.y + b.height / 2.0) * scale, t);
                const auto affine = g.layer == none ? local : node_layers[g.layer].affine.then_local(local);
                const auto in_snapshot = inherited == none ? NodeAffine{} :
                    node_layers[g.layer].in_snapshot.then_local(local);
                g.layer = node_layers.size();
                node_layers.push_back({affine, in_snapshot, {}, i, g.snapshot});
            }
            if (g.layer == none || (!controls[i] && !node.appearance.surface)) continue;
            auto box = pixel_box(i, scale);
            if (IsRectEmpty(&box)) continue;
            if (node.appearance.surface && node.appearance.surface->shadow) {
                const auto& shadow = *node.appearance.surface->shadow;
                const auto blur = static_cast<LONG>(std::ceil(shadow.blur * scale)) + 1;
                auto extent = box;
                OffsetRect(&extent, std::lround(shadow.offset_x * scale), std::lround(shadow.offset_y * scale));
                InflateRect(&extent, blur, blur);
                UnionRect(&box, &box, &extent);
            }
            auto& bounds = node_layers[g.layer].source;
            UnionRect(&bounds, &bounds, &box);
        }
        for (const auto& layer : node_layers)
            if (layer.source.right - layer.source.left > 4096 || layer.source.bottom - layer.source.top > 4096)
                throw std::invalid_argument("node transform subtree exceeds 4096-pixel source extent");
    }

    bool paints_client() const noexcept { return !surfaces.empty() || !node_layers.empty(); }

    bool pointer_local(std::size_t i, POINT root, bool inside, double& x, double& y) const {
        if (root_snapshot || !layout.box(i).visible ||
            (!node_geometry.empty() && node_geometry[i].snapshot != none) ||
            (controls[i] && !IsWindowEnabled(controls[i]))) return false;
        if (inside && scroll_clips[i] && !PtInRect(&*scroll_clips[i], root)) return false;
        double u = root.x, v = root.y;
        if (const auto layer = node_layer(i); layer != none) {
            const auto& m = node_layers[layer].affine;
            const auto det = m.a * m.d - m.b * m.c;
            if (std::abs(det) < 1e-15) return false;
            u = (m.d * (root.x - m.x) - m.c * (root.y - m.y)) / det;
            v = (m.a * (root.y - m.y) - m.b * (root.x - m.x)) / det;
        }
        const auto scale = presentation_dpi() / 96.0;
        const auto rect = pixel_box(i, static_cast<float>(scale));
        if (IsRectEmpty(&rect)) return false;
        x = (u - rect.left) / scale;
        y = (v - rect.top) / scale;
        return !inside || (u >= rect.left && u < rect.right && v >= rect.top && v < rect.bottom);
    }

    std::size_t pointer_target(POINT root) const {
        if (!pointer_sink || root_snapshot) return none;
        RECT client{};
        if (!GetClientRect(window, &client) || !PtInRect(&client, root)) return none;
        for (std::size_t i = def.nodes.size(); i-- > 0;) {
            const auto& node = def.nodes[i];
            if (!node.local_pointer && !node.focusable()) continue;
            double x{}, y{};
            if (pointer_local(i, root, true, x, y)) return node.local_pointer ? i : none;
        }
        return none;
    }

    void emit_pointer(std::size_t node, LocalPointer event) noexcept {
        // Dynamic children can reallocate the definition; never retain a view into it.
        if (!pointer_sink || node >= def.nodes.size()) return;
        event.node = def.nodes[node].id;
        try { pointer_sink(event); } catch (...) { fail(); }
    }

    void end_pointer(PointerPhase phase) noexcept {
        if (!pointer_capture) return;
        auto captured = *pointer_capture;
        pointer_capture.reset(); // ReleaseCapture can synchronously send WM_CAPTURECHANGED.
        if (GetCapture() == captured.owner) ReleaseCapture();
        captured.last.phase = phase;
        emit_pointer(captured.node, captured.last);
    }

    void cancel_pointer() noexcept { end_pointer(PointerPhase::Cancel); }

    // Only an accepted primary press owns capture. The native EDIT/button
    // routing still runs for unclaimed presses, even inside an opted container.
    bool route_local_pointer(HWND input, UINT msg, WPARAM w, LPARAM l) noexcept {
        if (!pointer_sink) return false;
        if (msg == WM_CANCELMODE || msg == WM_CAPTURECHANGED) {
            if (pointer_capture && (msg == WM_CANCELMODE || input == pointer_capture->owner)) cancel_pointer();
            return false;
        }
        if (msg != WM_LBUTTONDOWN && msg != WM_LBUTTONDBLCLK && msg != WM_MOUSEMOVE && msg != WM_LBUTTONUP)
            return false;
        const bool press = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK;
        if (!pointer_capture && !press) return false;
        if (pointer_capture && input != pointer_capture->owner) return false;
        POINT client{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        POINT screen = client;
        ClientToScreen(input, &screen);
        POINT root = client;
        if (transformed_live()) {
            root = screen;
            if (embedded_repaint) ScreenToClient(GetParent(window), &root);
            root = source_point(nullptr, root, false);
        } else MapWindowPoints(input, window, &root, 1);
        if (press) {
            if (pointer_capture) return true;
            const auto hit = pointer_target(root);
            if (hit == none) return false;
            double x{}, y{};
            if (!pointer_local(hit, root, true, x, y)) return false;
            // Keep focus on any existing editor; acquire only pointer capture.
            SetCapture(input);
            if (GetCapture() != input) return false;
            pointer_capture = PointerCapture{hit, input, screen, presentation_dpi() / 96.0,
                {{}, PointerPhase::Press, x, y, 0, 0}};
            emit_pointer(hit, pointer_capture->last);
            return true;
        }
        auto& captured = *pointer_capture;
        if (GetCapture() != captured.owner || (msg == WM_MOUSEMOVE && !(w & MK_LBUTTON)) ||
            !pointer_local(captured.node, root, false, captured.last.x, captured.last.y)) {
            cancel_pointer();
            return true;
        }
        captured.last.dx = (screen.x - captured.origin.x) / captured.dpi_scale;
        captured.last.dy = (screen.y - captured.origin.y) / captured.dpi_scale;
        if (msg == WM_LBUTTONUP) end_pointer(PointerPhase::Release);
        else {
            captured.last.phase = PointerPhase::Move;
            emit_pointer(captured.node, captured.last);
        }
        return true;
    }

    bool node_local_point(std::size_t i, POINT& p) const {
        const auto layer = node_layer(i);
        if (layer == none || node_geometry[i].snapshot != none) return false;
        const auto& m = node_layers[layer].affine;
        const auto det = m.a * m.d - m.b * m.c;
        if (std::abs(det) < 1e-15) return false;
        const double x = p.x - m.x, y = p.y - m.y;
        const double px = (m.d * x - m.c * y) / det, py = (m.a * y - m.b * x) / det;
        if (std::max(std::abs(px), std::abs(py)) > 1e8) return false;
        p = {std::lround(px), std::lround(py)};
        MapWindowPoints(window, controls[i], &p, 1);
        return true;
    }

    std::size_t node_hit(POINT point) const {
        if (node_layers.empty()) return none;
        for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            const auto i = control_index(child);
            if (i == none || !IsWindowEnabled(child) || !layout.box(i).visible || !def.nodes[i].focusable()) continue;
            auto local = point;
            RECT client{};
            if (node_local_point(i, local) && GetClientRect(child, &client) && PtInRect(&client, local)) return i;
        }
        return none;
    }

    static bool node_mouse(UINT msg) noexcept {
        return msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST;
    }

    static bool node_wheel(UINT msg) noexcept { return msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL; }

    std::optional<LRESULT> route_node_mouse(UINT msg, WPARAM w, LPARAM l) {
        if (!node_mouse(msg) || node_layers.empty() || node_forwarding) return {};
        POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (node_wheel(msg)) ScreenToClient(window, &point);
        const auto i = node_hit(point);
        if (i == none || !node_local_point(i, point)) return {};
        auto child = controls[i];
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) {
            if (GetFocus() != child) SetFocus(child);
        }
        if (node_wheel(msg)) ClientToScreen(child, &point);
        node_forwarding = true;
        struct Reset { bool& value; ~Reset() { value = false; } } reset{node_forwarding};
        const auto result = SendMessageW(child, msg, w, MAKELPARAM(point.x, point.y));
        InvalidateRect(window, nullptr, FALSE);
        invalidate_embedded();
        return result;
    }

    void project_ime(std::size_t i) const {
        const auto layer = node_layer(i);
        if (layer == none || node_geometry[i].snapshot != none || !composing[i]) return;
        const auto edit = controls[i];
        POINT caret{};
        if (GetFocus() != edit || !GetCaretPos(&caret)) return;
        MapWindowPoints(edit, window, &caret, 1);
        const auto& m = node_layers[layer].affine;
        POINT visual{std::lround(m.a * caret.x + m.c * caret.y + m.x),
                     std::lround(m.b * caret.x + m.d * caret.y + m.y)};
        MapWindowPoints(window, edit, &visual, 1);
        if (transformed_live()) {
            visual = display_point(edit, visual);
            ScreenToClient(edit, &visual);
        }
        if (const auto context = ImmGetContext(edit)) {
            COMPOSITIONFORM composition{CFS_POINT, visual, {}};
            CANDIDATEFORM candidate{0, CFS_CANDIDATEPOS, visual, {}};
            ImmSetCompositionWindow(context, &composition);
            ImmSetCandidateWindow(context, &candidate);
            ImmReleaseContext(edit, context);
        }
    }

    void paint_node_source(NodePixels& bitmap, const RECT& source, std::size_t layer, std::uint32_t matte) {
        const RECT local{0, 0, bitmap.width(), bitmap.height()};
        if (surfaces.empty()) {
            FillRect(bitmap.dc, &local, static_cast<HBRUSH>(GetStockObject(matte ? WHITE_BRUSH : BLACK_BRUSH)));
        } else {
            paint_surfaces(bitmap.dc, local, {source.left, source.top}, none, 0, layer, matte);
        }
        const auto dc = bitmap.dc;
        const auto target = reinterpret_cast<WPARAM>(dc);
        auto child = GetWindow(window, GW_CHILD);
        for (child = child ? GetWindow(child, GW_HWNDLAST) : nullptr; child; child = GetWindow(child, GW_HWNDPREV)) {
            const auto i = control_index(child);
            if (i == none || node_layer(i) != layer || !layout.box(i).visible) continue;
            RECT area{};
            if (!GetClientRect(child, &area) || IsRectEmpty(&area)) continue;
            const int saved = SaveDC(dc);
            if (!saved) throw std::runtime_error("cannot clip native node raster");
            struct Reset { HDC dc; int saved; ~Reset() { RestoreDC(dc, saved); } } reset{dc, saved};
            POINT offset{};
            MapWindowPoints(child, window, &offset, 1);
            SetViewportOrgEx(dc, offset.x - source.left, offset.y - source.top, nullptr);
            IntersectClipRect(dc, area.left, area.top, area.right, area.bottom);
            if (scroll_clips[i]) {
                auto clipped = *scroll_clips[i];
                OffsetRect(&clipped, -offset.x, -offset.y);
                if (IntersectClipRect(dc, clipped.left, clipped.top, clipped.right, clipped.bottom) == NULLREGION) continue;
            }
            const auto& node = def.nodes[i];
            if (node.kind == Kind::Text && !node.selectable) {
                paint_caption(i, dc, area, DT_LEFT | DT_WORDBREAK);
            } else if (node.kind == Kind::Button && node.appearance.surface) {
                const auto inset = static_cast<int>(std::lround(node.appearance.surface->padding * presentation_dpi() / 96.0));
                InflateRect(&area, -inset, -inset);
                paint_caption(i, dc, area, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
            } else if (node.selectable) {
                SendMessageW(child, WM_PAINT, target, 0);
                SendMessageW(child, WM_PRINTCLIENT, target, PRF_CLIENT);
            } else if (node.kind == Kind::TextInput && edit_surface(i) == none) {
                FillRect(dc, &area, GetSysColorBrush(COLOR_WINDOW));
                SendMessageW(child, WM_PAINT, target, 0);
            } else {
                SendMessageW(child, WM_PRINT, target, PRF_CLIENT | PRF_ERASEBKGND);
            }
        }
        GUITHREADINFO gui{sizeof(gui)};
        if (GetGUIThreadInfo(GetCurrentThreadId(), &gui) && (gui.flags & GUI_CARETBLINKING)) {
            const auto i = control_index(gui.hwndCaret);
            if (i != none && node_layer(i) == layer) {
                MapWindowPoints(gui.hwndCaret, window, reinterpret_cast<POINT*>(&gui.rcCaret), 2);
                OffsetRect(&gui.rcCaret, -source.left, -source.top);
                FillRect(dc, &gui.rcCaret, GetSysColorBrush(COLOR_WINDOWTEXT));
            }
        }
    }

    void raster_node_layer(std::size_t i) {
        const auto& source = node_layers[i].source;
        const auto w = source.right - source.left, h = source.bottom - source.top;
        if (!node_dark || node_dark->width() != w || node_dark->height() != h)
            node_dark = std::make_unique<NodePixels>(w, h);
        if (!node_light || node_light->width() != w || node_light->height() != h)
            node_light = std::make_unique<NodePixels>(w, h);
        paint_node_source(*node_dark, source, i, 0);
        paint_node_source(*node_light, source, i, 0xffffff);
        GdiFlush();
        node_dark->premultiply(*node_light);
    }

    POINT node_pivot(std::size_t owner) const {
        const auto& g = node_geometry[owner];
        const auto scale = presentation_dpi() / 96.0;
        return {std::lround(g.x * scale), std::lround(g.y * scale)};
    }

    void capture_node_snapshots() {
        for (std::size_t i = 0; i < node_layers.size(); ++i) {
            const auto& layer = node_layers[i];
            if (layer.snapshot != layer.owner) continue;
            auto& cache = node_transforms[layer.owner];
            if (cache.frozen_pixels) continue;
            RECT source = layer.source;
            bool nested = false;
            for (const auto& descendant : node_layers) {
                if (descendant.snapshot != layer.owner || descendant.owner == layer.owner ||
                    IsRectEmpty(&descendant.source)) continue;
                const auto extent = descendant.in_snapshot.snapshot_bounds(descendant.source);
                UnionRect(&source, &source, &extent);
                nested = true;
            }
            if (IsRectEmpty(&source)) continue;
            const auto w = source.right - source.left, h = source.bottom - source.top;
            if (w > 4096 || h > 4096)
                throw std::invalid_argument("node snapshot subtree exceeds 4096-pixel source extent");
            if (!nested) {
                raster_node_layer(i);
                cache.frozen_pixels = std::move(node_dark);
            } else {
                if (!node_output) node_output = std::make_unique<NodePixels>(256, 64);
                auto pixels = std::make_unique<NodePixels>(w, h);
                std::fill_n(pixels->data, static_cast<std::size_t>(w) * h, 0);
                for (std::size_t j = i; j < node_layers.size(); ++j) {
                    const auto& part = node_layers[j];
                    if (part.snapshot != layer.owner || IsRectEmpty(&part.source)) continue;
                    raster_node_layer(j);
                    NodePixels::draw(*node_output, pixels->dc, {source.left, source.top}, source,
                                     part.source, part.in_snapshot, *node_dark);
                }
                GdiFlush();
                cache.frozen_pixels = std::move(pixels);
            }
            cache.frozen_source = source;
            cache.frozen_pivot = node_pivot(layer.owner);
        }
    }

    void paint_client(HDC dc, RECT area) {
        if (!dc || !paints_client()) return;
        if (surfaces.empty()) FillRect(dc, &area, GetSysColorBrush(COLOR_WINDOW));
        else paint_surfaces(dc, area);
        if (node_layers.empty()) return;
        RECT clip{};
        if (GetClipBox(dc, &clip) == NULLREGION || !IntersectRect(&clip, &clip, &area)) return;
        if (!node_output) node_output = std::make_unique<NodePixels>(256, 64);
        for (std::size_t i = 0; i < node_layers.size(); ++i) {
            const auto& layer = node_layers[i];
            if (layer.snapshot != none && layer.snapshot != layer.owner) continue;
            auto& cache = node_transforms[layer.owner];
            const auto pivot = node_pivot(layer.owner);
            if (cache.frozen_pixels) {
                RECT located = cache.frozen_source;
                OffsetRect(&located, pivot.x - cache.frozen_pivot.x, pivot.y - cache.frozen_pivot.y);
                NodePixels::draw(*node_output, dc, {}, clip, located, layer.affine, *cache.frozen_pixels);
                continue;
            }
            if (IsRectEmpty(&layer.source)) continue;
            raster_node_layer(i);
            NodePixels::draw(*node_output, dc, {}, clip, layer.source, layer.affine, *node_dark);
        }
    }

    bool styled_label(std::size_t i) const {
        if (surfaces.empty() || def.nodes[i].kind != Kind::Text || def.nodes[i].selectable) return false;
        for (auto n = def.nodes[i].parent; n != none; n = def.nodes[n].parent) {
            if (def.nodes[n].appearance.surface) return true;
        }
        return false;
    }

    void invalidate_focus(std::size_t i) const {
        if (surfaces.empty() || !mounted) return;
        const float scale = static_cast<float>(presentation_dpi()) / 96;
        for (auto n = i; n != none; n = def.nodes[n].parent) {
            const auto& s = def.nodes[n].appearance.surface;
            if (!s || !s->focus_border) continue;
            const auto rect = pixel_box(n, scale);
            RedrawWindow(window, &rect, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE);
        }
    }

    void paint_surfaces(HDC dc, RECT local, POINT origin = {}, std::size_t button = none, UINT state = 0,
                        std::size_t layer = none, std::optional<std::uint32_t> matte = {}) {
        RECT clip{}, dirty{};
        if (!GetClipBox(dc, &clip) || !IntersectRect(&dirty, &local, &clip)) return;
        OffsetRect(&dirty, origin.x, origin.y);
        const auto base = matte.value_or(packed_rgb(GetSysColor(COLOR_WINDOW)));
        const float scale = static_cast<float>(presentation_dpi()) / 96;
        const auto focus = control_index(GetFocus());
        struct Patch { RECT area; Frame frame; };
        std::map<std::size_t, Patch> canvas_patches;
        if (canvas_node_painter) {
            RECT viewport{};
            GetClientRect(window, &viewport);
            const auto rect = [](RECT r) -> CanvasRect {
                return {static_cast<int>(r.left),static_cast<int>(r.top),static_cast<int>(r.right-r.left),static_cast<int>(r.bottom-r.top)};
            };
            for (auto i : surfaces) {
                if (!layout.box(i).visible || node_layer(i) != layer) continue;
                const auto box = pixel_box(i, scale);
                RECT area{};
                if (!IntersectRect(&area, &dirty, &viewport) || !IntersectRect(&area, &area, &box) ||
                    (scroll_clips[i] && !IntersectRect(&area, &area, &*scroll_clips[i]))) continue;
                const auto color = def.nodes[i].appearance.surface->background.value_or(0xffffff);
                auto patch = canvas_node_painter({def.nodes[i].id,rect(box),rect(area),
                    static_cast<int>(viewport.right),static_cast<int>(viewport.bottom),
                    {float(color >> 16 & 255)/255,float(color >> 8 & 255)/255,float(color & 255)/255,1}});
                if (patch) {
                    if (patch->width != area.right-area.left || patch->height != area.bottom-area.top ||
                        patch->pixels.size()!=std::size_t(patch->width)*patch->height)
                        throw std::logic_error("canvas node painter returned invalid raster extent");
                    canvas_patches.emplace(i,Patch{area,std::move(*patch)});
                }
            }
        }
        for (LONG y = dirty.top; y < dirty.bottom; y += SurfaceTile::height) {
            for (LONG x = dirty.left; x < dirty.right; x += SurfaceTile::width) {
                const SurfaceTile tile{{x, y, std::min(x + SurfaceTile::width, dirty.right),
                    std::min(y + SurfaceTile::height, dirty.bottom)}, surface_pixels.data()};
                const auto height = tile.bounds.bottom - y;
                std::fill_n(tile.pixels, tile.pitch() * height, base);
                for (auto i : surfaces) {
                    if (!layout.box(i).visible || node_layer(i) != layer) continue;
                    const auto bounds = pixel_box(i, scale);
                    if (IsRectEmpty(&bounds)) continue;
                    const auto& style = *def.nodes[i].appearance.surface;
                    auto fill = style.background;
                    if (layer != none && def.nodes[i].kind == Kind::Button && !fill)
                        fill = packed_rgb(GetSysColor(COLOR_BTNFACE));
                    bool focused = false;
                    if (style.focus_border) {
                        for (auto n = focus; n != none; n = def.nodes[n].parent) {
                            if (n == i) { focused = true; break; }
                        }
                    }
                    if (i == button) {
                        focused = (state & ODS_FOCUS) != 0;
                        if (!fill) fill = packed_rgb(GetSysColor(COLOR_BTNFACE));
                        if (state & ODS_DISABLED)
                            fill = style.disabled_background ? *style.disabled_background : blend_rgb(*fill, base, 0.45f);
                        else if (state & ODS_SELECTED)
                            fill = style.pressed_background ? *style.pressed_background : blend_rgb(*fill, 0x000000, 0.15f);
                        else if ((state & ODS_HOTLIGHT) || hovered_button == controls[i])
                            fill = style.hover_background ? *style.hover_background : blend_rgb(*fill, 0xffffff, 0.10f);
                    }
                    tile.paint(style, bounds, scale, focused, fill, scroll_clips[i] ? &*scroll_clips[i] : nullptr);
                    if (const auto it=canvas_patches.find(i);it!=canvas_patches.end()) {
                        RECT area{};
                        if (!IntersectRect(&area,&tile.bounds,&it->second.area)) continue;
                        const auto& patch=it->second;
                        for (LONG py=area.top;py<area.bottom;++py) {
                            const auto* src=patch.frame.pixels.data()+std::size_t(py-patch.area.top)*patch.frame.width+
                                (area.left-patch.area.left);
                            auto* dst=tile.pixels+std::size_t(py-tile.bounds.top)*tile.pitch()+(area.left-tile.bounds.left);
                            for (LONG px=area.left;px<area.right;++px,++src,++dst) {
                                const auto p=canvas_over(*src,{static_cast<std::uint8_t>(*dst),
                                    static_cast<std::uint8_t>(*dst>>8),static_cast<std::uint8_t>(*dst>>16),255});
                                *dst=std::uint32_t(p.r)<<16 | std::uint32_t(p.g)<<8 | p.b;
                            }
                        }
                    }
                }
                BITMAPINFO bitmap{};
                bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bitmap.bmiHeader.biWidth = tile.pitch();
                bitmap.bmiHeader.biHeight = -height;
                bitmap.bmiHeader.biPlanes = 1;
                bitmap.bmiHeader.biBitCount = 32;
                bitmap.bmiHeader.biCompression = BI_RGB;
                SetDIBitsToDevice(dc, x - origin.x, y - origin.y, static_cast<DWORD>(tile.pitch()),
                    static_cast<DWORD>(height), 0, 0, 0, static_cast<UINT>(height), tile.pixels, &bitmap, DIB_RGB_COLORS);
            }
        }
    }

    void paint_caption(std::size_t i, HDC dc, RECT rect, UINT flags, bool disabled = false) const {
        const auto child = controls[i];
        const int length = GetWindowTextLengthW(child);
        if (!length || IsRectEmpty(&rect)) return;
        wchar_t short_text[128];
        std::wstring long_text;
        auto text = short_text;
        if (length >= 128) {
            long_text.resize(static_cast<std::size_t>(length) + 1);
            text = long_text.data();
        }
        const auto count = GetWindowTextW(child, text, length + 1);
        const int saved = SaveDC(dc);
        if (!saved) return;
        if (fonts[i]) SelectObject(dc, fonts[i]);
        SetBkMode(dc, TRANSPARENT);
        const auto color = def.nodes[i].appearance.color;
        SetTextColor(dc, disabled ? GetSysColor(COLOR_GRAYTEXT) :
            color ? gdi_color(*color) : GetSysColor(def.nodes[i].kind == Kind::Button ? COLOR_BTNTEXT : COLOR_WINDOWTEXT));
        DrawTextW(dc, text, count, &rect, flags | DT_NOPREFIX);
        RestoreDC(dc, saved);
    }

    void paint_label(std::size_t i, HDC dc) {
        RECT client{};
        GetClientRect(controls[i], &client);
        POINT origin{};
        MapWindowPoints(controls[i], window, &origin, 1);
        paint_surfaces(dc, client, origin);
        paint_caption(i, dc, client, DT_LEFT | DT_WORDBREAK);
    }

    void paint_button(std::size_t i, const DRAWITEMSTRUCT& item) {
        POINT origin{};
        MapWindowPoints(item.hwndItem, window, &origin, 1);
        paint_surfaces(item.hDC, item.rcItem, origin, i, item.itemState);
        const auto& s = *def.nodes[i].appearance.surface;
        auto rect = item.rcItem;
        const auto dpi = presentation_dpi();
        const auto inset = static_cast<int>(std::lround(s.padding * static_cast<float>(dpi) / 96));
        InflateRect(&rect, -inset, -inset);
        paint_caption(i, item.hDC, rect, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS,
                      (item.itemState & ODS_DISABLED) != 0);
        if ((item.itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS && !s.focus_border) {
            rect = item.rcItem;
            const auto gap = std::max(2, MulDiv(3, dpi, 96));
            InflateRect(&rect, -gap, -gap);
            if (!IsRectEmpty(&rect)) DrawFocusRect(item.hDC, &rect);
        }
    }

    LRESULT edit_background(std::size_t i, HDC dc) {
        const auto surface = edit_surface(i);
        if (surface == none) return 0;
        auto& brush = surface_brushes[surface];
        const auto color = gdi_color(*def.nodes[surface].appearance.surface->background);
        if (!brush) {
            brush = CreateSolidBrush(color);
            if (!brush) throw std::runtime_error("cannot allocate StyleBox brush");
        }
        SetBkColor(dc, color);
        if (const auto fg = def.nodes[i].appearance.color) SetTextColor(dc, gdi_color(*fg));
        return reinterpret_cast<LRESULT>(brush);
    }


    std::size_t edit_surface(std::size_t i) const {
        for (auto n = def.nodes[i].parent; n != none; n = def.nodes[n].parent) {
            const auto& surface = def.nodes[n].appearance.surface;
            if (surface && surface->background) return n;
        }
        return none;
    }

    std::size_t control_index(HWND control) const {
        if (!control || GetParent(control) != window) return none;
        const int number = GetDlgCtrlID(control) - first_control;
        if (number < 0) return none;
        if (static_cast<std::size_t>(number) < controls.size() && controls[number] == control)
            return static_cast<std::size_t>(number);
        const auto found = std::find(controls.begin(), controls.end(), control);
        return found == controls.end() ? none : static_cast<std::size_t>(found - controls.begin());
    }

    void fail() noexcept {
        if (!failure) failure = std::current_exception();
        if (window && mounted) PostMessageW(window, WM_CLOSE, 0, 0);
    }

    bool active_composition() const {
        return std::find(composing.begin(), composing.end(), true) != composing.end();
    }

    void end_composition(std::size_t i, HWND control) {
        if (!composing[i]) return;
        auto context = ImmGetContext(control);
        if (context) {
            ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(control, context);
        }
        composing[i] = false;
    }


    void paint_cue(std::size_t i, HDC dc) const {
        auto edit = controls[i];
        if (!dc || cues[i].empty() || composing[i] || GetWindowTextLengthW(edit) != 0) return;
        RECT rect{};
        SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&rect));
        const int saved = SaveDC(dc);
        if (!saved) return;
        if (fonts[i]) SelectObject(dc, fonts[i]);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        DrawTextW(dc, cues[i].c_str(), static_cast<int>(cues[i].size()), &rect,
                  DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        RestoreDC(dc, saved);
    }

    static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l,
                                       UINT_PTR key, DWORD_PTR ref) noexcept {
        auto& self = *reinterpret_cast<Panel*>(ref);
        const auto i = static_cast<std::size_t>(key - 1);
        try {
            if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, child_proc, key);
            if (self.controls[i] != hwnd) return DefSubclassProc(hwnd, msg, w, l);
            const auto& node = self.def.nodes[i];
            if (!self.sending_pointer && !self.node_forwarding &&
                (self.pointer_capture || (node.local_pointer && !self.transformed_live())) &&
                self.route_local_pointer(hwnd, msg, w, l)) return 0;
            const bool frozen = !self.node_geometry.empty() && self.node_geometry[i].snapshot != none;
            if ((self.root_snapshot || frozen) && ((msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
                msg == WM_IME_CHAR || node_mouse(msg))) return 0;
            // Owner-draw buttons do not consistently receive ODS_HOTLIGHT.
            if (node.kind == Kind::Button && node.appearance.surface && node.appearance.surface->hover_background) {
                if (msg == WM_MOUSEMOVE && self.hovered_button != hwnd) {
                    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
                    if (TrackMouseEvent(&track)) {
                        const auto previous = std::exchange(self.hovered_button, hwnd);
                        if (previous) InvalidateRect(previous, nullptr, FALSE);
                        InvalidateRect(hwnd, nullptr, FALSE);
                        self.invalidate_embedded();
                    }
                } else if (self.hovered_button == hwnd && (msg == WM_MOUSELEAVE || msg == WM_CANCELMODE ||
                           (msg == WM_SHOWWINDOW && !w) || (msg == WM_ENABLE && !w))) {
                    self.hovered_button = nullptr;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    self.invalidate_embedded();
                }
            }
            if (node.selectable && !self.selection_write &&
                (msg == EM_SETSEL || msg == EM_EXSETSEL || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK ||
                 (msg == WM_MOUSEMOVE && (w & MK_LBUTTON)) ||
                 (msg == WM_KEYDOWN && ((w >= VK_PRIOR && w <= VK_DOWN) ||
                                      (w == 'A' && (GetKeyState(VK_CONTROL) & 0x8000))))))
                self.selection_owners.erase(i);
            if (!self.node_forwarding && !self.transformed_live() && self.route_scroll(hwnd, msg, w, l)) return 0;
            if (node_mouse(msg) && !self.sending_pointer && !self.node_forwarding &&
                self.transformed_live() && GetCapture() == hwnd) {
                const bool wheel = node_wheel(msg);
                POINT physical{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
                if (!wheel) ClientToScreen(hwnd, &physical);
                if (self.embedded_repaint) ScreenToClient(GetParent(self.window), &physical);
                POINT local = self.source_point(nullptr, physical, false);
                const bool nested = self.node_layer(i) != none && self.node_local_point(i, local);
                if (!nested) MapWindowPoints(self.window, hwnd, &local, 1);
                if (wheel) ClientToScreen(hwnd, &local);
                const bool old = std::exchange(self.sending_pointer, true);
                struct RestorePointer { bool& target; bool value; ~RestorePointer() { target = value; } } reset{self.sending_pointer, old};
                return SendMessageW(hwnd, msg, w, MAKELPARAM(local.x, local.y));
            }
            if (node_mouse(msg) && !self.sending_pointer && !self.node_forwarding && self.node_layer(i) != none && GetCapture() == hwnd) {
                POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
                if (node_wheel(msg)) ScreenToClient(self.window, &point);
                else MapWindowPoints(hwnd, self.window, &point, 1);
                if (self.node_local_point(i, point)) {
                    if (node_wheel(msg)) ClientToScreen(hwnd, &point);
                    l = MAKELPARAM(std::clamp(point.x, -32768L, 32767L), std::clamp(point.y, -32768L, 32767L));
                }
            }
            struct Notice {
                Panel& panel;
                UINT message;
                WPARAM value;
                HWND control;
                ~Notice() {
                    if (message == WM_IME_STARTCOMPOSITION || message == WM_IME_COMPOSITION) {
                        const auto index = panel.control_index(control);
                        if (index != none && panel.node_layer(index) != none) panel.project_ime(index);
                        else panel.sync_ime(control);
                    }
                    switch (message) {
                    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_CHAR: case WM_KEYDOWN: case WM_KEYUP:
                    case WM_SETTEXT: case EM_SETSEL: case WM_IME_STARTCOMPOSITION: case WM_IME_ENDCOMPOSITION:
                    case WM_IME_COMPOSITION: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
                    case WM_MOUSEWHEEL: case WM_VSCROLL: case WM_HSCROLL: case WM_CUT: case WM_PASTE:
                    case WM_CLEAR: case WM_UNDO:
                        if (!panel.node_layers.empty()) InvalidateRect(panel.window, nullptr, FALSE);
                        panel.invalidate_embedded();
                        break;
                    case WM_MOUSEMOVE:
                        if (value & MK_LBUTTON) {
                            if (!panel.node_layers.empty()) InvalidateRect(panel.window, nullptr, FALSE);
                            panel.invalidate_embedded();
                        }
                        break;
                    }
                }
            } notify{self, msg, w, hwnd};
            if (node.kind == Kind::Text && self.styled_label(i)) {
                if (msg == WM_ERASEBKGND) return TRUE;
                if (msg == WM_PRINTCLIENT) {
                    self.paint_label(i, reinterpret_cast<HDC>(w));
                    return 0;
                }
                if (msg == WM_PAINT) {
                    PAINTSTRUCT ps{};
                    if (auto dc = BeginPaint(hwnd, &ps)) {
                        struct End { HWND hwnd; PAINTSTRUCT& ps; ~End() { EndPaint(hwnd, &ps); } } end{hwnd, ps};
                        self.paint_label(i, dc);
                    }
                    return 0;
                }
                return DefSubclassProc(hwnd, msg, w, l);
            }
            if (node.kind == Kind::TextInput && (msg == WM_PRINTCLIENT ||
                (msg == WM_PRINT && (l & PRF_CLIENT) && (!(l & PRF_CHECKVISIBLE) || IsWindowVisible(hwnd))))) {
                const auto dc = reinterpret_cast<HDC>(w);
                if (const auto brush = self.edit_background(i, dc)) {
                    // Native EDIT otherwise skips its erase/paint on some offscreen
                    // client captures. It accepts a target HDC as WM_PAINT wParam.
                    RECT client{};
                    GetClientRect(hwnd, &client);
                    FillRect(dc, &client, reinterpret_cast<HBRUSH>(brush));
                    const auto result = DefSubclassProc(hwnd, WM_PAINT, w, 0);
                    self.paint_cue(i, dc);
                    return result;
                }
            }
            if (node.kind == Kind::TextInput) {
                if (msg == WM_CHAR && w == L'\r' && (self.suppress_return || self.composing[i])) return 0;
                if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
                    const auto result = DefSubclassProc(hwnd, msg, w, l);
                    if (msg == WM_PRINTCLIENT) self.paint_cue(i, reinterpret_cast<HDC>(w));
                    else if (auto dc = GetDC(hwnd)) {
                        self.paint_cue(i, dc);
                        ReleaseDC(hwnd, dc);
                    }
                    return result;
                }
            }
            switch (msg) {
            case WM_SETFOCUS:
                self.invalidate_focus(i);
                if (self.eligible(i)) self.interaction.focus(i, true);
                break;
            case WM_KILLFOCUS:
                self.end_composition(i, hwnd);
                self.invalidate_focus(i);
                self.interaction.focus(i, false);
                break;
            case WM_IME_STARTCOMPOSITION:
                self.composing[i] = true;
                if (!self.cues[i].empty()) InvalidateRect(hwnd, nullptr, TRUE);
                break;
            case WM_IME_ENDCOMPOSITION: {
                const auto result = DefSubclassProc(hwnd, msg, w, l);
                self.composing[i] = false;
                if (!self.cues[i].empty()) InvalidateRect(hwnd, nullptr, TRUE);
                // Some IMEs end preedit while Return is still physically down.
                // This Return (including repeats) belongs to the IME.
                if (GetAsyncKeyState(VK_RETURN) & 0x8000) self.suppress_return = true;
                if (node.kind == Kind::TextInput) self.entry_changed(i);
                return result;
            }
            }
        } catch (...) { self.fail(); }
        return DefSubclassProc(hwnd, msg, w, l);
    }

    void set_font(std::size_t target = none) {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        const auto dpi = presentation_dpi();
        if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) return;
        const auto first = target == none ? 0 : target;
        const auto last = target == none ? controls.size() : target + 1;
        for (std::size_t i = first; i < last; ++i) {
            if (!controls[i]) continue;
            auto spec = metrics.lfMessageFont;
            const auto& appearance = def.nodes[i].appearance;
            if (appearance.font_size) spec.lfHeight = -MulDiv(appearance.font_size, dpi, 96);
            auto face = wide(appearance.font_family);
            if (!face.empty()) std::copy_n(face.c_str(), face.size() + 1, spec.lfFaceName);
            auto updated = CreateFontIndirectW(&spec);
            if (!updated) continue;
            SendMessageW(controls[i], WM_SETFONT, reinterpret_cast<WPARAM>(updated), TRUE);
            if (fonts[i]) DeleteObject(fonts[i]);
            fonts[i] = updated;
            text_heights[i].width = 0;
        }
    }


    void mount_control(std::size_t i, int number) {
        const auto& n = def.nodes[i];
        const auto label = wide(n.label);
        constexpr DWORD flags = WS_CHILD | WS_CLIPSIBLINGS;
        HWND child = nullptr;
        const auto id = reinterpret_cast<HMENU>(static_cast<INT_PTR>(number));
        auto instance = GetModuleHandleW(nullptr);
        switch (n.kind) {
        case Kind::Text:
            if (n.selectable) {
                child = create_panel_text(flags, window, id, instance);
                if (child) {
                    write_panel_text(child, label, false);
                    const auto& surface = n.appearance.surface;
                    const auto color = surface && surface->background ? surface->background :
                        edit_surface(i) != none ? def.nodes[edit_surface(i)].appearance.surface->background : std::nullopt;
                    if (color) SendMessageW(child, EM_SETBKGNDCOLOR, FALSE, gdi_color(*color));
                }
                break;
            }
            child = CreateWindowExW(0, L"STATIC", label.c_str(), flags | SS_LEFT | SS_NOPREFIX,
                                    0, 0, 0, 0, window, id, instance, nullptr);
            break;
        case Kind::TextInput: {
            const bool multiline = n.multiline.value_or(false);
            const DWORD edit_style = multiline ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN : ES_AUTOHSCROLL;
            child = CreateWindowExW(edit_surface(i) != none ? 0 : WS_EX_CLIENTEDGE, L"EDIT", L"",
                                    flags | WS_TABSTOP | edit_style, 0, 0, 0, 0, window, id, instance, nullptr);
            if (child) {
                SendMessageW(child, EM_SETLIMITTEXT, 4096, 0);
                cues[i] = label;
            }
            break;
        }
        case Kind::Button:
            child = CreateWindowExW(0, L"BUTTON", label.c_str(),
                                    flags | WS_TABSTOP | (n.appearance.surface ? BS_OWNERDRAW : BS_PUSHBUTTON),
                                    0, 0, 0, 0, window, id, instance, nullptr);
            break;
        default: break;
        }
        if (!child) throw std::runtime_error("native control creation failed: " + n.id);
        controls[i] = child;
        if ((n.focusable() || styled_label(i) || embedded_repaint) &&
            !SetWindowSubclass(child, child_proc, i + 1, reinterpret_cast<DWORD_PTR>(this)))
            throw std::runtime_error("native subclass failed: " + n.id);
    }

    void unmount_control(std::size_t i) {
        const auto child = controls[i];
        if (!child) return;
        if (hovered_button == child) hovered_button = nullptr;
        if (GetFocus() == child) SetFocus(window);
        if (restore_focus == i) restore_focus = none;
        if (node_restore_focus == child) node_restore_focus = nullptr;
        if (!node_transforms.empty()) node_transforms[i].diverted = false;
        controls[i] = nullptr;
        if (!DestroyWindow(child)) throw std::runtime_error("cannot unmount native button");
        if (fonts[i]) DeleteObject(std::exchange(fonts[i], nullptr));
    }

    void mount() {
        next_control_id = first_control + static_cast<int>(def.nodes.size());
        for (std::size_t i = 0; i < def.nodes.size(); ++i)
            if (def.nodes[i].control()) mount_control(i, first_control + static_cast<int>(i));
        mounted = true;
        set_font();
        reflow();
    }

    void reflow() {
        if (!mounted || IsIconic(window)) return;
        RECT viewport{};
        if (!GetClientRect(window, &viewport)) throw std::runtime_error("cannot obtain native client rectangle");
        const float scale = static_cast<float>(presentation_dpi()) / 96;
        const auto anchors = take_view_anchors(scroll_geometry_dpi ? scroll_geometry_dpi : presentation_dpi());
        layout.compute(static_cast<float>(viewport.right) / scale, static_cast<float>(viewport.bottom) / scale);
        bool measured = false;
        for (std::size_t i = 0; i < controls.size(); ++i) {
            const auto& n = def.nodes[i];
            if (!n.selectable || !controls[i] || n.style.height != DOMIRO_UI_LAYOUT_AUTO) continue;
            const auto box = pixel_box(i, scale, false);
            const auto width = box.right - box.left;
            auto& measure = text_heights[i];
            if (width <= 0 || width == measure.width) continue;
            // Use the same RichEdit instance and wrap width that will paint
            // the row. GDI DrawText underestimates mixed-script line metrics.
            const auto edit = controls[i];
            // A newly mounted, zero-sized RichEdit has no laid-out lines.
            RECT format{};
            GetClientRect(edit, &format);
            if (IsRectEmpty(&format)) {
                if (!SetWindowPos(edit, nullptr, 0, 0, width, 1,
                                  SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW))
                    throw std::runtime_error("cannot initialize text geometry");
                format.bottom = 1;
            }
            format.right = width;
            SendMessageW(edit, EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&format));
            const auto mask = SendMessageW(edit, EM_GETEVENTMASK, 0, 0);
            SendMessageW(edit, EM_SETEVENTMASK, 0, mask | ENM_REQUESTRESIZE);
            const auto dc = GetDC(edit);
            if (!dc) throw std::runtime_error("cannot measure panel text");
            SendMessageW(edit, EM_SETTARGETDEVICE, reinterpret_cast<WPARAM>(dc),
                         MulDiv(width, 1440, presentation_dpi()));
            ReleaseDC(edit, dc);
            requested_height = 0;
            measuring = edit;
            SendMessageW(edit, EM_REQUESTRESIZE, 0, 0);
            measuring = nullptr;
            SendMessageW(edit, EM_SETEVENTMASK, 0, mask);
            if (requested_height <= 0) throw std::runtime_error("RichEdit returned no text height");
            const auto height = static_cast<float>(requested_height) / scale;
            measure.width = width;
            if (measure.height == height) continue;
            layout.set_text_height(i, height);
            measure.height = height;
            measured = true;
        }
        if (measured) layout.compute(static_cast<float>(viewport.right) / scale, static_cast<float>(viewport.bottom) / scale);
        position_controls(scale, anchors);
    }

    void position_controls(float scale, const std::vector<ViewAnchor>& anchors = {}) {
        const bool had_layers = !node_layers.empty();
        update_scroll_geometry(scale, anchors);
        update_node_geometry(scale);
        if (pointer_capture) {
            double x{}, y{};
            if (!pointer_local(pointer_capture->node, {}, false, x, y)) cancel_pointer();
        }
        for (std::size_t i = 0; i < controls.size(); ++i) {
            auto control = controls[i];
            if (!control) continue;
            const auto& b = layout.box(i);
            const auto box = pixel_box(i, scale);
            const bool in_layout = b.visible && !IsRectEmpty(&box);
            const bool frozen = !node_geometry.empty() && node_geometry[i].snapshot != none;
            const bool visible = in_layout && !frozen;
            const bool diverted = visible && node_layer(i) != none;
            if (scroll_clips[i] || (!node_transforms.empty() && diverted != node_transforms[i].diverted)) {
                auto region = diverted ? CreateRectRgn(0, 0, 0, 0) : nullptr;
                if (!diverted && scroll_clips[i]) {
                    RECT limit{};
                    IntersectRect(&limit, &*scroll_clips[i], &box);
                    OffsetRect(&limit, -box.left, -box.top);
                    region = CreateRectRgnIndirect(&limit);
                }
                if (((diverted || scroll_clips[i]) && !region) || !SetWindowRgn(control, region, FALSE)) {
                    if (region) DeleteObject(region);
                    throw std::runtime_error("cannot redirect transformed native child");
                }
                if (!node_transforms.empty()) node_transforms[i].diverted = diverted;
            }
            if (!visible && GetFocus() == control) {
                if (frozen) node_restore_focus = control;
                end_composition(i, control);
                SetFocus(window);
            }
            if (can_set_presence(def.nodes[i]) && static_cast<bool>(IsWindowEnabled(control)) != in_layout)
                EnableWindow(control, in_layout);
            const auto width = box.right - box.left;
            const auto height = box.bottom - box.top;
            const auto old_visible = (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0;
            RECT old{};
            if (GetWindowRect(control, &old)) MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&old), 2);
            if (EqualRect(&old, &box) && old_visible == visible) continue;
            if (!SetWindowPos(control, nullptr, box.left, box.top, width, height,
                    SWP_NOZORDER | SWP_NOACTIVATE | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW)))
                throw std::runtime_error("native control geometry update failed");
            if (def.nodes[i].selectable) {
                RECT client{};
                GetClientRect(control, &client);
                const auto& surface = def.nodes[i].appearance.surface;
                size_panel_text(control, client, presentation_dpi(), surface ? std::lround(surface->padding * scale) : 0);
            }
        }
        if (node_restore_focus && GetFocus() == window) {
            const auto i = control_index(node_restore_focus);
            if (i == none) node_restore_focus = nullptr;
            else if (eligible(i)) SetFocus(std::exchange(node_restore_focus, nullptr));
        } else if (GetFocus() != node_restore_focus && GetFocus() != window) {
            node_restore_focus = nullptr;
        }
        capture_node_snapshots();
        if (const auto focused = control_index(GetFocus()); focused != none) project_ime(focused);
        if (!surfaces.empty() || had_layers || !node_layers.empty())
            RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE);
        invalidate_embedded();
    }

    bool eligible(std::size_t i) const {
        return i < controls.size() && controls[i] && def.nodes[i].focusable() &&
               IsWindowVisible(controls[i]) && IsWindowEnabled(controls[i]);
    }

    void move_focus(std::size_t current, bool backwards) {
        if (controls.empty()) return;
        if (current == none) current = backwards ? 0 : controls.size() - 1;
        for (std::size_t count = 0; count < controls.size(); ++count) {
            current = backwards ? (current + controls.size() - 1) % controls.size() : (current + 1) % controls.size();
            if (eligible(current)) { SetFocus(controls[current]); return; }
        }
    }

    static std::wstring read_edit(HWND edit) {
        int size = GetWindowTextLengthW(edit);
        std::wstring value(static_cast<std::size_t>(size) + 1, L'\0');
        size = GetWindowTextW(edit, value.data(), size + 1);
        value.resize(size);
        return value;
    }


    void insert_line_break(HWND edit) {
        if (GetWindowLongPtrW(edit, GWL_STYLE) & ES_READONLY) return;
        DWORD from = 0, to = 0;
        SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&from), reinterpret_cast<LPARAM>(&to));
        const auto size = static_cast<LRESULT>(GetWindowTextLengthW(edit));
        if (size - static_cast<LRESULT>(to - from) + 2 <= SendMessageW(edit, EM_GETLIMITTEXT, 0, 0))
            SendMessageW(edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"\r\n"));
    }

    std::string read(std::size_t i) const {
        auto value = read_edit(controls.at(i));
        if (def.nodes[i].multiline.value_or(false)) {
            // Native EDIT exposes Windows line endings. Publish logical newlines, not CRLF.
            std::size_t out = 0;
            for (std::size_t j = 0; j < value.size(); ++j) {
                if (value[j] == L'\r') {
                    if (j + 1 < value.size() && value[j + 1] == L'\n') ++j;
                    value[out++] = L'\n';
                } else value[out++] = value[j];
            }
            value.resize(out);
        }
        return utf8(value);
    }

    void control_event(std::size_t i, LocalControlSignal signal, bool reverse = false) {
        if (local_handler) local_handler({def.nodes[i].id, signal, reverse});
    }

    void entry_changed(std::size_t i) {
        if (i == writing_entry || composing[i]) return;
        auto value = read(i);
        if (entry_values[i] == value) return;
        entry_values[i] = std::move(value);
        if (eligible(i)) control_event(i, LocalControlSignal::Changed);
    }

    void button(std::size_t index) {
        if (!eligible(index) || def.nodes[index].kind != Kind::Button) return;
        control_event(index, LocalControlSignal::Pressed);
    }

    bool key(const MSG& msg) {
        if (msg.hwnd != window && !IsChild(window, msg.hwnd)) return false;
        if (root_snapshot) return msg.message == WM_KEYDOWN || msg.message == WM_CHAR || msg.message == WM_KEYUP;
        if (msg.message == WM_KEYUP && msg.wParam == VK_RETURN) suppress_return = false;
        if (msg.message != WM_KEYDOWN) return false;
        const auto current = control_index(GetFocus());
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (msg.wParam == VK_TAB && !active_composition()) {
            move_focus(current, shift);
            return true;
        }
        if (!eligible(current)) return false;
        const auto& node = def.nodes[current];
        if (node.selectable) return false;
        const bool multiline = node.multiline.value_or(false);
        if (node.kind == Kind::TextInput && msg.wParam == VK_PROCESSKEY &&
            ImmGetVirtualKey(msg.hwnd) == VK_RETURN) {
            suppress_return = true;
            return false;
        }
        if (msg.wParam != VK_RETURN) return false;
        if (active_composition()) { suppress_return = true; return false; }
        const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (suppress_return || control) return true;
        if (node.kind == Kind::TextInput) {
            if (multiline && shift) insert_line_break(controls[current]);
            else if (!(msg.lParam & (1LL << 30))) control_event(current, LocalControlSignal::Submitted, shift);
        } else if (!shift && !(msg.lParam & (1LL << 30))) {
            button(current);
        }
        return true;
    }

    static LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM w, LPARAM l) noexcept {
        if (msg == WM_NCCREATE) {
            auto self = static_cast<Panel*>(reinterpret_cast<const CREATESTRUCTW*>(l)->lpCreateParams);
            self->window = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto self = reinterpret_cast<Panel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, msg, w, l);
        try {
            if (self->route_scroll(hwnd, msg, w, l)) return 0;
            if (self->route_local_pointer(hwnd, msg, w, l)) return 0;
            if (const auto result = self->route_node_mouse(msg, w, l)) return *result;
            switch (msg) {
            case WM_CREATE: self->mount(); return 0;
            case WM_NOTIFY: {
                const auto header = reinterpret_cast<const NMHDR*>(l);
                if (self->measuring && header && header->hwndFrom == self->measuring &&
                    header->code == EN_REQUESTRESIZE) {
                    const auto& rc = reinterpret_cast<const REQRESIZE*>(l)->rc;
                    self->requested_height = rc.bottom - rc.top;
                    return 0; // Never re-enter layout from a RichEdit notification.
                }
                break;
            }
            case refresh_transform_message:
                if (self->presentation && !self->root_snapshot && self->source_dirty && self->requested_transform)
                    self->present_transform(*self->requested_transform, false, false);
                return 0;
            case WM_SIZE:
                self->release_transform(true);
                if (w != SIZE_MINIMIZED) self->reflow();
                return 0;
            case WM_ENTERSIZEMOVE:
                self->release_transform(true);
                self->requested_transform.reset();
                self->transform_rest.reset();
                break;
            case WM_DISPLAYCHANGE:
                self->release_transform(true);
                break;
            case WM_WINDOWPOSCHANGING:
                if (reinterpret_cast<const WINDOWPOS*>(l)->flags & SWP_HIDEWINDOW) {
                    self->cancel_pointer();
                    self->release_transform();
                }
                break;
            case WM_NCCALCSIZE:
            case WM_NCPAINT:
                if (self->borderless) return 0;
                break;
            case WM_NCACTIVATE:
                if (self->borderless) return DefWindowProcW(hwnd, msg, w, -1);
                break;
            case WM_NCHITTEST:
                if (self->popup && self->borderless) return self->popup_hit_test(l);
                break;
            case WM_MOUSEACTIVATE:
                if (self->embedded_repaint) return MA_ACTIVATE;
                break;
            case WM_CLOSE: {
                if (!self->popup && !self->anchor_position) break;
                const bool shown=self->visible();
                self->hide();
                if (shown && !self->visible()) self->notify_user_dismissed();
                return 0;
            }
            case WM_DPICHANGED: {
                if (!self->standalone && !self->popup) break;
                self->release_transform(true);
                const auto& rect = *reinterpret_cast<const RECT*>(l);
                self->message_dpi = HIWORD(w);
                self->set_font();
                SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                self->reflow();
                return 0;
            }
            case WM_DPICHANGED_AFTERPARENT:
                self->set_font();
                if (self->anchor_position) self->place(*self->anchor_position);
                self->reflow();
                return 0;
            case WM_ERASEBKGND:
                if (self->paints_client()) return TRUE;
                break;
            case WM_PAINT:
                if (self->paints_client()) {
                    PAINTSTRUCT ps{};
                    if (auto dc = BeginPaint(hwnd, &ps)) {
                        struct End { HWND hwnd; PAINTSTRUCT& ps; ~End() { EndPaint(hwnd, &ps); } } end{hwnd, ps};
                        self->paint_client(dc, ps.rcPaint);
                    }
                    return 0;
                }
                break;
            case WM_PRINTCLIENT:
                if (self->paints_client()) {
                    RECT rect{};
                    GetClientRect(hwnd, &rect);
                    self->paint_client(reinterpret_cast<HDC>(w), rect);
                    return 0;
                }
                break;
            case WM_DRAWITEM: {
                const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(l);
                const auto i = self->control_index(item.hwndItem);
                if (item.CtlType != ODT_BUTTON || i == none || !self->def.nodes[i].appearance.surface) break;
                self->paint_button(i, item);
                return TRUE;
            }
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLOREDIT: {
                auto i = self->control_index(reinterpret_cast<HWND>(l));
                if (i == none) break;
                auto dc = reinterpret_cast<HDC>(w);
                if (self->def.nodes[i].kind == Kind::TextInput) {
                    if (const auto brush = self->edit_background(i, dc)) return brush;
                }
                const auto c = self->def.nodes[i].appearance.color;
                if (!c) break;
                SetTextColor(dc, gdi_color(*c));
                SetBkColor(dc, GetSysColor(COLOR_WINDOW));
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
            }
            case WM_COMMAND:
                self->invalidate_embedded();
                if (!self->node_layers.empty()) InvalidateRect(hwnd, nullptr, FALSE);
                if (l) {
                    const auto child = reinterpret_cast<HWND>(l);
                    const auto i = self->control_index(child);
                    if (i != none && LOWORD(w) == GetDlgCtrlID(child)) {
                        if (HIWORD(w) == BN_CLICKED) self->button(i);
                        if (HIWORD(w) == EN_CHANGE && self->def.nodes[i].kind == Kind::TextInput) {
                            self->entry_changed(i);
                            if (!self->cues[i].empty()) InvalidateRect(child, nullptr, TRUE);
                        }
                    }
                }
                return 0;
            case WM_DESTROY:
                self->release_transform();
                if (self->mounted && self->standalone) PostQuitMessage(self->failure ? EXIT_FAILURE : EXIT_SUCCESS);
                return 0;
            case WM_NCDESTROY:
                self->window = nullptr;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                break;
            }
        } catch (...) {
            self->fail();
            if (msg == WM_CREATE) return -1;
        }
        return DefWindowProcW(hwnd, msg, w, l);
    }
};

HWND create_window(Panel& panel, HWND parent, const RECT& rect) {
    panel.standalone = !parent && !panel.popup;
    auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = Panel::procedure;
    wc.hInstance = instance;
    wc.lpszClassName = window_class;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) throw std::runtime_error("cannot register panel window");
    auto title = wide(panel.def.title);
    const DWORD flags = parent ? WS_CLIPCHILDREN | WS_CHILD | WS_CLIPSIBLINGS :
        panel.borderless ? borderless_popup_style : top_level_style;
    auto window = CreateWindowExW(parent ? WS_EX_CONTROLPARENT : 0, window_class, title.c_str(), flags,
                                  rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                                  parent, nullptr, instance, &panel);
    if (panel.failure) std::rethrow_exception(panel.failure);
    if (!window) throw std::runtime_error("cannot create panel window");
    return window;
}
} // namespace

void set_canvas_node_painter(Popup& popup, CanvasNodePainter painter) {
    auto& panel = dynamic_cast<Panel&>(popup);
    panel.canvas_node_painter = std::move(painter);
    panel.invalidate_canvas();
}

void invalidate_canvas_nodes(Popup& popup) {
    dynamic_cast<Panel&>(popup).invalidate_canvas();
}

std::unique_ptr<Win32Panel> mount_win32(HWND parent, const Definition& definition, const RECT& rect,
                                       std::string instance_id, Emit emit) {
    if (!parent || GetWindowThreadProcessId(parent, nullptr) != GetCurrentThreadId())
        throw std::runtime_error("panel parent must be on the calling thread");
    auto panel = std::make_unique<Panel>(definition, std::move(instance_id), std::move(emit));
    ShowWindow(create_window(*panel, parent, rect), SW_SHOWNA);
    return panel;
}

int run_win32(const Definition& definition, const RECT& rect, std::string instance_id, Emit emit,
              LocalControlHandler handler) {
    const auto context = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!context) throw std::runtime_error("per-monitor DPI awareness unavailable");
    struct RestoreDpi { DPI_AWARENESS_CONTEXT context; ~RestoreDpi() { SetThreadDpiAwarenessContext(context); } } restore{context};
    Panel panel(definition, std::move(instance_id), std::move(emit));
    panel.set_local_handler(std::move(handler));
    auto window = create_window(panel, nullptr, rect);
    ShowWindow(window, SW_SHOWNORMAL);
    panel.move_focus(none, false);
    MSG msg{};
    BOOL received;
    while ((received = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (panel.key(msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (panel.failure) std::rethrow_exception(panel.failure);
    if (received < 0) throw std::runtime_error("native message pump failed");
    return static_cast<int>(msg.wParam);
}

std::unique_ptr<Popup> mount_popup(std::string id, std::shared_ptr<const Definition> def,
                                   Emit emit, int width, int height, bool borderless) {
    if (!def) throw std::invalid_argument("invalid panel definition");
    const auto context = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!context) throw std::runtime_error("per-monitor DPI awareness unavailable");
    struct RestoreDpi { DPI_AWARENESS_CONTEXT context; ~RestoreDpi() { SetThreadDpiAwarenessContext(context); } } restore{context};
    auto panel = std::make_unique<Panel>(*def, std::move(id), std::move(emit));
    panel->owned_definition = std::move(def);
    panel->popup = true;
    panel->borderless = borderless;
    const auto r = client_extent(width, height, GetDpiForSystem(), borderless);
    constexpr int origin = 140;
    const auto window = create_window(*panel, nullptr,
        {origin, origin, origin + r.right - r.left, origin + r.bottom - r.top});
    if (borderless) {
        const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
        if (FAILED(DwmSetWindowAttribute(window, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy))))
            throw std::runtime_error("cannot disable DWM popup frame");
        if (!SetWindowPos(window, nullptr, 0, 0, 0, 0,
                          SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED))
            throw std::runtime_error("cannot remove popup frame");
    }
    panel->resize(width, height); // The actual monitor may use a different DPI.
    return panel;
}

std::string_view anchor_unsupported(AnchorHost host) {
    if (!host.viewport || !IsWindow(host.viewport)) return "missing Win32 viewport";
    if (!host.focusable_canvas) return "viewport is not a regular focusable canvas";
    if (GetWindowThreadProcessId(host.viewport, nullptr) != GetCurrentThreadId())
        return "Win32 viewport belongs to a different UI thread";
    for (auto w = host.viewport; w; w = GetAncestor(w, GA_PARENT)) {
        if (w == GetDesktopWindow()) break;
        const auto style = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if ((style & (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) || !IsWindowEnabled(w))
            return "layered, passive or disabled Win32 canvas cannot host an anchored panel";
    }
    return {};
}

std::unique_ptr<AnchoredPanel> mount_anchored(AnchorHost host, AnchorRect rectangle, std::string id,
    std::shared_ptr<const Definition> def, Emit emit) {
    if (const auto reason = anchor_unsupported(host); !reason.empty())
        throw std::invalid_argument(std::string(reason));
    if (!def) throw std::invalid_argument("invalid panel definition");
    const auto previous = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(host.viewport));
    if (!previous) throw std::runtime_error("cannot use Win32 viewport DPI context");
    struct Restore { DPI_AWARENESS_CONTEXT dpi; ~Restore() { SetThreadDpiAwarenessContext(dpi); } } restore{previous};
    auto panel = std::make_unique<Panel>(*def, std::move(id), std::move(emit));
    panel->owned_definition = std::move(def);
    panel->anchor_position = AnchorRect{0, 0, 0, 0};
    create_window(*panel, host.viewport, {0, 0, 1, 1});
    panel->place(rectangle);
    return panel;
}

std::unique_ptr<Popup> mount_embedded_win32(HWND host, AnchorRect rectangle, std::string id,
    std::shared_ptr<const Definition> def, Emit emit, std::function<void()> repaint) {
    const auto ex = GetWindowLongPtrW(host, GWL_EXSTYLE);
    const bool input_plane = (ex & (WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP)) != 0;
    if (!def || !repaint || !input_plane || (ex & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) ||
        GetWindowThreadProcessId(host, nullptr) != GetCurrentThreadId())
        throw std::invalid_argument("embedded panel requires the owning focusable overlay input host");
    auto panel = std::make_unique<Panel>(*def, std::move(id), std::move(emit));
    panel->owned_definition = std::move(def);
    panel->embedded_repaint = std::move(repaint);
    panel->borderless = true;
    panel->anchor_position = AnchorRect{};
    create_window(*panel, host, {0, 0, 1, 1});
    panel->place(rectangle);
    return panel;
}

EmbeddedFrame embedded_win32_frame(Popup& popup) {
    if (auto* panel = dynamic_cast<Panel*>(&popup)) return panel->embedded_frame();
    return {};
}

bool embedded_win32_pointer(Popup& popup, HWND input, UINT message, WPARAM w, LPARAM l) {
    if (auto* panel = dynamic_cast<Panel*>(&popup)) return panel->route_pointer(input, message, w, l);
    return false;
}
} // namespace domiro::panel
