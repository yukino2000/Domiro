// SPDX-License-Identifier: MIT
#pragma once
#include "live.hpp"
#include "web_pages.hpp"
#include "spatial_web_hit.hpp"
#include "../js-host/input_keys.hpp"
#include <imm.h>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

namespace domiro::player {
namespace web_input_detail {
inline bool focused(HWND hwnd) {
    // Route only messages for the active window of this input queue. A
    // process-wide foreground test refers to the input desktop, not this
    // queue (e.g. on a secondary desktop). No polling for keyboard input.
    return hwnd && GetFocus()==hwnd && GetActiveWindow()==GetAncestor(hwnd, GA_ROOT);
}
inline unsigned modifiers() {
    const auto held = [](int vk) { return (GetKeyState(vk) & 0x8000) != 0; };
    return (held(VK_SHIFT) ? DOMIRO_WEB_SHIFT : 0u) |
           (held(VK_CONTROL) ? DOMIRO_WEB_CONTROL : 0u) |
           (held(VK_MENU) ? DOMIRO_WEB_ALT : 0u) |
           (held(VK_LWIN) || held(VK_RWIN) ? DOMIRO_WEB_META : 0u);
}
inline bool prefix(std::string_view text, std::string_view start) {
    return text.substr(0,start.size()) == start;
}
inline std::string utf8(std::wstring_view value) {
    if (value.empty() || value.find(L'\0') != std::wstring_view::npos) return {};
    const int size = static_cast<int>(value.size());
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), size, nullptr, 0, nullptr, nullptr);
    if (!count) return {};
    std::string out(count, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), size, out.data(), count, nullptr, nullptr);
    return out;
}
inline std::string code(unsigned vk, unsigned scan, bool extended) {
    if (vk == VK_RETURN && extended) return "NumpadEnter";
    if (!extended) {
        // Windows VKs follow the active layout; DOM code identifies the key's position.
        constexpr const char* rows[][13] = {
            {"Digit1","Digit2","Digit3","Digit4","Digit5","Digit6","Digit7","Digit8","Digit9","Digit0","Minus","Equal"},
            {"KeyQ","KeyW","KeyE","KeyR","KeyT","KeyY","KeyU","KeyI","KeyO","KeyP","BracketLeft","BracketRight"},
            {"KeyA","KeyS","KeyD","KeyF","KeyG","KeyH","KeyJ","KeyK","KeyL","Semicolon","Quote","Backquote"},
            {"KeyZ","KeyX","KeyC","KeyV","KeyB","KeyN","KeyM","Comma","Period","Slash"},
            {"Numpad7","Numpad8","Numpad9","NumpadSubtract","Numpad4","Numpad5","Numpad6","NumpadAdd",
             "Numpad1","Numpad2","Numpad3","Numpad0","NumpadDecimal"},
        };
        constexpr unsigned first[] = {0x02,0x10,0x1e,0x2c,0x47};
        for (unsigned i=0; i<std::size(rows); ++i)
            if (scan >= first[i] && scan < first[i]+std::size(rows[i]) && rows[i][scan-first[i]])
                return rows[i][scan-first[i]];
        if (scan == 0x2b) return "Backslash";
        if (scan == 0x56) return "IntlBackslash";
    }
    auto name = behavior::inputKeyName(vk);
    return name.empty() || prefix(name,"VK") ? "Unidentified" : name;
}
inline std::string key(unsigned vk, unsigned scan, const std::string& code) {
    switch (vk) {
    case VK_LSHIFT: case VK_RSHIFT: return "Shift";
    case VK_LCONTROL: case VK_RCONTROL: return "Control";
    case VK_LMENU: case VK_RMENU: return "Alt";
    case VK_LWIN: case VK_RWIN: return "Meta";
    case VK_PROCESSKEY: return "Process";
    case VK_PACKET: return "Unidentified";
    case VK_CLEAR: return "Clear";
    case VK_KANA: return "KanaMode";
    case VK_KANJI: return "KanjiMode";
    case VK_CONVERT: return "Convert";
    case VK_NONCONVERT: return "NonConvert";
    default: break;
    }
    BYTE states[256]{};
    if (GetKeyboardState(states)) {
        BYTE printable[256]{};
        std::copy_n(states, std::size(states), printable);
        // Ctrl-only shortcuts still use the key legend, not an ASCII control
        // character. Keep Ctrl+Alt intact so AltGr can produce layout text.
        if ((states[VK_CONTROL] & 0x80) && !(states[VK_MENU] & 0x80)) {
            printable[VK_CONTROL] = printable[VK_LCONTROL] = printable[VK_RCONTROL] = 0;
        }
        wchar_t chars[16]{};
        // Bit 2 keeps the layout/dead-key state owned by TranslateMessage.
        const int count = ToUnicodeEx(vk, scan, printable, chars, static_cast<int>(std::size(chars)), 4, GetKeyboardLayout(0));
        if (count < 0) return "Dead";
        if (count > 0 && chars[0] >= L' ' && chars[0] != 0x7f) {
            auto text = utf8({chars, static_cast<std::size_t>(count)});
            if (!text.empty()) return text;
        }
    }
    if (vk == VK_SPACE) return " ";
    if (vk == VK_RETURN) return "Enter";
    if (vk >= VK_NUMPAD0 && vk <= VK_DIVIDE) return "Unidentified";
    if (prefix(code,"Key") || prefix(code,"Digit") || code == "IntlBackslash" ||
        (vk >= VK_OEM_1 && vk <= VK_OEM_3) || (vk >= VK_OEM_4 && vk <= VK_OEM_8)) return "Unidentified";
    auto name = behavior::inputKeyName(vk);
    return prefix(name,"VK") ? "Unidentified" : name;
}

