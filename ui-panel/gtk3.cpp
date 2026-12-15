// SPDX-License-Identifier: MIT
#include "gtk3.hpp"
#include "popup.hpp"
#include "anchor.hpp"
#include "gtk_appearance.hpp"
#include "gtk_scroll.hpp"
#include "gtk_text_range.hpp"
#include "child_instances.hpp"
#include "panel_transform.hpp"

#include <gtk/gtk.h>
#include <algorithm>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <utility>

namespace domiro::panel {
namespace {
class Panel;

// GtkFixed supplies child ownership/realization only. Its preferred sizes and
// allocator are overridden so GTK requisitions never replace Taffy geometry.
typedef struct { GtkFixed parent; Panel* panel; } PanelFixed;
typedef struct { GtkFixedClass parent; } PanelFixedClass;
G_DEFINE_TYPE(PanelFixed, panel_fixed, GTK_TYPE_FIXED)

class Panel final : public AnchoredPanel {
public:
    Panel(const Definition& definition, std::string id, Emit emit)
        : def(definition), layout(def), events(def, std::move(id), std::move(emit)),
          controls(def.nodes.size()), composing(def.nodes.size()), entry_values(def.nodes.size()),
          data(def) {
        for (const auto& node : def.nodes)
            if (node.multiline.value_or(false))
                throw std::runtime_error("GTK native panels do not support multiline textInput");
    }
    ~Panel() override {
        if (anchor_frame) gtk_widget_destroy(anchor_frame);
        else if (window) gtk_widget_destroy(window);
    }

    void show() override {
        check();
        if (anchor_frame) {
            gtk_widget_show(anchor_frame);
            return;
        }
        gtk_window_present(GTK_WINDOW(window));
        if (restore_focus && gtk_widget_get_visible(restore_focus))
            gtk_widget_grab_focus(restore_focus);
        check();
    }

    void hide() override {
        if (!visible()) return;
        if (anchor_frame) {
            auto* focused = gtk_window_get_focus(GTK_WINDOW(window));
            if (focused && gtk_widget_is_ancestor(focused, anchor_frame))
                gtk_window_set_focus(GTK_WINDOW(window), nullptr);
            return_down = false;
            gtk_widget_hide(anchor_frame);
            return;
        }
        auto* focused = gtk_window_get_focus(GTK_WINDOW(window));
        if (focused) restore_focus = focused;
        for (std::size_t i = 0; i < controls.size(); ++i) {
            if (composing[i]) gtk_entry_reset_im_context(GTK_ENTRY(controls[i]));
            composing[i] = false;
        }
        gtk_window_set_focus(GTK_WINDOW(window), nullptr);
        return_down = false;
        gtk_widget_hide(window);
    }

    bool visible() const override {
        return window && (anchor_frame ? gtk_widget_is_visible(anchor_frame) : gtk_widget_get_visible(window));
    }

    void resize(int width, int height) override {
        check();
        if (anchor_frame) {
            place({anchor_position.x, anchor_position.y, width, height});
            return;
        }
        if (width <= 0 || height <= 0) throw std::invalid_argument("invalid popup client size");
        gtk_window_set_default_size(GTK_WINDOW(window), width, height);
        gtk_window_resize(GTK_WINDOW(window), width, height);
    }

    void apply_transform(const PanelTransform& pose, bool snapshot) override {
        check();
        validate_transform(pose);
        if (!anchor_frame || pose.space != PositionSpace::Relative || pose.scale_x != 1 || pose.scale_y != 1 ||
            std::remainder(pose.rotation, 360.) != 0 || snapshot)
            throw std::invalid_argument("GTK requires a regular anchored panel with live relative position");
        const int x = static_cast<int>(std::lround(pose.x)), y = static_cast<int>(std::lround(pose.y));
        if (x == transform_x && y == transform_y) return;
        transform_x = x;
        transform_y = y;
        gtk_widget_queue_allocate(gtk_widget_get_parent(anchor_frame));
    }

    void place(AnchorRect r) override {
        check();
        if (!anchor_frame) throw std::logic_error("GTK panel is not anchored");
        validate_anchor(r);
        const auto p = anchor_position;
        if (r.x == p.x && r.y == p.y && r.width == p.width && r.height == p.height) return;
        anchor_position = r;
        gtk_widget_queue_allocate(gtk_widget_get_parent(anchor_frame));
    }
    bool placed(AnchorRect rectangle) const override {
        if (!anchor_frame || !gtk_widget_get_mapped(anchor_frame)) return false;
        int x = 0, y = 0;
        return gtk_widget_translate_coordinates(anchor_frame, gtk_widget_get_parent(anchor_frame), 0, 0, &x, &y)
            && x == rectangle.x && y == rectangle.y
            && gtk_widget_get_allocated_width(anchor_frame) == rectangle.width
            && gtk_widget_get_allocated_height(anchor_frame) == rectangle.height;
    }

