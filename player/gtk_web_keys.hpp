// SPDX-License-Identifier: MIT
#pragma once
#include "live.hpp"
#include <gtk/gtk.h>
#include <linux/input-event-codes.h>
#include <map>
#include <utility>

namespace domiro::player {
class GtkWebKeys {
    Live& live_;
    std::string* error_ = nullptr;
    GtkIMContext* im_ = nullptr;
    GdkRectangle anchor_{};
    std::size_t focus_ = SIZE_MAX;
    std::map<unsigned,std::string> held_;
    bool composing_ = false;
    // GtkIMContextSimple commits even ordinary letters synchronously inside
    // filter_keypress. Route those as physical keys, not a second IME insert.
    const std::string* filtering_ = nullptr;
    bool plain_ = false, imHandled_ = false;

    static std::string code(const GdkEventKey& e) {
        // XKB hardware codes on both GDK backends are evdev positions + 8.
        // Keep the physical code independent from the active keyboard layout.
        const unsigned key=e.hardware_keycode-8u;
        constexpr const char* rows[]={"QWERTYUIOP","ASDFGHJKL","ZXCVBNM"};
        if (key>=KEY_Q && key<=KEY_P) return std::string("Key")+rows[0][key-KEY_Q];
        if (key>=KEY_A && key<=KEY_L) return std::string("Key")+rows[1][key-KEY_A];
        if (key>=KEY_Z && key<=KEY_M) return std::string("Key")+rows[2][key-KEY_Z];
        if (key>=KEY_1 && key<=KEY_0) return "Digit"+std::to_string((key-KEY_1+1)%10);
        if (key>=KEY_F1 && key<=KEY_F10) return "F"+std::to_string(key-KEY_F1+1);
        if (key>=KEY_F13 && key<=KEY_F24) return "F"+std::to_string(key-KEY_F13+13);
        switch (key) {
        case KEY_F11: return "F11";
        case KEY_F12: return "F12";
        case KEY_ESC: return "Escape";
        case KEY_MINUS: return "Minus";
        case KEY_EQUAL: return "Equal";
        case KEY_BACKSPACE: return "Backspace";
        case KEY_TAB: return "Tab";
        case KEY_LEFTBRACE: return "BracketLeft";
        case KEY_RIGHTBRACE: return "BracketRight";
        case KEY_ENTER: return "Enter";
        case KEY_LEFTCTRL: return "ControlLeft";
        case KEY_RIGHTCTRL: return "ControlRight";
        case KEY_SEMICOLON: return "Semicolon";
        case KEY_APOSTROPHE: return "Quote";
        case KEY_GRAVE: return "Backquote";
        case KEY_LEFTSHIFT: return "ShiftLeft";
        case KEY_BACKSLASH: return "Backslash";
        case KEY_102ND: return "IntlBackslash";
        case KEY_COMMA: return "Comma";
        case KEY_DOT: return "Period";
        case KEY_SLASH: return "Slash";
        case KEY_RIGHTSHIFT: return "ShiftRight";
        case KEY_LEFTALT: return "AltLeft";
        case KEY_RIGHTALT: return "AltRight";
        case KEY_SPACE: return "Space";
        case KEY_CAPSLOCK: return "CapsLock";
        case KEY_NUMLOCK: return "NumLock";
        case KEY_SCROLLLOCK: return "ScrollLock";
        case KEY_KP0: return "Numpad0";
        case KEY_KP1: return "Numpad1";
        case KEY_KP2: return "Numpad2";
        case KEY_KP3: return "Numpad3";
        case KEY_KP4: return "Numpad4";
        case KEY_KP5: return "Numpad5";
        case KEY_KP6: return "Numpad6";
        case KEY_KP7: return "Numpad7";
        case KEY_KP8: return "Numpad8";
        case KEY_KP9: return "Numpad9";
        case KEY_KPENTER: return "NumpadEnter";
        case KEY_KPASTERISK: return "NumpadMultiply";
        case KEY_KPSLASH: return "NumpadDivide";
        case KEY_KPMINUS: return "NumpadSubtract";
        case KEY_KPPLUS: return "NumpadAdd";
        case KEY_KPDOT: return "NumpadDecimal";
        case KEY_INSERT: return "Insert";
        case KEY_DELETE: return "Delete";
        case KEY_HOME: return "Home";
        case KEY_END: return "End";
        case KEY_PAGEUP: return "PageUp";
        case KEY_PAGEDOWN: return "PageDown";
        case KEY_UP: return "ArrowUp";
        case KEY_DOWN: return "ArrowDown";
        case KEY_LEFT: return "ArrowLeft";
        case KEY_RIGHT: return "ArrowRight";
        case KEY_LEFTMETA: return "MetaLeft";
        case KEY_RIGHTMETA: return "MetaRight";
        case KEY_COMPOSE: return "ContextMenu";
        case KEY_PAUSE: return "Pause";
        case KEY_SYSRQ: return "PrintScreen";
        default: return "Unidentified";
        }
    }
    static std::string legend(unsigned keyval, const std::string& position) {
        const auto value=gdk_keyval_to_unicode(keyval);
        if (value && !g_unichar_iscntrl(value)) {
            char utf8[6];
            const auto n=g_unichar_to_utf8(value,utf8);
            return {utf8,static_cast<std::size_t>(n)};
        }
        switch (keyval) {
        case GDK_KEY_Shift_L: case GDK_KEY_Shift_R: return "Shift";
        case GDK_KEY_Control_L: case GDK_KEY_Control_R: return "Control";
        case GDK_KEY_Alt_L: case GDK_KEY_Alt_R: return "Alt";
        case GDK_KEY_ISO_Level3_Shift: return "AltGraph";
        case GDK_KEY_Super_L: case GDK_KEY_Super_R: case GDK_KEY_Meta_L: case GDK_KEY_Meta_R: return "Meta";
        case GDK_KEY_KP_Enter: return "Enter";
        case GDK_KEY_KP_Up: return "ArrowUp";
        case GDK_KEY_KP_Down: return "ArrowDown";
        case GDK_KEY_KP_Left: return "ArrowLeft";
        case GDK_KEY_KP_Right: return "ArrowRight";
        case GDK_KEY_KP_Home: return "Home";
        case GDK_KEY_KP_End: return "End";
        case GDK_KEY_KP_Page_Up: return "PageUp";
        case GDK_KEY_KP_Page_Down: return "PageDown";
        case GDK_KEY_KP_Insert: return "Insert";
        case GDK_KEY_KP_Delete: return "Delete";
        default: return position;
        }
    }
    void sendFocus(std::size_t index, bool on) {
        WebInput e{};
        e.type=WebInput::Type::Focus; e.pressed=on;
        live_.web->input(index,std::move(e));
    }
    void ime(unsigned kind, std::string text={}, int cursor=-1) {
        if (focus_==SIZE_MAX) return;
        WebInput e{};
        e.type=WebInput::Type::Ime; e.kind=kind; e.text=std::move(text);
        e.selectionStart=e.selectionEnd=cursor;
        live_.web->input(focus_,std::move(e));
    }
    // GTK counts codepoints; CEF counts UTF-16 units, and the v2 native
    // transport holds 255 units plus NUL. Never split a surrogate pair.
    static const char* chunk(const char* text, int& cursor) {
        auto* end=text;
        int units=0, chars=0, caret=0;
        while (*end) {
            const int n=g_utf8_get_char(end)>0xffff ? 2 : 1;
            if (units+n>255) break;
            units+=n;
            if (chars++<cursor) caret=units;
            end=g_utf8_next_char(end);
        }
        cursor=caret;
        return end;
    }
    void commit(const char* text) {
        if (!text || !*text) return;
        if (!composing_ && !imHandled_ && filtering_ && *filtering_==text) {
            plain_=true;
            return;
        }
        composing_=false;
        imHandled_=true;
        while (*text) {
            int unused=0;
            const auto* end=chunk(text,unused);
            ime(DOMIRO_WEB_IME_COMMIT,std::string(text,end));
            text=end;
        }
    }
    void preedit(bool end) {
        imHandled_=true;
        if (end) {
            if (std::exchange(composing_,false)) ime(DOMIRO_WEB_IME_CANCEL);
            return;
        }
        gchar* raw=nullptr;
        int cursor=0;
        gtk_im_context_get_preedit_string(im_,&raw,nullptr,&cursor);
        std::unique_ptr<gchar,decltype(&g_free)> text(raw,g_free);
        if (!raw || !*raw) return;
        if (!std::exchange(composing_,true)) ime(DOMIRO_WEB_IME_START);
        const char* finish=chunk(raw,cursor);
        ime(DOMIRO_WEB_IME_UPDATE,std::string(raw,finish-raw),cursor);
    }
    void discard() {
        if (!im_) return;
        g_signal_handlers_disconnect_by_data(im_,this);
        gtk_im_context_focus_out(im_);
        gtk_im_context_reset(im_);
        gtk_im_context_set_client_window(im_,nullptr);
        g_clear_object(&im_);
    }
public:
    explicit GtkWebKeys(Live& live) : live_(live) {}
    GtkWebKeys(const GtkWebKeys&)=delete;
    ~GtkWebKeys() { discard(); }
    static unsigned modifiers(unsigned state) {
        unsigned flags=0;
        if (state&GDK_SHIFT_MASK) flags|=DOMIRO_WEB_SHIFT;
        if (state&GDK_CONTROL_MASK) flags|=DOMIRO_WEB_CONTROL;
        if (state&GDK_MOD1_MASK) flags|=DOMIRO_WEB_ALT;
        if (state&(GDK_SUPER_MASK|GDK_META_MASK|GDK_MOD4_MASK)) flags|=DOMIRO_WEB_META;
        return flags;
    }
    void setError(std::string& error) { error_=&error; }
    // v2 does not expose a caret rectangle. Anchor the native candidate
    // list at the last focus click, in the client window's logical units.
    void anchor(double x, double y) {
        anchor_={static_cast<int>(x),static_cast<int>(y),1,1};
        if (im_) gtk_im_context_set_cursor_location(im_,&anchor_);
    }
    void blur() {
        const auto previous=std::exchange(focus_,SIZE_MAX);
        if (previous==SIZE_MAX) return;
        held_.clear();
        composing_=false;
        discard();
        sendFocus(previous,false);
    }
    void focus(GtkWidget* widget, std::size_t index) {
        if (focus_==index) return;
        blur();
        focus_=index;
        sendFocus(index,true);
        im_=gtk_im_multicontext_new();
        gtk_im_context_set_client_window(im_,gtk_widget_get_window(widget));
        g_signal_connect(im_,"commit",G_CALLBACK(+[](GtkIMContext*,const gchar* text,gpointer data) {
            auto& self=*static_cast<GtkWebKeys*>(data);
            try { self.commit(text); } catch (const std::exception& ex) { *self.error_=ex.what(); }
        }),this);
        g_signal_connect(im_,"preedit-changed",G_CALLBACK(+[](GtkIMContext*,gpointer data) {
            auto& self=*static_cast<GtkWebKeys*>(data);
            try { self.preedit(false); } catch (const std::exception& ex) { *self.error_=ex.what(); }
        }),this);
        g_signal_connect(im_,"preedit-end",G_CALLBACK(+[](GtkIMContext*,gpointer data) {
            auto& self=*static_cast<GtkWebKeys*>(data);
            try { self.preedit(true); } catch (const std::exception& ex) { *self.error_=ex.what(); }
        }),this);
        gtk_im_context_focus_in(im_);
        gtk_im_context_set_cursor_location(im_,&anchor_);
    }
    bool key(GdkEventKey& native) {
        const bool down=native.type==GDK_KEY_PRESS;
        const auto physical=native.hardware_keycode;
        WebInput e{};
        e.type=WebInput::Type::Key; e.pressed=down; e.modifiers=modifiers(native.state);
        e.code=code(native); e.key=legend(native.keyval,e.code);
        plain_=false;
        imHandled_=composing_;
        filtering_=down && !(e.modifiers&(DOMIRO_WEB_CONTROL|DOMIRO_WEB_ALT|DOMIRO_WEB_META)) ? &e.key : nullptr;
        const bool filtered=gtk_im_context_filter_keypress(im_,&native);
        filtering_=nullptr;
        if (focus_==SIZE_MAX) return true;
        if (down) {
            if ((filtered || imHandled_) && !plain_) return true;
            e.repeat=!held_.emplace(physical,e.code).second;
        } else {
            const auto found=held_.find(physical);
            if (found==held_.end()) return true;
            e.code=std::move(found->second);
            held_.erase(found);
        }
        live_.web->input(focus_,std::move(e));
        return true;
    }
};
} // namespace domiro::player