struct ImmApi {
    HMODULE dll = LoadLibraryExW(L"imm32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    decltype(&ImmGetContext) get = dll ? reinterpret_cast<decltype(get)>(GetProcAddress(dll,"ImmGetContext")) : nullptr;
    decltype(&ImmReleaseContext) release = dll ? reinterpret_cast<decltype(release)>(GetProcAddress(dll,"ImmReleaseContext")) : nullptr;
    decltype(&ImmGetCompositionStringW) string = dll ? reinterpret_cast<decltype(string)>(GetProcAddress(dll,"ImmGetCompositionStringW")) : nullptr;
    decltype(&ImmNotifyIME) notify = dll ? reinterpret_cast<decltype(notify)>(GetProcAddress(dll,"ImmNotifyIME")) : nullptr;
    ~ImmApi() { if (dll) FreeLibrary(dll); }
};
struct ImmContext {
    static const ImmApi& functions() { static const ImmApi api; return api; }
    const ImmApi& api = functions();
    HWND window;
    HIMC handle = api.get && api.release ? api.get(window) : nullptr;
    explicit ImmContext(HWND hwnd) : window(hwnd) {}
    ImmContext(const ImmContext&) = delete;
    ImmContext& operator=(const ImmContext&) = delete;
    ~ImmContext() { if (handle) api.release(window,handle); }
    void cancel() const { if (handle && api.notify) api.notify(handle,NI_COMPOSITIONSTR,CPS_CANCEL,0); }
    LONG cursor() const { return handle && api.string ? api.string(handle,GCS_CURSORPOS,nullptr,0) : -1; }
    std::optional<std::string> text(DWORD which) const {
        if (!handle || !api.string) return std::nullopt;
        const LONG size = api.string(handle,which,nullptr,0);
        if (size < 0 || size > 64*1024 || size % sizeof(wchar_t)) return std::nullopt;
        std::wstring text(size/sizeof(wchar_t),L'\0');
        if (size && api.string(handle,which,text.data(),size) != size) return std::nullopt;
        auto encoded = utf8(text);
        if (size && encoded.empty()) return std::nullopt;
        return encoded;
    }
};
} // namespace web_input_detail