    static void validate_anchor(AnchorRect r) {
        if (r.width <= 0 || r.height <= 0 || r.width > 100000 || r.height > 100000 ||
            r.x < -100000 || r.x > 100000 || r.y < -100000 || r.y > 100000)
            throw std::invalid_argument("invalid anchored panel rectangle");
    }

    MutationStatus apply(const std::vector<Mutation>& batch) override {
        check();
        return data.apply(batch, [&](std::size_t i, std::string_view text) {
            gtk_change_label(GTK_LABEL(controls[i]), text.data());
            if (def.nodes[i].selectable) {
                computed_width = computed_height = 0;
                gtk_widget_queue_allocate(fixed);
            }
        }, [&](const auto& changes) {
            for (const auto& [i, state] : changes) {
                layout.set_presence(i, state);
                if (state == Presence::Unmounted) unmount_control(i);
                else if (!controls[i]) mount_control(i);
            }
            GtkAllocation current{};
            gtk_widget_get_allocation(fixed, &current);
            // Before the first show, GTK may not have allocated the fixed
            // container yet. Retain the requested mount extent in that case.
            if (!gtk_widget_get_mapped(fixed)) {
                current = {0, 0, computed_width, computed_height};
            }
            computed_width = computed_height = 0;
            allocate(current);
            gtk_widget_queue_allocate(fixed);
        });
    }

    void check() const {
        if (failure) std::rethrow_exception(failure);
        if (!window) throw std::runtime_error("GTK panel window was destroyed");
    }

    void set_local_handler(LocalControlHandler handler) override { local_handler = std::move(handler); }

    std::optional<std::string> read_node_text(std::string_view id) const override {
        const auto i = text_node_index(id);
        if (i == none) return std::nullopt;
        if (GTK_IS_ENTRY(controls[i]))
            return composing[i] ? entry_values[i] : std::string(gtk_entry_get_text(GTK_ENTRY(controls[i])));
        if (GTK_IS_LABEL(controls[i])) return std::string(gtk_label_get_text(GTK_LABEL(controls[i])));
        return std::nullopt;
    }

    bool can_write_node_text(std::string_view id, std::string_view value) const override {
        return accepts_text_write(text_node_index(id), value);
    }

    bool accepts_text_write(std::size_t i, std::string_view value) const {
        if (i == none || failure || composing[i]) return false;
        if (def.nodes[i].kind == Kind::Text) return data.set_text_status(i, value) == MutationStatus::Applied;
        return value.size() <= 4096 * 4 && valid_utf8_display(value, false) &&
            (value.empty() || g_utf8_strlen(value.data(), static_cast<gssize>(value.size())) <= 4096);
    }

    bool write_node_text(std::string_view id, std::string_view value) override {
        const auto i = text_node_index(id);
        if (!accepts_text_write(i, value)) return false;
        if (def.nodes[i].kind == Kind::Text)
            return apply({SetText{std::string(id), std::string(value)}}) == MutationStatus::Applied;
        auto* edit = GTK_ENTRY(controls[i]);
        if (value.empty() ? gtk_entry_get_text_length(edit) == 0 : value == gtk_entry_get_text(edit)) return true;
        const std::string text(value);
        const auto restore = std::exchange(writing_entry, i);
        struct Restore { std::size_t& slot, prior; ~Restore() { slot = prior; } } guard{writing_entry, restore};
        gtk_entry_set_text(edit, text.c_str());
        entry_values[i] = gtk_entry_get_text(edit);
        return true;
    }

    std::size_t text_node_index(std::string_view id) const {
        if (!window) return none;
        for (std::size_t i = 0; i < controls.size(); ++i)
            if (controls[i] && def.nodes[i].id == id &&
                (def.nodes[i].kind == Kind::TextInput || def.nodes[i].kind == Kind::Text)) return i;
        return none;
    }

