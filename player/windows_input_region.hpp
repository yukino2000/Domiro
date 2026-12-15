// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <algorithm>
#include <optional>
#include <vector>
#include <utility>

namespace domiro::player {
namespace input_region_detail {

struct Desktop {
    HWND icons{}, root{};
    DWORD owner{};
};

inline bool has_class(HWND window, const wchar_t* expected) {
    wchar_t name[64]{};
    return GetClassNameW(window, name, ARRAYSIZE(name)) && lstrcmpW(name, expected) == 0;
}

inline Desktop desktop() {
    const auto shell = GetShellWindow();
    DWORD pid{};
    if (!shell || !has_class(shell, L"Progman") || !GetWindowThreadProcessId(shell, &pid)) return {};
    const auto belongs = [pid](HWND window) {
        DWORD owner{};
        return window && GetWindowThreadProcessId(window, &owner) && owner == pid;
    };
    // The icon view lives directly in Progman or in an Explorer WorkerW.
    // Unknown shell layouts must not have their pointer input intercepted.
    auto root = GetTopWindow(nullptr);
    for (unsigned i = 0; root && i < 4096; ++i, root = GetWindow(root, GW_HWNDNEXT)) {
        if (root != shell && (!has_class(root, L"WorkerW") || !belongs(root))) continue;
        const auto view = FindWindowExW(root, nullptr, L"SHELLDLL_DefView", nullptr);
        if (!belongs(view)) continue;
        const auto list = FindWindowExW(view, nullptr, L"SysListView32", nullptr);
        if (belongs(list) && IsWindowVisible(list) && !(GetWindowLongPtrW(root, GWL_EXSTYLE) & WS_EX_TOPMOST))
            return {list, root, pid};
    }
    return {};
}

inline bool cloaked(HWND window) {
    struct Dwm {
        HMODULE library = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        decltype(&DwmGetWindowAttribute) get = library ?
            reinterpret_cast<decltype(get)>(GetProcAddress(library, "DwmGetWindowAttribute")) : nullptr;
        ~Dwm() { if (library) FreeLibrary(library); }
    };
    static const Dwm dwm;
    DWORD hidden{};
    return dwm.get && SUCCEEDED(dwm.get(window, DWMWA_CLOAKED, &hidden, sizeof(hidden))) && hidden;
}

// WindowFromPoint respects layered alpha holes and window regions. A desktop
// can be exposed while another application has focus. Only the icon view or
// our own hit proxy qualifies; the MSAA check still excludes desktop items.
inline bool exposed(Desktop desktop, HWND proxy, POINT point, HWND& after) {
    after = HWND_TOP;
    if (!desktop.root || !IsWindowVisible(desktop.icons) || IsIconic(desktop.root) || cloaked(desktop.root)) return false;
    RECT bounds{};
    if (!GetWindowRect(desktop.icons, &bounds) || !PtInRect(&bounds, point)) return false;
    const auto hit = WindowFromPoint(point);
    if (!hit || (hit != desktop.icons && hit != proxy)) return false;

    // Stay immediately above the icon plane, below other applications.
    // Do not insert after ourselves or inherit the topmost band.
    auto previous = GetWindow(desktop.root, GW_HWNDPREV);
    if (proxy && previous == proxy) previous = GetWindow(proxy, GW_HWNDPREV);
    if (previous && !(GetWindowLongPtrW(previous, GWL_EXSTYLE) & WS_EX_TOPMOST)) after = previous;
    return true;
}

inline bool scene_extent(HWND scene, bool wallpaper, RECT& extent) {
    if (!IsWindowVisible(scene) || IsIconic(scene) || !GetClientRect(scene, &extent) ||
        IsRectEmpty(&extent)) return false;
    // A detached child is not an eligible wallpaper input surface.
    if (wallpaper && !(GetWindowLongPtrW(scene, GWL_STYLE) & WS_CHILD)) return false;
    POINT origin{extent.left, extent.top};
    return ClientToScreen(scene, &origin) && OffsetRect(&extent, origin.x, origin.y);
}

struct ScreenRegion {
    static constexpr std::size_t limit = 64;
    std::vector<RECT> parts;
    RECT scene{}, bounds{};

    bool contains(POINT point) const {
        if (!PtInRect(&bounds, point)) return false;
        for (const auto& part : parts) if (PtInRect(&part, point)) return true;
        return false;
    }