// Only call with coordinates from this surface's WndProc. The native geometry
// decides pointer ownership; moving over a page does not grant it keyboard focus.
class WebSurfaceInput {
    using Component = Live::InputComponent;
    struct Target { std::size_t index = SIZE_MAX; float x = 0, y = 0; };
    static constexpr unsigned buttons[] = {DOMIRO_WEB_BUTTON_LEFT, DOMIRO_WEB_BUTTON_RIGHT,
        DOMIRO_WEB_BUTTON_MIDDLE, DOMIRO_WEB_BUTTON_BACK, DOMIRO_WEB_BUTTON_FORWARD};
    Live& live_;
    const bool raw_;
    const std::optional<Camera>& camera_;
    const std::shared_ptr<const std::vector<Triangle>>& geometry_;
    mutable SpatialWebPicker picker_;
    Viewport viewport_{};
    std::size_t hover_ = SIZE_MAX, focus_ = SIZE_MAX, capture_ = SIZE_MAX;
    HWND focusedWindow_ = nullptr;
    unsigned pressed_ = 0;
    std::map<unsigned,std::string> keys_;
    bool composing_ = false, unicodePacket_ = false;
    wchar_t highSurrogate_ = 0;

    const Component* component(std::size_t index) const {
        for (const auto& c : live_.inputComponents) if (c.canvasIndex == index) return &c;
        return nullptr;
    }
    bool available(std::size_t index) const {
        if (index == SIZE_MAX || !live_.web || !live_.rich || !live_.web->linked(index)) return false;
        const auto count=live_.rich->canvas.quads.size();
        if (index>=count && (index-count>=live_.webFrames.size() || !live_.webFrames[index-count])) return false;
        const auto* linked = component(index);
        return !linked || (linked->rect[2] > 0 && linked->rect[3] > 0);
    }
    Target canvas(std::size_t index, POINT point, bool hit) const {
        if (!available(index)) return {};
        const auto& draw = live_.rich->canvas.quads[index].draw;
        double x, y, w, h;
        if (const auto* linked = component(index)) {
            const auto& r = linked->rect;
            x=double(point.x)-r[0]; y=double(point.y)-r[1]; w=r[2]; h=r[3];
        } else {
            const auto& [xx,xy,yx,yy,tx,ty] = draw.transform;
            const double det = double(xx)*yy - double(yx)*xy;
            if (!det || !std::isfinite(det)) return {};
            const double px=double(point.x)-tx, py=double(point.y)-ty;
            x=(yy*px-yx*py)/det; y=(xx*py-xy*px)/det;
            w=draw.size[0]; h=draw.size[1];
            if (hit && draw.clip) {
                const auto& c=*draw.clip;
                if (point.x<c.x || point.y<c.y || double(point.x)>=double(c.x)+c.width ||
                    double(point.y)>=double(c.y)+c.height) return {};
            }
        }
        if (!(w>0 && h>0) || (hit && !(x>=0 && y>=0 && x<w && y<h))) return {};
        const float u=static_cast<float>(x), v=static_cast<float>(y);
        if (!std::isfinite(u) || !std::isfinite(v)) return {};
        return {index,u,v};
    }
    Target spatial(POINT point, const Component* gate) const {
        if (!live_.web || !live_.rich || live_.webFrames.empty() || !camera_ || !geometry_ ||
            viewport_.width<=0 || viewport_.height<=0) return {};
        const auto count=live_.rich->canvas.quads.size();
        if (gate && (!available(gate->canvasIndex) || gate->canvasIndex<count)) return {};
        if (!gate && std::none_of(live_.spatialSlots.begin(),live_.spatialSlots.end(),[&](std::size_t slot) {
                return !component(count+slot) && available(count+slot);
            })) return {};
        const auto hit=picker_.hit(live_.rich->scene,geometry_,CameraView(*camera_,viewport_),
            point.x+0.5,point.y+0.5,gate ? gate->canvasIndex-count : SIZE_MAX);
        if (!hit) return {};
        const auto index=count+hit->texture;
        if (!gate && (component(index) || !available(index))) return {};
        return {index,hit->x,hit->y};
    }
    Target target(POINT point, const Component* hit) const {
        // A topmost declared component owns the whole native island even if
        // it does not host a page. Never tunnel through it to a raw page.
        if (hit) return hit->spatial ? spatial(point,hit) : canvas(hit->canvasIndex,point,true);
        if (!raw_ || !live_.web || !live_.rich) return {};
        for (std::size_t i=live_.rich->canvas.quads.size(); i-- != 0;)
            if (!component(i)) if (auto t=canvas(i,point,true); t.index != SIZE_MAX) return t;
        return spatial(point,nullptr);
    }
    Target captured(POINT point, const Component* hit, const Target* visible=nullptr) const {
        if (!available(capture_)) return {};
        if (capture_<live_.rich->canvas.quads.size()) return canvas(capture_,point,false);
        const auto at=visible ? *visible : target(point,hit);
        // Keep the original button owner even when the face is no longer
        // visible. Release outside the page, never on the last valid UV.
        return at.index==capture_ ? at : Target{capture_,-1,-1};
    }
    void pointer(Target at, unsigned kind, unsigned button=0, unsigned modifiers=0, float dx=0, float dy=0) {
        if (at.index == SIZE_MAX || !live_.web) return;
        WebInput e{WebInput::Type::Pointer};
        e.kind=kind; e.button=button; e.modifiers=modifiers;
        e.x=at.x; e.y=at.y; e.dx=dx; e.dy=dy;
        live_.web->input(at.index,std::move(e));
    }
    void pageFocus(std::size_t index, bool pressed) {
        if (index == SIZE_MAX || !live_.web) return;
        WebInput e{WebInput::Type::Focus};
        e.pressed=pressed;
        live_.web->input(index,std::move(e));
    }
    void blur() {
        const auto index=std::exchange(focus_,SIZE_MAX);
        const HWND hwnd=std::exchange(focusedWindow_,nullptr);
        const bool composing=std::exchange(composing_,false);
        keys_.clear(); unicodePacket_=false; highSurrogate_=0;
        pageFocus(index,false);
        if (composing && hwnd) web_input_detail::ImmContext{hwnd}.cancel();
    }
    void ime(unsigned kind, std::string text={}, int cursor=-1) {
        WebInput e{WebInput::Type::Ime};
        e.kind=kind; e.text=std::move(text); e.selectionStart=e.selectionEnd=cursor;
        live_.web->input(focus_,std::move(e));
    }
    void setHover(std::size_t index) {
        if (hover_ == index) return;
        const auto previous=std::exchange(hover_,index);
        pointer({previous},DOMIRO_WEB_POINTER_LEAVE);
    }
    void sendKey(UINT msg, WPARAM wp, LPARAM lp) {
        if (wp < 1 || wp > 254) return;
        const auto scan=static_cast<unsigned>((lp >> 16) & 255);
        const bool extended=(lp & (1u<<24)) != 0;
        const bool down=msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN;
        const bool repeat=down && (lp & (1u<<30));
        auto vk=static_cast<unsigned>(wp);
        if (vk == VK_SHIFT) vk=MapVirtualKeyW(scan,MAPVK_VSC_TO_VK_EX)==VK_RSHIFT ? VK_RSHIFT : VK_LSHIFT;
        if (vk == VK_CONTROL) vk=extended ? VK_RCONTROL : VK_LCONTROL;
        if (vk == VK_MENU) vk=extended ? VK_RMENU : VK_LMENU;
        const unsigned physical=scan ? scan+(extended ? 256u : 0u) : 512u+vk;
        auto held=keys_.find(physical);
        if (held==keys_.end()) {
            if (!down || repeat) return; // A key held before the click belongs to the former focus.
            held=keys_.emplace(physical,web_input_detail::code(vk,scan,extended)).first;
        }
        WebInput e{WebInput::Type::Key};
        e.code=held->second; e.key=web_input_detail::key(vk,scan,e.code);
        e.pressed=down; e.repeat=repeat; e.modifiers=web_input_detail::modifiers();
        if (vk == VK_PACKET) unicodePacket_=down;
        if (!down) keys_.erase(held);
        live_.web->input(focus_,std::move(e));
    }
    void commitUnit(wchar_t ch) {
        if (ch >= 0xd800 && ch <= 0xdbff) { highSurrogate_=ch; return; }
        const wchar_t text[] = {std::exchange(highSurrogate_,0),ch};
        auto value=web_input_detail::utf8({text[0] ? text : text+1,text[0] ? 2u : 1u});
        if (!value.empty()) ime(DOMIRO_WEB_IME_COMMIT,std::move(value));
    }
public:
    WebSurfaceInput(Live& live, bool raw, const std::optional<Camera>& camera,
                    const std::shared_ptr<const std::vector<Triangle>>& geometry)
        : live_(live), raw_(raw), camera_(camera), geometry_(geometry) {}
    void resize(int width, int height) { viewport_={width,height}; }
    bool setCursor(POINT p,const Component* hit) const {
        if(!live_.web)return false;
        const auto at=target(p,hit);
        if(at.index==SIZE_MAX)return false;
        const auto style=live_.web->cursor(at.index);
        const auto id=style==WebPages::Cursor::Text ? IDC_IBEAM :
                      style==WebPages::Cursor::Hand ? IDC_HAND : IDC_ARROW;
        const auto cursor=LoadCursor(nullptr,id);
        if(!cursor)return false;
        SetCursor(cursor);
        return true;
    }
    void layout() {
        if (!available(hover_)) setHover(SIZE_MAX);
        if (pressed_ && !available(capture_)) captureLost();
        if (!available(focus_) || !web_input_detail::focused(focusedWindow_)) blur();
    }
    void leave() { setHover(SIZE_MAX); }
    void captureLost() {
        const auto index=std::exchange(capture_,SIZE_MAX);
        const auto held=std::exchange(pressed_,0u);
        if (!held) return;
        if (available(index)) for (unsigned i=0;i<std::size(buttons);++i)
            if (held & (1u<<i)) pointer({index,-1,-1},DOMIRO_WEB_POINTER_UP,buttons[i]);
        leave();
    }
    void cancel() { captureLost(); leave(); blur(); }
    bool move(HWND hwnd, POINT p, const Component* hit, bool inside, bool otherCapture) {
        const bool active=web_input_detail::focused(hwnd);
        if (!active && pressed_) { cancel(); return false; }
        const auto at=pressed_ ? captured(p,hit) : inside && !otherCapture ? target(p,hit) : Target{};
        setHover(at.index);
        pointer(at,DOMIRO_WEB_POINTER_MOVE,0,active ? web_input_detail::modifiers() : 0);
        return pressed_ || at.index != SIZE_MAX;
    }
    bool down(HWND hwnd, POINT p, const Component* hit, unsigned button, bool otherCapture) {
        if (!web_input_detail::focused(hwnd)) { cancel(); return false; }
        const auto at=pressed_ ? captured(p,hit) : !otherCapture ? target(p,hit) : Target{};
        if (at.index != focus_) {
            blur();
            // IMM cancellation can re-enter the WndProc, so recheck focus.
            if (at.index != SIZE_MAX && available(at.index) && web_input_detail::focused(hwnd)) {
                focus_=at.index; focusedWindow_=hwnd; pageFocus(focus_,true);
            }
        }
        if (at.index == SIZE_MAX || focus_ != at.index) return pressed_ != 0;
        capture_=at.index; pressed_|=1u<<button;
        setHover(at.index);
        pointer(at,DOMIRO_WEB_POINTER_DOWN,buttons[button],web_input_detail::modifiers());
        return true;
    }
    bool up(HWND hwnd, POINT p, unsigned button, bool inside, const Component* hit) {
        const auto mask=1u<<button;
        if (!(pressed_ & mask)) return false;
        pressed_ &= ~mask;
        if (web_input_detail::focused(hwnd)) {
            const auto visible=inside ? target(p,hit) : Target{};
            pointer(captured(p,hit,&visible),DOMIRO_WEB_POINTER_UP,buttons[button],web_input_detail::modifiers());
            if (!pressed_) setHover(visible.index);
        } else cancel();
        if (!pressed_) capture_=SIZE_MAX;
        return true;
    }
    bool wheel(HWND hwnd, POINT p, const Component* hit, bool horizontal, short delta) {
        if (!web_input_detail::focused(hwnd)) return false;
        const auto at=target(p,hit);
        if (at.index == SIZE_MAX || (pressed_ && at.index != capture_)) return false;
        UINT amount=0;
        const UINT action=horizontal ? SPI_GETWHEELSCROLLCHARS : SPI_GETWHEELSCROLLLINES;
        if (!SystemParametersInfoW(action,0,&amount,0)) amount=3;
        const auto& quads=live_.rich->canvas.quads;
        const auto distance=[&]() -> float {
            if (at.index<quads.size()) return quads[at.index].draw.size[horizontal ? 0 : 1];
            const auto& texture=live_.rich->scene.textures[at.index-quads.size()];
            return static_cast<float>(horizontal ? texture.width : texture.height);
        };
        const float pixels=static_cast<float>(delta)/WHEEL_DELTA *
            (amount == WHEEL_PAGESCROLL ? distance() : 16.f*amount);
        pointer(at,DOMIRO_WEB_POINTER_WHEEL,0,web_input_detail::modifiers(),horizontal ? -pixels : 0, horizontal ? 0 : pixels);
        return true;
    }
    bool keyboard(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (focus_ == SIZE_MAX || focusedWindow_ != hwnd) return false;
        if (!available(focus_) || !web_input_detail::focused(hwnd)) { cancel(); return false; }
        switch (msg) {
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
            sendKey(msg,wp,lp); return true;
        case WM_IME_STARTCOMPOSITION:
            composing_=true; ime(DOMIRO_WEB_IME_START); return true;
        case WM_IME_ENDCOMPOSITION:
            if (std::exchange(composing_,false)) ime(DOMIRO_WEB_IME_CANCEL);
            return true;
        case WM_IME_COMPOSITION: {
            // A composition started for another page/window cannot commit here.
            if (!composing_) return true;
            const web_input_detail::ImmContext context{hwnd};
            if (lp & GCS_RESULTSTR) {
                if (auto text=context.text(GCS_RESULTSTR)) {
                    composing_=false;
                    ime(DOMIRO_WEB_IME_COMMIT,std::move(*text));
                }
            }
            if (lp & (GCS_COMPSTR|GCS_CURSORPOS)) {
                if (auto text=context.text(GCS_COMPSTR)) {
                    if (!std::exchange(composing_,true)) ime(DOMIRO_WEB_IME_START);
                    ime(DOMIRO_WEB_IME_UPDATE,std::move(*text),context.cursor());
                }
            }
            return true;
        }
        case WM_CHAR: case WM_SYSCHAR:
            // Printable hardware keys have already been sent to the web view.
            // Consuming their translated chars avoids duplicate input.
            if (unicodePacket_) commitUnit(static_cast<wchar_t>(wp));
            return true;
        case WM_UNICHAR:
            if (wp == UNICODE_NOCHAR) return true;
            if (wp > 0xffff && wp <= 0x10ffff) {
                commitUnit(static_cast<wchar_t>(0xd800+((wp-0x10000)>>10)));
                commitUnit(static_cast<wchar_t>(0xdc00+((wp-0x10000)&0x3ff)));
            } else if (wp <= 0xffff && !(wp >= 0xd800 && wp <= 0xdfff)) commitUnit(static_cast<wchar_t>(wp));
            return true;
        case WM_IME_CHAR: case WM_DEADCHAR: case WM_SYSDEADCHAR:
            return true;
        default: return false;
        }
    }
};
} // namespace domiro::player