    Definition def;
    Layout layout;
    Interaction events;
    GtkWidget* window = nullptr;
    GtkWidget* fixed = nullptr;
    GtkWidget* anchor_frame = nullptr;
    AnchorRect anchor_position{};
    int transform_x = 0, transform_y = 0;
    int computed_width = 0, computed_height = 0;
    GtkWidget* restore_focus = nullptr;
    bool standalone = true;
    std::vector<GtkWidget*> controls;
    std::vector<bool> composing;
    std::vector<std::string> entry_values;
    std::size_t writing_entry = none;
    LocalControlHandler local_handler;
    std::exception_ptr failure;
    bool return_down = false;
    std::optional<TextMatch> owned_selection;
    Data data;
    // Addresses bound as GTK signal data stay stable when template rows grow.
    std::vector<std::unique_ptr<GtkScrollViewport>> viewports{def.nodes.size()};
    ChildInstances children;
    std::size_t viewport_index(std::string_view id) const {
        for (std::size_t i=0; i<def.nodes.size(); ++i) if (def.nodes[i].id==id) return i;
        return none;
    }
    void queue_structure_layout() {
        computed_width = computed_height = 0;
        gtk_widget_queue_resize(fixed);
    }
    MutationStatus put_child(std::string_view owner, std::string_view type, std::string_view key) override {
        const auto status = children.put(def, layout, data, viewport_index(owner), type, key,
            [&](std::size_t i) {
                const auto n = def.nodes.size();
                controls.resize(n); composing.resize(n); entry_values.resize(n); viewports.resize(n);
                mount_control(i);
            });
        if (status == MutationStatus::Applied) queue_structure_layout();
        return status;
    }
    MutationStatus remove_child(std::string_view owner, std::string_view key) override {
        const auto status = children.remove(def, layout, data, viewport_index(owner), key, [&](std::size_t i) {
            unmount_control(i); viewports[i].reset(); entry_values[i].clear(); composing[i]=false;
        });
        if (status == MutationStatus::Applied) queue_structure_layout();
        return status;
    }
    std::optional<std::string> child_node(std::string_view owner, std::string_view key, std::string_view id) const override {
        return children.node(def, viewport_index(owner), key, id);
    }
    bool contains_node(std::string_view scope, std::string_view node) const override {
        if (scope.empty() || node.empty()) return false;
        for (auto i = viewport_index(node); i != none; i = def.nodes[i].parent)
            if (def.nodes[i].id == scope) return true;
        return false;
    }
    std::size_t scroll_parent(std::size_t i) const {
        for (auto p = def.nodes[i].parent; p != none; p = def.nodes[p].parent)
            if (viewports[p]) return p;
        return none;
    }
    std::optional<TextMatch> find_text(std::string_view scope, std::string_view query,
        const std::optional<TextMatch>& previous, bool reverse) const override {
        if (query.empty() || query.size() > 65536 || query.find('\0') != query.npos ||
            !g_utf8_validate(query.data(), query.size(), nullptr)) return {};
        const auto start = std::find_if(def.nodes.begin(), def.nodes.end(), [&](const Node& n){ return n.id == scope; });
        if (start == def.nodes.end()) return {};
        const auto root = static_cast<std::size_t>(start-def.nodes.begin());
        std::unique_ptr<gchar, decltype(&g_free)> pattern(g_regex_escape_string(query.data(), query.size()), g_free);
        std::unique_ptr<GRegex, decltype(&g_regex_unref)> re(g_regex_new(pattern.get(), G_REGEX_CASELESS, GRegexMatchFlags(0), nullptr), g_regex_unref);
        if (!re) return {};
        std::optional<TextMatch> first, last, next, prior;
        std::size_t prev_node = none;
        if (previous) for (std::size_t i=0; i<def.nodes.size(); ++i) if (def.nodes[i].id == previous->node) prev_node=i;
        for (std::size_t i=root; i<def.nodes.size(); ++i) {
            auto a=i;
            while (a != none && a != root) a=def.nodes[a].parent;
            if (a==none || !def.nodes[i].selectable || !controls[i] || !layout.box(i).visible) continue;
            const char* text = gtk_label_get_text(GTK_LABEL(controls[i]));
            GMatchInfo* info=nullptr;
            g_regex_match(re.get(), text, GRegexMatchFlags(0), &info);
            std::unique_ptr<GMatchInfo, decltype(&g_match_info_free)> matches(info,g_match_info_free);
            int byte=0, units=0;
            while (g_match_info_matches(info)) {
                int b=0, e=0;
                if (!g_match_info_fetch_pos(info,0,&b,&e)) break;
                units += gtk_utf16_span(text+byte,text+b);
                const int end=units+gtk_utf16_span(text+b,text+e);
                TextMatch m{def.nodes[i].id,units,end};
                if (!first) first=m;
                last=m;
                if (previous && (i>prev_node || (i==prev_node && units>=previous->end)) && !next) next=m;
                if (previous && (i<prev_node || (i==prev_node && end<=previous->start))) prior=m;
                byte=e; units=end;
                if (!g_match_info_next(info,nullptr)) break;
            }
        }
        auto result = reverse ? (prior ? prior : last) : (next ? next : first);
        if (result) result->token = new_text_match_token();
        return result;
    }
    bool select_text(const TextMatch& m) override {
        for (std::size_t i=0;i<def.nodes.size();++i) {
            if (def.nodes[i].id != m.node || !def.nodes[i].selectable || !controls[i]) continue;
            auto* label=GTK_LABEL(controls[i]);
            const char* text=gtk_label_get_text(label);
            const int a=gtk_scalar_at_utf16(text,m.start), b=gtk_scalar_at_utf16(text,m.end);
            if (a<0 || b<a) return false;
            gtk_label_select_region(label,a,b);
            owned_selection=m;
            return true;
        }
        return false;
    }
    bool clear_text_selection(const TextMatch& m) override {
        if (!m.token || !owned_selection || owned_selection->token != m.token || owned_selection->node != m.node ||
            owned_selection->start != m.start || owned_selection->end != m.end) return false;
        owned_selection.reset();
        const auto i=viewport_index(m.node);
        if (i==none || !controls[i] || !def.nodes[i].selectable) return false;
        auto* label=GTK_LABEL(controls[i]);
        const char* text=gtk_label_get_text(label);
        int a=0,b=0;
        if (!gtk_label_get_selection_bounds(label,&a,&b) ||
            gtk_scalar_at_utf16(text,m.start)!=a || gtk_scalar_at_utf16(text,m.end)!=b) return false;
        gtk_label_select_region(label,b,b);
        return true;
    }
    static gboolean manual_selection(GtkWidget* w,GdkEvent* event,gpointer ctx) {
        auto& self=*static_cast<Panel*>(ctx);
        if (event->type==GDK_BUTTON_PRESS || event->type==GDK_KEY_PRESS || event->type==GDK_TOUCH_BEGIN) {
            const auto i=self.index(w);
            if (i!=none && self.owned_selection && self.owned_selection->node==self.def.nodes[i].id)
                self.owned_selection.reset();
        }
        return FALSE;
    }
    bool scroll_to_text(const TextMatch& m) override {
        auto i=viewport_index(m.node);
        if (i==none || !controls[i] || !def.nodes[i].selectable || !layout.box(i).visible) return false;
        auto* label=GTK_LABEL(controls[i]);
        const char* text=gtk_label_get_text(label);
        const int start=gtk_scalar_at_utf16(text,m.start), end=gtk_scalar_at_utf16(text,m.end);
        if (start<0 || end<start) return false;
        auto owner=scroll_parent(i);
        if (owner==none) return true;
        PangoRectangle glyph{};
        pango_layout_index_to_pos(gtk_label_get_layout(label),static_cast<int>(g_utf8_offset_to_pointer(text,start)-text),&glyph);
        int left{},top{};
        gtk_label_get_layout_offsets(label,&left,&top);
        const auto& child=layout.box(i);
        const auto& base=layout.box(owner);
        viewports[owner]->reveal(std::lround(child.x-base.x)+left+PANGO_PIXELS(glyph.x+std::min(0,glyph.width)),
                                 std::lround(child.y-base.y)+top+PANGO_PIXELS(glyph.y),
                                 std::max(1,PANGO_PIXELS(std::abs(glyph.width))),std::max(1,PANGO_PIXELS(glyph.height)));
        return scroll_to_node(def.nodes[owner].id);
    }
    bool scroll_to_node(std::string_view id) override {
        const auto it = std::find_if(def.nodes.begin(), def.nodes.end(), [&](const Node& n){ return n.id == id; });
        if (it == def.nodes.end()) return false;
        auto i = static_cast<std::size_t>(it - def.nodes.begin());
        if (!layout.box(i).visible) return false;
        for (auto p = scroll_parent(i); p != none; i = p, p = scroll_parent(i)) {
            const auto& child = layout.box(i);
            const auto& owner = layout.box(p);
            viewports[p]->reveal(std::lround(child.x-owner.x), std::lround(child.y-owner.y),
                                 std::lround(child.width), std::lround(child.height));
        }
        return true;
    }