    bool same_parts(const ScreenRegion& other) const {
        return parts.size() == other.parts.size() &&
            std::equal(parts.begin(), parts.end(), other.parts.begin(),
                       [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; });
    }
};

inline void clip_regions(ScreenRegion& region, const std::vector<RECT>& declared) {
    region.parts.clear();
    region.bounds = {};
    if (declared.size() > ScreenRegion::limit) return;
    if (region.parts.capacity() < declared.size()) region.parts.reserve(declared.size());
    const RECT local{0, 0, region.scene.right - region.scene.left, region.scene.bottom - region.scene.top};
    for (const auto& rect : declared) {
        RECT part;
        if (!IntersectRect(&part, &local, &rect)) continue;
        OffsetRect(&part, region.scene.left, region.scene.top);
        region.parts.push_back(part);
        UnionRect(&region.bounds, &region.bounds, &part);
    }
}

struct Accessible {
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IAccessible* object{};
    const HWND window;
    explicit Accessible(HWND list) : window(list) {
        if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return;
        DWORD_PTR ignored{};
        // Avoid known hung/busy windows before asking the read-only MSAA provider.
        if (!SendMessageTimeoutW(list, WM_NULL, 0, 0, SMTO_BLOCK | SMTO_ABORTIFHUNG, 10, &ignored)) return;
        if (FAILED(AccessibleObjectFromWindow(list, OBJID_CLIENT, __uuidof(IAccessible),
                                             reinterpret_cast<void**>(&object)))) object = nullptr;
    }
    ~Accessible() {
        if (object) object->Release();
        if (SUCCEEDED(apartment)) CoUninitialize();
    }
    Accessible(const Accessible&) = delete;
    Accessible& operator=(const Accessible&) = delete;
};

inline VARIANT child(LONG index) {
    VARIANT value{};
    value.vt = VT_I4;
    value.lVal = index;
    return value;
}

inline bool blank(IAccessible& view, POINT point) {
    VARIANT hit{};
    const auto result = view.accHitTest(point.x, point.y, &hit);
    // Child IDs/objects are occupied; an empty/failed reply is ambiguous.
    const bool self = result == S_OK && hit.vt == VT_I4 && hit.lVal == CHILDID_SELF;
    VariantClear(&hit);
    return self;
}

inline bool icon_bounds(IAccessible& view, std::vector<RECT>& boxes) {
    VARIANT role{};
    const auto result = view.get_accRole(child(CHILDID_SELF), &role);
    const bool list = result == S_OK && role.vt == VT_I4 && role.lVal == ROLE_SYSTEM_LIST;
    VariantClear(&role);
    struct Children {
        VARIANT values[512]{};
        LONG used{};
        ~Children() { for (LONG i = 0; i < used && i < 512; ++i) VariantClear(values + i); }
    } children;
    LONG count{};
    if (!list || view.get_accChildCount(&count) != S_OK || count < 0 || count > 512) return false;
    // Explorer is not required to expose consecutive integer child IDs.
    if (count && (AccessibleChildren(&view, 0, count, children.values, &children.used) != S_OK ||
                  children.used != count)) return false;
    boxes.clear();
    for (LONG i = 0; i < count; ++i) {
        auto id = children.values[i];
        IAccessible* item = &view;
        if (id.vt == VT_DISPATCH && id.pdispVal) {
            if (FAILED(id.pdispVal->QueryInterface(__uuidof(IAccessible), reinterpret_cast<void**>(&item)))) return false;
            id = child(CHILDID_SELF);
        } else if (id.vt != VT_I4 || id.lVal <= CHILDID_SELF) return false;
        LONG x{}, y{}, w{}, h{};
        const bool located = item->accLocation(&x, &y, &w, &h, id) == S_OK && w > 0 && h > 0;
        bool hidden = false;
        if (!located) {
            VARIANT state{};
            hidden = item->get_accState(id, &state) == S_OK && state.vt == VT_I4 &&
                     (state.lVal & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN));
            VariantClear(&state);
        }
        if (item != &view) item->Release();
        if (hidden) continue;
        if (!located || w > 65536 || h > 65536 || x < -65536 || y < -65536 || x > 65536 || y > 65536) return false;
        RECT box{x, y, x + w, y + h};
        InflateRect(&box, 2, 2);
        boxes.push_back(box);
    }
    LONG finalCount{};
    return view.get_accChildCount(&finalCount) == S_OK && finalCount == count;
}

inline bool shape(HWND window, const RECT& bounds, const std::vector<RECT>& parts, const std::vector<RECT>& icons) {
    const RECT first = parts.empty() ? RECT{} : parts.front();
    const auto region = parts.empty() ? CreateRectRgn(0, 0, 0, 0) :
        CreateRectRgn(first.left - bounds.left, first.top - bounds.top,
                      first.right - bounds.left, first.bottom - bounds.top);
    if (!region) return false;
    HRGN scratch{};
    const auto apply = [&](const RECT& rect, int op) {
        if (!scratch) scratch = CreateRectRgn(0, 0, 0, 0);
        return scratch && SetRectRgn(scratch, rect.left - bounds.left, rect.top - bounds.top,
                                     rect.right - bounds.left, rect.bottom - bounds.top) &&
               CombineRgn(region, region, scratch, op) != ERROR;
    };
    bool okay = true;
    if (!parts.empty()) {
        for (std::size_t i = 1; i < parts.size(); ++i) if (!(okay = apply(parts[i], RGN_OR))) break;
        if (okay) for (const auto& box : icons) {
            RECT overlap;
            if (IntersectRect(&overlap, &bounds, &box) && !(okay = apply(overlap, RGN_DIFF))) break;
        }
    }
    if (scratch) DeleteObject(scratch);
    if (okay && SetWindowRgn(window, region, TRUE)) return true; // The OS owns the region now.
    DeleteObject(region);
    return false;
}

inline HWND create(const RECT& rect, WNDPROC proc, void* context) {
    constexpr wchar_t name[] = L"Domiro.Player.DesktopInputRegion";
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.style = CS_DBLCLKS;
    cls.lpfnWndProc = proc;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    cls.lpszClassName = name;
    if (!RegisterClassExW(&cls)) {
        WNDCLASSEXW existing{};
        existing.cbSize = sizeof(existing);
        if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS || !GetClassInfoExW(instance, name, &existing) ||
            existing.lpfnWndProc != proc || !(existing.style & CS_DBLCLKS)) return nullptr;
    }
    // Do not adopt the scene as an owner: a topmost visual overlay would
    // promote its owned popup into the topmost band. No activation on show.
    const auto window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW, name, L"", WS_POPUP,
        rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance, context);
    if (!window) return nullptr;
    if (SetLayeredWindowAttributes(window, 0, 1, LWA_ALPHA)) return window;
    DestroyWindow(window);
    return nullptr;
}

} // namespace input_region_detail

