// SPDX-License-Identifier: MIT
#pragma once
#include "windows_input_region.hpp"
#include "windows_web_input.hpp"
#include "../js-host/input_keys.hpp"
#include <windowsx.h>
#include <array>
#include <map>

namespace domiro::player {
// One state machine per subscribed surface. Keys and IME come only from
// that HWND's queue; native panel children still own their own input.
class SurfaceInput {
    using Component = decltype(Live::inputComponents)::value_type;
    struct Press { POINT start{}; bool dragged = false; const Component* owner = nullptr; };
    inline static constexpr const char* names[] = {"left", "right", "middle", "back", "forward"};
    std::array<Press, 5> presses_{};
    std::map<std::string, unsigned, std::less<>> keys_;
    POINT last_{};
    bool over_ = false;
    unsigned held_ = 0;
    LONG width_ = 0, height_ = 0;
    HWND tracked_ = nullptr;
    HWND scene_ = nullptr;
    Live& live_;
    const std::string& surface_;
    const bool desktop_, raw_;
    WebSurfaceInput web_;
    // References into the fixed inventory survive all property commits.
    std::vector<const Component*> components_;
    std::vector<RECT> rectangles_;
    const Component* hovered_ = nullptr;

    static bool modifier(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }
    void send(const char* type, Json data) {
        data["surface"]=surface_;
        // A resize, hover or blur is not permission to query foreign input.
        const auto focus = GetFocus();
        const bool focused = focus && focus == (desktop_ ? proxy.hwnd() : scene_);
        data["shift"] = focused && modifier(VK_SHIFT);
        data["ctrl"] = focused && modifier(VK_CONTROL);
        data["alt"] = focused && modifier(VK_MENU);
        data["meta"] = focused && (modifier(VK_LWIN) || modifier(VK_RWIN));
        live_.dispatchFrameworkBehaviorEvent(type, data);
    }
    void emit(const Component* target, const char* phase, const char* button="none", double wheelX=0, double wheelY=0) {
        Json data={{"phase",phase}, {"button",button}, {"buttons",held_},
            {"x",last_.x}, {"y",last_.y}, {"width",width_}, {"height",height_},
            {"wheelX",wheelX}, {"wheelY",wheelY}};
        if (target) data["component"]=target->id;
        send("input.pointer",std::move(data));
    }
    void pointer(const Component* target, const char* phase, const char* button="none", double wheelX=0, double wheelY=0) {
        if (raw_) emit(nullptr,phase,button,wheelX,wheelY);
        if (target) emit(target,phase,button,wheelX,wheelY);
    }
    void hover(const Component* target) {
        if (hovered_==target) return;
        if (hovered_) emit(hovered_,"leave");
        hovered_=target;
        if (target) emit(target,"enter");
    }
    void key(const char* phase, const std::string& name, unsigned code) {
        send("input.key", {{"phase",phase}, {"key",name}, {"code",code}});
    }
    void keyboard(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (GetFocus() != hwnd || wp < 1 || wp > 254) return;
        const bool extended = (lp & (1u << 24)) != 0;
        unsigned vk = static_cast<unsigned>(wp);
        if (vk == VK_SHIFT) vk = MapVirtualKeyW((lp >> 16) & 255, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT ? VK_RSHIFT : VK_LSHIFT;
        if (vk == VK_CONTROL) vk = extended ? VK_RCONTROL : VK_LCONTROL;
        if (vk == VK_MENU) vk = extended ? VK_RMENU : VK_LMENU;
        const auto name = vk == VK_RETURN && extended ? std::string("NumpadEnter") : behavior::inputKeyName(vk);
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
            if (keys_.erase(name)) key("up",name,vk);
        } else {
            // Don't adopt a key already held when focus arrived.
            if ((lp & (1u << 30)) && !keys_.count(name)) return;
            key(keys_.emplace(name,vk).second ? "down" : "repeat",name,vk);
        }
    }
    void leave() {
        hover(nullptr);
        if (std::exchange(over_,false) && raw_) emit(nullptr,"leave");
        if (!held_) web_.leave();
        tracked_ = nullptr;
    }
    void cancelPointer(HWND hwnd) {
        const auto buttons = std::exchange(held_,0u);
        for (unsigned i=0; i<presses_.size(); ++i)
            if (buttons & (1u<<i)) pointer(presses_[i].owner,"cancel",names[i]);
        if (buttons && hwnd && GetCapture() == hwnd) ReleaseCapture();
    }
    static int index(UINT msg, WPARAM wp) {
        if (msg >= WM_LBUTTONDOWN && msg <= WM_LBUTTONDBLCLK) return 0;
        if (msg >= WM_RBUTTONDOWN && msg <= WM_RBUTTONDBLCLK) return 1;
        if (msg >= WM_MBUTTONDOWN && msg <= WM_MBUTTONDBLCLK) return 2;
        return GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? 3 : 4;
    }
    static RECT rect(const Component& c) {
        const auto& [x,y,w,h]=c.rect;
        return {x,y,x+w,y+h};
    }
    const Component* hit(POINT p) const {
        if (p.x<0 || p.y<0 || p.x>=width_ || p.y>=height_) return nullptr;
        for (auto it=components_.rbegin();it!=components_.rend();++it) {
            const RECT r=rect(**it);
            if (PtInRect(&r,p)) return *it;
        }
        return nullptr;
    }
    void resize(HWND scene) {
        RECT r{};
        if (!GetClientRect(scene,&r) || r.right<=0 || r.bottom<=0) return;
        if (r.right == width_ && r.bottom == height_) return;
        width_=r.right; height_=r.bottom;
        web_.resize(width_,height_);
        if (raw_) emit(nullptr,"resize");
        for (const auto* c : components_) emit(c,"resize");
    }
public:
    InputRegion proxy;
    SurfaceInput(Live& live, const Surface& surface, const std::optional<Camera>& camera,
                 const std::shared_ptr<const std::vector<Triangle>>& geometry) : live_(live),surface_(surface.id),
        desktop_(surface.layer!="regular"),raw_(live.rawPointerSurfaces.count(surface.id)!=0),
        web_(live,!desktop_ && surface.id==live.primary.id,camera,geometry) {
        for (const auto& c : live.inputComponents) if (c.surface==surface_) components_.push_back(&c);
        if (desktop_) rectangles_.reserve(components_.size());
    }
    bool setCursor(HWND hwnd,HWND scene) const {
        POINT p{};
        if(!live_.web||!hwnd||!scene||!GetCursorPos(&p)||WindowFromPoint(p)!=hwnd)
            return false;
        if(desktop_&&!proxy.active())return false;
        if(!ScreenToClient(scene,&p))return false;
        return web_.setCursor(p,hit(p));
    }
    void layout() {
        web_.layout();
        if (over_ && !components_.empty()) hover(hit(last_));
    }
    void cancel(HWND hwnd) {
        web_.cancel();
        for (const auto& [name,vk] : keys_) key("cancel",name,vk);
        keys_.clear();
        cancelPointer(hwnd);
        leave();
    }
    void sync(HWND scene, bool wallpaper, WNDPROC proc, void* context) {
        scene_=scene;
        resize(scene);
        if (!desktop_) return;
        rectangles_.clear();
        for (const auto* c : components_) rectangles_.push_back(rect(*c));
        const auto hwnd=proxy.update(scene,wallpaper,rectangles_,proc,context);
        // A layout change can bring a component under a stationary pointer
        // without any WM_MOUSEMOVE. Never infer hover through an icon or app.
        if (!hwnd || !proxy.active()) { web_.layout(); leave(); return; }
        POINT p{};
        if (!GetCursorPos(&p) || !ScreenToClient(scene,&p)) { web_.layout(); leave(); return; }
        last_=p;
        over_=true;
        layout();
    }
    bool message(HWND hwnd, HWND scene, UINT msg, WPARAM wp, LPARAM lp, bool canCapture) {
        switch(msg) {
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
            keyboard(hwnd,msg,wp,lp);
            return web_.keyboard(hwnd,msg,wp,lp);
        case WM_ACTIVATE: if (LOWORD(wp)==WA_INACTIVE) cancel(hwnd); return false;
        case WM_KILLFOCUS: case WM_CANCELMODE: case WM_NCDESTROY: cancel(hwnd); return false;
        case WM_CAPTURECHANGED: web_.captureLost(); cancelPointer(hwnd); return false;
        case WM_MOUSELEAVE:
            // During capture the coordinates of routed moves are authoritative,
            // even outside the window. Re-arm normal leave tracking on release.
            if (tracked_==hwnd) {
                tracked_=nullptr;
                if (!held_ || GetCapture()!=hwnd) leave();
            }
            return false;
        case WM_SIZE: if (!desktop_ && wp != SIZE_MINIMIZED) resize(scene); return false;
        case WM_MOUSEMOVE: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
        case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: case WM_MBUTTONDBLCLK: case WM_XBUTTONDBLCLK:
        case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: case WM_XBUTTONUP: break;
        default: return web_.keyboard(hwnd,msg,wp,lp);
        }
        const bool wheel = msg==WM_MOUSEWHEEL || msg==WM_MOUSEHWHEEL;
        POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (!wheel && !ClientToScreen(hwnd,&screen)) return false;
        POINT p=screen;
        if (!ScreenToClient(scene,&p)) return false;
        const auto* target=hit(p);
        const bool inside=desktop_ ? target!=nullptr : p.x>=0 && p.y>=0 && p.x<width_ && p.y<height_;
        // The native shape clips moves. Recheck the live icon at discrete
        // actions, not on every high-frequency mouse move or captured release.
        if (!held_ && (!inside || (desktop_ && msg!=WM_MOUSEMOVE && !proxy.accepts(screen)))) {
            leave();
            return false;
        }
        last_=p;
        if (inside) {
            if (tracked_!=hwnd && (!held_ || msg==WM_LBUTTONUP || msg==WM_RBUTTONUP ||
                                   msg==WM_MBUTTONUP || msg==WM_XBUTTONUP)) {
                TRACKMOUSEEVENT tracking{sizeof(tracking),TME_LEAVE,hwnd,0};
                if (TrackMouseEvent(&tracking)) tracked_=hwnd;
            }
            if (!std::exchange(over_,true) && raw_) emit(nullptr,"enter");
            hover(target);
        } else leave();
        if (wheel) {
            const double delta=double(GET_WHEEL_DELTA_WPARAM(wp))/WHEEL_DELTA;
            pointer(target,"wheel","none",msg==WM_MOUSEHWHEEL ? delta : 0,msg==WM_MOUSEWHEEL ? delta : 0);
            return inside && (desktop_ ? !held_ || proxy.accepts(screen) : WindowFromPoint(screen)==hwnd) &&
                web_.wheel(hwnd,p,target,msg==WM_MOUSEHWHEEL,GET_WHEEL_DELTA_WPARAM(wp));
        }
        const auto dragged=[&](const Press& b){
            return std::abs(p.x-b.start.x)>=GetSystemMetrics(SM_CXDRAG) ||
                   std::abs(p.y-b.start.y)>=GetSystemMetrics(SM_CYDRAG);
        };
        if (msg==WM_MOUSEMOVE) {
            if (!held_) pointer(target,"move");
            for (unsigned i=0;i<presses_.size();++i) if (held_ & (1u<<i)) {
                presses_[i].dragged |= dragged(presses_[i]);
                pointer(presses_[i].owner,"drag",names[i]);
            }
            return web_.move(hwnd,p,target,inside,!canCapture || held_!=0);
        }
        const int i=index(msg,wp);
        const unsigned mask=1u<<i;
        if (msg==WM_LBUTTONUP || msg==WM_RBUTTONUP || msg==WM_MBUTTONUP || msg==WM_XBUTTONUP) {
            if (!(held_ & mask)) return false;
            const bool consumed=web_.up(hwnd,p,i,inside,target);
            held_ &= ~mask;
            pointer(presses_[i].owner,"up",names[i]);
            if (inside && !presses_[i].dragged && !dragged(presses_[i]))
                pointer(presses_[i].owner==target ? target : nullptr,"click",names[i]);
            if (!held_ && canCapture && GetCapture()==hwnd) ReleaseCapture();
            return consumed;
        } else {
            if (!inside) return false;
            const bool outsideComponents=!desktop_ && !raw_ && !target && !components_.empty();
            if (outsideComponents && !live_.web && !held_) return false;
            if (GetFocus()!=hwnd) SetFocus(hwnd);
            const bool consumed=web_.down(hwnd,p,target,i,!canCapture || held_!=0);
            if (outsideComponents && !consumed && !held_) return false;
            if (canCapture && !held_) SetCapture(hwnd);
            presses_[i]={p,false,target};
            held_|=mask;
            pointer(target,"down",names[i]);
            if (msg==WM_LBUTTONDBLCLK || msg==WM_RBUTTONDBLCLK || msg==WM_MBUTTONDBLCLK || msg==WM_XBUTTONDBLCLK)
                pointer(target,"doubleClick",names[i]);
            return consumed;
        }
    }
};
} // namespace domiro::player