    template<class F> void callback(F&& action) noexcept {
        if (failure) return;
        try { action(); }
        catch (...) {
            failure = std::current_exception();
            if (standalone && gtk_main_level() > 0) gtk_main_quit();
            else if (anchor_frame) gtk_widget_hide(anchor_frame);
            else if (window) gtk_widget_hide(window);
        }
    }

    std::size_t index(GtkWidget* widget) const {
        const auto id = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(widget), "domiro-control-index"));
        const auto i = static_cast<std::size_t>(id - 1);
        return i < controls.size() && controls[i] == widget ? i : none;
    }


    bool control_visible(std::size_t i) const {
        return i != none && visible() && gtk_widget_is_visible(controls[i]) &&
            gtk_widget_is_sensitive(controls[i]) && layout.box(i).visible;
    }

    void control_event(std::size_t i, LocalControlSignal signal, bool reverse = false) {
        if (local_handler && control_visible(i)) local_handler({def.nodes[i].id, signal, reverse});
    }

    void entry_changed(std::size_t i) {
        if (i == none || i == writing_entry || composing[i]) return;
        const std::string_view value(gtk_entry_get_text(GTK_ENTRY(controls[i])));
        if (entry_values[i] == value) return;
        entry_values[i] = value;
        control_event(i, LocalControlSignal::Changed);
    }

