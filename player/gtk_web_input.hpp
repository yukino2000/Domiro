// SPDX-License-Identifier: MIT
#pragma once
#include "gtk_web_hit.hpp"
#include "gtk_web_keys.hpp"

namespace domiro::player {
class GtkWebInput {
    using Point = GtkWebHit::Point;
    using Target = GtkWebHit::Target;
    Live& live_;
    GtkWebHit hit_;
    GtkWebKeys keys_;
    GtkWidget* content_ = nullptr; // Borrowed until unmap.
    std::optional<WebPages::Cursor> cursor_;
    std::size_t clicked_ = SIZE_MAX, capture_ = SIZE_MAX;
    unsigned held_ = 0;
    bool inside_ = false;
    Point last_{};
    Target hover_{};

    void pointer(Target at, unsigned kind, unsigned state = 0, unsigned button = 0, float dx = 0, float dy = 0) {
        if (at.index == SIZE_MAX) return;
        WebInput e{};
        e.type=WebInput::Type::Pointer; e.kind=kind; e.button=button;
        e.x=at.x; e.y=at.y; e.dx=dx; e.dy=dy;
        e.modifiers=GtkWebKeys::modifiers(state);
        live_.web->input(at.index,std::move(e));
    }
    void hover(Target at) {
        if (at.index!=hover_.index) pointer(hover_,DOMIRO_WEB_POINTER_LEAVE);
        hover_=at;
        publishCursor();
    }
    void release() {
        const auto index=std::exchange(capture_,SIZE_MAX);
        const auto mask=std::exchange(held_,0u);
        for (unsigned b=DOMIRO_WEB_BUTTON_LEFT; b<=DOMIRO_WEB_BUTTON_FORWARD; ++b)
            if (mask & (1u<<b)) pointer({index,-1,-1},DOMIRO_WEB_POINTER_UP,0,b);
    }
    void cancel() {
        release();
        inside_=false;
        hover({});
        clicked_=SIZE_MAX;
        keys_.blur();
    }
    bool focused() const {
        if (!content_) return false;
        auto* window=gtk_widget_get_toplevel(content_);
        return GTK_IS_WINDOW(window) && gtk_window_has_toplevel_focus(GTK_WINDOW(window)) &&
               (content_==window || gtk_widget_has_focus(content_));
    }
    void focus(std::size_t index) {
        if (index!=clicked_) keys_.blur();
        clicked_=index;
        if (clicked_==SIZE_MAX) return;
        keys_.anchor(last_.x,last_.y);
        if (!GTK_IS_WINDOW(content_)) gtk_widget_grab_focus(content_);
        if (focused()) keys_.focus(content_,clicked_);
    }
    static unsigned button(unsigned value) {
        switch (value) {
        case 1: return DOMIRO_WEB_BUTTON_LEFT;
        case 2: return DOMIRO_WEB_BUTTON_MIDDLE;
        case 3: return DOMIRO_WEB_BUTTON_RIGHT;
        case 8: return DOMIRO_WEB_BUTTON_BACK;
        case 9: return DOMIRO_WEB_BUTTON_FORWARD;
        default: return DOMIRO_WEB_BUTTON_NONE;
        }
    }
    bool click(const GdkEventButton& event) {
        const bool down=event.type==GDK_BUTTON_PRESS;
        const auto b=button(event.button);
        if (!b) return held_!=0;
        const auto mask=1u<<b;
        if (!down && !(held_&mask)) return false;
        last_={event.x,event.y};
        const auto visible=hit_.target(last_);
        const auto at=held_ ? hit_.captured(capture_,last_,visible) : visible;
        if (down) {
            if (held_&mask) return true;
            inside_=true;
            focus(at.index);
            hover(at);
            if (at.index==SIZE_MAX) return false;
            capture_=at.index;
            held_|=mask;
            pointer(at,DOMIRO_WEB_POINTER_DOWN,event.state,b);
        } else {
            held_&=~mask;
            pointer(at,DOMIRO_WEB_POINTER_UP,event.state,b);
            if (!held_) {
                capture_=SIZE_MAX;
                hover(inside_ ? visible : Target{});
            }
        }
        return true;
    }
    bool wheel(const GdkEventScroll& e) {
        const auto at=hit_.target({e.x,e.y});
        if (at.index==SIZE_MAX || (held_ && at.index!=capture_)) return false;
        double x=0, y=0;
        switch (e.direction) {
        case GDK_SCROLL_UP: y=-1; break;
        case GDK_SCROLL_DOWN: y=1; break;
        case GDK_SCROLL_LEFT: x=-1; break;
        case GDK_SCROLL_RIGHT: x=1; break;
        case GDK_SCROLL_SMOOTH: x=e.delta_x; y=e.delta_y; break;
        default: return false;
        }
        // GDK positive scroll is down/right; CEF positive is up/left.
        if (x || y) pointer(at,DOMIRO_WEB_POINTER_WHEEL,e.state,0,float(-48*x),float(-48*y));
        return true;
    }
    bool event(GtkWidget* widget, GdkEvent* e) {
        if (!e) {
            content_=nullptr;
            cursor_.reset();
            cancel();
            return false;
        }
        content_=widget;
        switch (e->type) {
        case GDK_GRAB_BROKEN: cancel(); return false;
        case GDK_FOCUS_CHANGE:
            if (!e->focus_change.in) cancel();
            else if (hit_.available(clicked_)) keys_.focus(widget,clicked_);
            return false;
        case GDK_KEY_PRESS: case GDK_KEY_RELEASE:
            if (!hit_.available(clicked_) || !focused()) { cancel(); return false; }
            keys_.focus(widget,clicked_);
            return keys_.key(e->key);
        case GDK_LEAVE_NOTIFY:
            inside_=false;
            if (!held_) hover({});
            return false;
        case GDK_ENTER_NOTIFY: case GDK_MOTION_NOTIFY: {
            const bool enter=e->type==GDK_ENTER_NOTIFY;
            if (enter || !held_) inside_=true;
            last_=enter ? Point{e->crossing.x,e->crossing.y} : Point{e->motion.x,e->motion.y};
            const auto visible=hit_.target(last_);
            const auto at=held_ ? hit_.captured(capture_,last_,visible) : visible;
            hover(at);
            pointer(at,DOMIRO_WEB_POINTER_MOVE,enter ? e->crossing.state : e->motion.state);
            return !enter && (held_ || at.index!=SIZE_MAX);
        }
        case GDK_BUTTON_PRESS: case GDK_BUTTON_RELEASE: return click(e->button);
        case GDK_SCROLL: return wheel(e->scroll);
        default: return false;
        }
    }
public:
    GtkWebInput(Live& live, const Surface& spec, const std::optional<Camera>& camera,
                const std::shared_ptr<const std::vector<Triangle>>& geometry)
        : live_(live), hit_(live,spec,camera,geometry), keys_(live) {}
    void bind(desktop::Config& config, std::string& error) {
        if (!hit_.enabled()) return;
        keys_.setError(error);
        config.web_input=[this,&error](GtkWidget* widget,GdkEvent* e) {
            try { return event(widget,e); }
            catch (const std::exception& ex) { error=ex.what(); return true; }
        };
    }
    void appendRegion(std::vector<desktop::Rect>& out) const { hit_.appendRegion(out); }
    void layout(int width, int height, int scale) {
        hit_.resize(width,height,scale);
        if ((held_ && !hit_.available(capture_)) || (clicked_!=SIZE_MAX && !hit_.available(clicked_))) cancel();
        if (!inside_ || held_) return;
        const auto at=hit_.target(last_);
        const bool changed=at.index!=hover_.index || at.x!=hover_.x || at.y!=hover_.y;
        hover(at);
        if (changed) pointer(at,DOMIRO_WEB_POINTER_MOVE);
    }
    void publishCursor() {
        if (!content_) return;
        auto* window=gtk_widget_get_window(content_);
        if (!window) return;
        using Cursor=WebPages::Cursor;
        const auto next=hover_.index==SIZE_MAX ? Cursor::Arrow : live_.web->cursor(hover_.index);
        if (cursor_==next) return;
        auto* cursor=next==Cursor::Arrow ? nullptr : gdk_cursor_new_from_name(gdk_window_get_display(window),
            next==Cursor::Text ? "text" : "pointer");
        gdk_window_set_cursor(window,cursor);
        if (cursor) g_object_unref(cursor);
        cursor_=next;
    }
};
} // namespace domiro::player