// GUI-thread owned. WndProc owns focus, capture and dispatch; never poll or
// synthesize keyboard input here. Use accepts() before a new click or activation.
class InputRegion {
public:
    InputRegion() = default;
    ~InputRegion() { reset(); }
    InputRegion(const InputRegion&) = delete;
    InputRegion& operator=(const InputRegion&) = delete;

    HWND hwnd() const { return window_; }
    bool active() const { return active_; }

    void reset() {
        ++epoch_;
        clear_window();
        scene_ = nullptr;
        geometry_.parts.clear();
        desktop_ = {};
        inventoryAt_ = blankAt_ = retryAt_ = 0;
        icons_.clear();
        // Leave the provider alive until a nested MSAA call has returned.
        if (!checking_) {
            const Check guard(checking_);
            access_.reset();
        }
    }

    HWND update(HWND scene, bool wallpaper, const std::vector<RECT>& physicalClientRects, WNDPROC proc, void* context) {
        namespace detail = input_region_detail;
        if (checking_) return window_; // MSAA may re-enter a GUI STA; do not reuse partially sampled state.
        RECT extent;
        if (!proc || !detail::scene_extent(scene, wallpaper, extent)) {
            reset();
            return nullptr;
        }
        if (scene_ != scene || proc_ != proc || context_ != context || wallpaper_ != wallpaper) reset();
        scene_ = scene;
        wallpaper_ = wallpaper;
        proc_ = proc;
        context_ = context;
        pending_.scene = extent;
        detail::clip_regions(pending_, physicalClientRects);
        POINT pointer{};
        if (pending_.parts.empty() || !GetCursorPos(&pointer) || !pending_.contains(pointer)) return withdraw();
        return update_at(detail::desktop(), pointer);
    }

    bool accepts(POINT screen) const {
        namespace detail = input_region_detail;
        if (!window_ || !active_ || checking_) return false;
        RECT current{};
        if (!geometry_.contains(screen) || in_icon_box(screen) ||
            !detail::scene_extent(scene_, wallpaper_, current) || !EqualRect(&current, &geometry_.scene)) return false;
        const auto desktop = detail::desktop();
        HWND after{};
        if (desktop.icons != desktop_.icons || desktop.root != desktop_.root || desktop.owner != desktop_.owner ||
            !detail::exposed(desktop, window_, screen, after)) return false;
        const auto epoch = epoch_;
        const Check guard(checking_);
        return access_ && access_->window == desktop.icons && access_->object &&
               detail::blank(*access_->object, screen) && epoch == epoch_ && active_;
    }

private:
    using Desktop = input_region_detail::Desktop;
    struct Check {
        bool& checking;
        explicit Check(bool& value) : checking(value) { checking = true; }
        ~Check() { checking = false; }
    };

    bool in_icon_box(POINT point) const {
        for (const auto& icon : icons_) if (PtInRect(&icon, point)) return true;
        return false;
    }