    static void destroyed(GtkWidget*, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        self.window = nullptr;
        if (self.standalone && gtk_main_level() > 0) gtk_main_quit();
    }


    static void anchor_destroyed(GtkWidget* frame, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        g_object_set_data(G_OBJECT(frame), "domiro-anchor-owner", nullptr);
        self.anchor_frame = nullptr;
        self.window = nullptr;
    }

    static gboolean child_position(GtkOverlay*, GtkWidget* child, GdkRectangle* allocation, GtkWidget* frame) noexcept {
        if (child != frame) return FALSE;
        auto* self = static_cast<Panel*>(g_object_get_data(G_OBJECT(frame), "domiro-anchor-owner"));
        if (!self) return FALSE;
        const auto r = self->anchor_position;
        *allocation = {r.x + self->transform_x, r.y + self->transform_y, r.width, r.height};
        return TRUE;
    }
    static gboolean close_popup(GtkWidget*, GdkEvent*, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        self.callback([&] {
            const bool shown=self.visible();
            self.hide();
            if(shown&&!self.visible())self.notify_user_dismissed();
        });
        return TRUE;
    }

    static gboolean focus(GtkWidget* widget, GdkEventFocus* event, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        self.callback([&] {
            auto i = self.index(widget);
            if (i == none || (event->in && !gtk_widget_get_can_focus(widget))) return;
            if (!event->in && GTK_IS_ENTRY(widget)) {
                gtk_entry_reset_im_context(GTK_ENTRY(widget));
                self.return_down = false;
                self.composing[i] = false;
            }
            self.events.focus(i, event->in != 0);
        });
        return FALSE;
    }

    static void preedit(GtkEntry* widget, gchar* text, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        const auto i = self.index(GTK_WIDGET(widget));
        if (i == none) return;
        self.composing[i] = text && *text;
        self.callback([&] { self.entry_changed(i); });
    }

    static void activated(GtkEntry* widget, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        self.callback([&] {
            const auto i = self.index(GTK_WIDGET(widget));
            if (i != none && !self.composing[i]) self.control_event(i, LocalControlSignal::Submitted);
        });
    }

    static void changed(GtkEditable* widget, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        self.callback([&] { self.entry_changed(self.index(GTK_WIDGET(widget))); });
    }

    static void clicked(GtkButton* widget, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        self.callback([&] {
            self.control_event(self.index(GTK_WIDGET(widget)), LocalControlSignal::Pressed);
        });
    }

    static gboolean key(GtkWidget* widget, GdkEventKey* event, gpointer data) noexcept {
        auto& self = *static_cast<Panel*>(data);
        const auto i = self.index(widget);
        if (i == none || (event->keyval != GDK_KEY_Return && event->keyval != GDK_KEY_KP_Enter &&
                          event->keyval != GDK_KEY_ISO_Enter)) return FALSE;
        if (event->type == GDK_KEY_RELEASE) {
            self.return_down = false;
            return FALSE;
        }
        const bool repeat = std::exchange(self.return_down, true);
        const bool preedit = self.composing[i];
        // Filter once before reading composition state again. The IM may
        // commit and end preedit synchronously during this key press.
        const bool handled = gtk_entry_im_context_filter_keypress(GTK_ENTRY(widget), event);
        if (!preedit && !handled && !self.composing[i] && !repeat &&
            !(event->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK))) {
            self.callback([&] {
                self.control_event(i, LocalControlSignal::Submitted, (event->state & GDK_SHIFT_MASK) != 0);
            });
        }
        return TRUE;
    }

    void keys(GtkWidget* widget) {
        g_signal_connect(widget, "key-press-event", G_CALLBACK(key), this);
        g_signal_connect(widget, "key-release-event", G_CALLBACK(key), this);
    }

    void mount(int width, int height) {
        window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_title(GTK_WINDOW(window), def.title.c_str());
        gtk_window_set_default_size(GTK_WINDOW(window), width, height);
        g_signal_connect(window, "destroy", G_CALLBACK(destroyed), this);
        if (!standalone) g_signal_connect(window, "delete-event", G_CALLBACK(close_popup), this);
        mount_controls(window, width, height);
    }

    void mount_anchor(GtkWindow* host, AnchorRect rectangle) {
        validate_anchor(rectangle);
        standalone = false;
        window = GTK_WIDGET(host);
        anchor_position = rectangle;
        // An event box provides a clipped GdkWindow for the actual panel.
        // GTK positions it relative to the overlay, on both X11 and Wayland.
        anchor_frame = gtk_event_box_new();
        g_object_set_data(G_OBJECT(anchor_frame), "domiro-anchor-owner", this);
        g_signal_connect(anchor_frame, "destroy", G_CALLBACK(anchor_destroyed), this);
        auto* overlay = gtk_bin_get_child(GTK_BIN(host));
        g_signal_connect_object(overlay, "get-child-position", G_CALLBACK(child_position), G_OBJECT(anchor_frame), GConnectFlags(0));
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), anchor_frame);
        mount_controls(anchor_frame, rectangle.width, rectangle.height);
    }

    void unmount_control(std::size_t i) {
        auto* control = controls[i];
        if (!control) return;
        if (owned_selection && owned_selection->node == def.nodes[i].id) owned_selection.reset();
        if (gtk_window_get_focus(GTK_WINDOW(window)) == control)
            gtk_window_set_focus(GTK_WINDOW(window), nullptr);
        if (restore_focus == control) restore_focus = nullptr;
        controls[i] = nullptr;
        // Disconnect even if an external reference keeps the destroyed
        // GObject alive. It can never call this panel after unmount.
        g_signal_handlers_disconnect_by_data(control, this);
        g_object_set_data(G_OBJECT(control), "domiro-control-index", nullptr);
        gtk_widget_destroy(control);
    }

    void mount_control(std::size_t i) {
        const auto& node = def.nodes[i];
        const char* label = node.label.c_str();
        GtkWidget* control;
        switch (node.kind) {
        case Kind::Text:
            control = gtk_label_new(label);
            gtk_label_set_xalign(GTK_LABEL(control), 0);
            if (node.selectable) {
                gtk_label_set_selectable(GTK_LABEL(control), TRUE);
                g_signal_connect(control,"event",G_CALLBACK(manual_selection),this);
                gtk_label_set_line_wrap(GTK_LABEL(control), TRUE);
                gtk_label_set_line_wrap_mode(GTK_LABEL(control), PANGO_WRAP_WORD_CHAR);
            } else gtk_label_set_ellipsize(GTK_LABEL(control), PANGO_ELLIPSIZE_END);
            break;
        case Kind::TextInput:
            control = gtk_entry_new();
            gtk_entry_set_placeholder_text(GTK_ENTRY(control), label);
            gtk_entry_set_max_length(GTK_ENTRY(control), 4096);
            atk_object_set_name(gtk_widget_get_accessible(control), label);
            g_signal_connect(control, "preedit-changed", G_CALLBACK(preedit), this);
            g_signal_connect(control, "activate", G_CALLBACK(activated), this);
            g_signal_connect(control, "changed", G_CALLBACK(changed), this);
            break;
        case Kind::Button:
            control = gtk_button_new_with_label(label);
            g_signal_connect(control, "clicked", G_CALLBACK(clicked), this);
            break;
        case Kind::ScrollList:
            viewports[i] = std::make_unique<GtkScrollViewport>();
            control = viewports[i]->create(node.scroll.value_or(ScrollOptions{}));
            if (!node.label.empty()) atk_object_set_name(gtk_widget_get_accessible(control), label);
            break;
        default: return;
        }
        controls[i] = control;
        if (node.kind != Kind::ScrollList) gtk_appearance(control, node.appearance);
        g_object_set_data(G_OBJECT(control), "domiro-control-index", GUINT_TO_POINTER(static_cast<unsigned>(i + 1)));
        if (node.focusable()) {
            g_signal_connect(control, "focus-in-event", G_CALLBACK(focus), this);
            g_signal_connect(control, "focus-out-event", G_CALLBACK(focus), this);
            if (node.kind == Kind::TextInput) keys(control);
        }
        const auto owner = scroll_parent(i);
        if (owner == none) gtk_fixed_put(GTK_FIXED(fixed), control, 0, 0);
        else gtk_layout_put(viewports[owner]->content, control, 0, 0);
    }

    void mount_controls(GtkWidget* parent, int width, int height) {
        fixed = GTK_WIDGET(g_object_new(panel_fixed_get_type(), nullptr));
        reinterpret_cast<PanelFixed*>(fixed)->panel = this;
        gtk_container_add(GTK_CONTAINER(parent), fixed);
        for (std::size_t i = 0; i < def.nodes.size(); ++i) mount_control(i);
        allocate({0, 0, width, height});
        if (failure) return;
        gtk_widget_show(fixed);
    }

    void allocate(const GtkAllocation& allocation) {
        if (allocation.width != computed_width || allocation.height != computed_height) {
            layout.compute(static_cast<float>(allocation.width), static_cast<float>(allocation.height));
            bool measured = false;
            for (std::size_t i=0; i<controls.size(); ++i) {
                const auto& n = def.nodes[i];
                if (!n.selectable || !controls[i] || n.style.height != DOMIRO_UI_LAYOUT_AUTO) continue;
                const auto& b = layout.box(i);
                if (!b.visible || b.width <= 0) continue;
                auto* pango = pango_layout_copy(gtk_label_get_layout(GTK_LABEL(controls[i])));
                pango_layout_set_width(pango, std::max(1,static_cast<int>(std::floor(b.width))) * PANGO_SCALE);
                pango_layout_set_ellipsize(pango, PANGO_ELLIPSIZE_NONE);
                pango_layout_set_wrap(pango, PANGO_WRAP_WORD_CHAR);
                int height{};
                pango_layout_get_pixel_size(pango, nullptr, &height);
                g_object_unref(pango);
                if (std::fabs(b.height-height) < 0.5) continue;
                layout.set_text_height(i, static_cast<float>(height));
                measured = true;
            }
            if (measured) layout.compute(static_cast<float>(allocation.width), static_cast<float>(allocation.height));
            computed_width = allocation.width;
            computed_height = allocation.height;
            std::vector<std::pair<int,int>> extents(viewports.size());
            for (std::size_t j=0; j<def.nodes.size(); ++j) {
                const auto owner = scroll_parent(j);
                const auto& b = layout.box(j);
                if (owner == none || !b.visible) continue;
                const auto& base = layout.box(owner);
                auto& [right,bottom] = extents[owner];
                right = std::max(right, static_cast<int>(std::ceil(b.x+b.width-base.x)));
                bottom = std::max(bottom, static_cast<int>(std::ceil(b.y+b.height-base.y)));
            }
            for (std::size_t i=0; i<viewports.size(); ++i) if (viewports[i])
                viewports[i]->extent(extents[i].first,extents[i].second);
        }
        for (std::size_t i = 0; i < controls.size(); ++i) {
            auto control = controls[i];
            if (!control) continue;
            const auto& b = layout.box(i);
            const auto x = static_cast<int>(std::lround(b.x));
            const auto y = static_cast<int>(std::lround(b.y));
            const auto w = static_cast<int>(std::lround(b.x + b.width)) - x;
            const auto h = static_cast<int>(std::lround(b.y + b.height)) - y;
            if (!b.visible || w <= 0 || h <= 0) {
                if (gtk_widget_has_focus(control)) gtk_window_set_focus(GTK_WINDOW(window), nullptr);
                if (can_set_presence(def.nodes[i]) && gtk_widget_get_can_focus(control)) {
                    gtk_widget_set_can_focus(control, FALSE);
                    gtk_widget_set_sensitive(control, FALSE);
                }
                gtk_widget_hide(control);
                continue;
            }
            if (can_set_presence(def.nodes[i]) && !gtk_widget_get_can_focus(control)) {
                gtk_widget_set_sensitive(control, TRUE);
                gtk_widget_set_can_focus(control, TRUE);
            }
            gtk_widget_show(control);
            const auto owner = scroll_parent(i);
            if (owner != none) {
                const auto& base = layout.box(owner);
                auto* canvas = viewports[owner]->content;
                const int left = x - std::lround(base.x), top = y - std::lround(base.y);
                int px = 0, py = 0, pw = 0, ph = 0;
                gtk_container_child_get(GTK_CONTAINER(canvas), control, "x", &px, "y", &py, nullptr);
                gtk_widget_get_size_request(control, &pw, &ph);
                if (px != left || py != top) gtk_layout_move(canvas, control, left, top);
                if (pw != w || ph != h) gtk_widget_set_size_request(control, w, h);
                continue; // GtkLayout allocates these in scrolled content coordinates.
            }
            GtkAllocation child{allocation.x + x, allocation.y + y, w, h};
            gtk_widget_size_allocate(control, &child);
        }
    }
};