    HWND update_at(Desktop desktop, POINT pointer) {
        namespace detail = input_region_detail;
        if (!pending_.contains(pointer)) return withdraw();
        const auto& screen = pending_.bounds;
        HWND after{};
        if (!detail::exposed(desktop, window_, pointer, after)) return withdraw();
        const auto now = GetTickCount64();
        const bool moved = !EqualRect(&screen, &geometry_.bounds);
        const bool changed = !pending_.same_parts(geometry_);
        const bool changedDesktop = desktop.root != desktop_.root || desktop.icons != desktop_.icons ||
                                    desktop.owner != desktop_.owner;
        if (changedDesktop) inventoryAt_ = blankAt_ = retryAt_ = 0;
        if (now < retryAt_) return withdraw();
        const bool refresh = !inventoryAt_ || now - inventoryAt_ >= 250;
        const bool sample = refresh || !blankAt_ || now - blankAt_ >= 125 ||
                            lastPoint_.x != pointer.x || lastPoint_.y != pointer.y;
        if (sample) {
            const auto epoch = epoch_;
            const Check guard(checking_);
            if (changedDesktop || !access_ || access_->window != desktop.icons || !access_->object)
                access_.emplace(desktop.icons);
            const bool ready = access_->object && (!refresh || detail::icon_bounds(*access_->object, sampledIcons_));
            if (epoch != epoch_) return nullptr;
            if (!ready) {
                access_.reset();
                if (epoch != epoch_) return nullptr;
                inventoryAt_ = blankAt_ = 0;
                retryAt_ = GetTickCount64() + 250;
                desktop_ = desktop;
                return withdraw();
            }
            if (refresh) {
                inventoryAt_ = GetTickCount64();
                bool different = icons_.size() != sampledIcons_.size();
                for (std::size_t i = 0; !different && i < icons_.size(); ++i)
                    different = !EqualRect(&icons_[i], &sampledIcons_[i]);
                if (different) {
                    icons_.swap(sampledIcons_);
                    shapeDirty_ = true;
                }
            }
            const bool vacant = !in_icon_box(pointer) && detail::blank(*access_->object, pointer);
            if (epoch != epoch_) return nullptr;
            blank_ = vacant;
            blankAt_ = GetTickCount64();
            lastPoint_ = pointer;
            if (!detail::exposed(desktop, window_, pointer, after)) return withdraw();
        }
        desktop_ = desktop;
        if (!blank_) return withdraw();
        if (!window_ || !IsWindow(window_)) {
            window_ = detail::create(screen, proc_, context_);
            active_ = false;
            if (!window_) return nullptr;
        }
        const bool reshape = !active_ || changed || shapeDirty_;
        const bool reposition = !active_ || moved || after != after_ || GetWindow(window_, GW_HWNDNEXT) != desktop.root;
        const auto window = window_;
        const auto commitEpoch = epoch_;
        const Check guard(checking_);
        active_ = false; // Do not admit reentrant input while Windows changes the shape or its origin.
        if (reshape && !detail::shape(window, screen, pending_.parts, icons_)) {
            clear_window();
            return nullptr;
        }
        if (commitEpoch != epoch_ || window != window_) return nullptr;
        shapeDirty_ = false;
        if (reposition) {
            if (!SetWindowPos(window, after, screen.left, screen.top, screen.right - screen.left, screen.bottom - screen.top,
                              SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW) ||
                (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
                clear_window();
                return nullptr;
            }
        }
        if (commitEpoch != epoch_ || window != window_) return nullptr;
        if (changed) {
            geometry_.parts.swap(pending_.parts);
            geometry_.bounds = screen;
        }
        geometry_.scene = pending_.scene;
        after_ = after;
        active_ = true;
        return window_;
    }

    HWND withdraw() {
        if (window_ && (GetFocus() == window_ || GetCapture() == window_)) {
            const bool wasActive = std::exchange(active_, false);
            if (wasActive && !input_region_detail::shape(window_, geometry_.bounds, {}, {})) {
                clear_window();
                return nullptr;
            }
            return window_; // An empty region cannot steal clicks; focus/capture continues normally.
        }
        clear_window();
        return nullptr;
    }

    void clear_window() {
        active_ = false;
        if (const auto window = std::exchange(window_, nullptr); window && IsWindow(window)) DestroyWindow(window);
        after_ = nullptr;
    }

    HWND window_{}, scene_{}, after_{};
    WNDPROC proc_{};
    void* context_{};
    Desktop desktop_{};
    input_region_detail::ScreenRegion geometry_, pending_;
    POINT lastPoint_{};
    std::optional<input_region_detail::Accessible> access_;
    std::vector<RECT> icons_, sampledIcons_;
    ULONGLONG inventoryAt_{}, blankAt_{}, retryAt_{}, epoch_{};
    bool wallpaper_{}, active_{}, blank_{}, shapeDirty_{};
    mutable bool checking_{};
};

} // namespace domiro::player