void panel_fixed_init(PanelFixed* fixed) { gtk_widget_set_has_window(GTK_WIDGET(fixed), FALSE); }
void unconstrained(GtkWidget*, gint* minimum, gint* natural) { *minimum = *natural = 1; }
void allocate(GtkWidget* widget, GtkAllocation* allocation) {
    gtk_widget_set_allocation(widget, allocation);
    auto* panel = reinterpret_cast<PanelFixed*>(widget)->panel;
    if (panel) panel->callback([&] { panel->allocate(*allocation); });
}
void panel_fixed_class_init(PanelFixedClass* cls) {
    auto* widget = GTK_WIDGET_CLASS(cls);
    widget->get_preferred_width = unconstrained;
    widget->get_preferred_height = unconstrained;
    widget->size_allocate = allocate;
}
} // namespace

int run_gtk3(const Definition& def, int width, int height, std::string id, Emit emit, LocalControlHandler handler) {
    if (!gtk_init_check(nullptr, nullptr)) throw std::runtime_error("GTK display unavailable");
    Panel panel(def, std::move(id), std::move(emit));
    panel.set_local_handler(std::move(handler));
    panel.mount(width, height);
    if (!panel.failure) panel.show();
    if (!panel.failure) gtk_main();
    if (panel.failure) std::rethrow_exception(panel.failure);
    return 0;
}

std::unique_ptr<Popup> mount_popup(std::string id, std::shared_ptr<const Definition> def,
                                   Emit emit, int width, int height, bool borderless) {
    if (!def || width <= 0 || height <= 0) throw std::invalid_argument("invalid panel definition or size");
    if (borderless) throw std::invalid_argument("borderless native popup requires Windows");
    if (!gdk_display_get_default()) throw std::runtime_error("GTK display must be initialized before mounting");
    auto panel = std::make_unique<Panel>(*def, std::move(id), std::move(emit));
    panel->standalone = false;
    panel->mount(width, height);
    panel->check();
    return panel;
}

std::string_view anchor_unsupported(AnchorHost host) {
    if (!host.viewport || !GTK_IS_WINDOW(host.viewport)) return "missing GTK viewport";
    if (!host.focusable_canvas || !gtk_window_get_accept_focus(host.viewport) ||
        gtk_window_get_window_type(host.viewport) != GTK_WINDOW_TOPLEVEL ||
        !gtk_widget_is_sensitive(GTK_WIDGET(host.viewport)))
        return "viewport is not a regular focusable GTK canvas";
    auto* overlay = gtk_bin_get_child(GTK_BIN(host.viewport));
    if (!GTK_IS_OVERLAY(overlay) || !gtk_bin_get_child(GTK_BIN(overlay)))
        return "GTK anchor requires a GtkOverlay with a main scene child";
    return {};
}

std::unique_ptr<AnchoredPanel> mount_anchored(AnchorHost host, AnchorRect rectangle, std::string id,
    std::shared_ptr<const Definition> def, Emit emit) {
    if (const auto reason = anchor_unsupported(host); !reason.empty())
        throw std::invalid_argument(std::string(reason));
    if (!def) throw std::invalid_argument("invalid panel definition");
    auto panel = std::make_unique<Panel>(*def, std::move(id), std::move(emit));
    panel->mount_anchor(host.viewport, rectangle);
    panel->check();
    return panel;
}
} // namespace domiro::panel
