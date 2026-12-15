// SPDX-License-Identifier: MIT
#include "popup.hpp"
#include "win32.hpp"
#include "node_transform_win32.hpp"

#include <exception>
#include <iostream>
#include <thread>

using namespace domiro::panel;
namespace {
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
RECT box(HWND child, HWND parent) {
    RECT rect{};
    GetWindowRect(child, &rect);
    MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&rect), 2);
    return rect;
}
std::uint32_t sample(const EmbeddedFrame& frame, LONG x, LONG y) {
    return frame.pixels[static_cast<std::size_t>(y) * frame.stride + x] & 0xffffff;
}
void probe(HDESK desktop) {
    check(SetThreadDesktop(desktop), "cannot enter private desktop");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto source = std::make_shared<const Definition>(Definition::parse(R"({"id":"test","title":"Child property fixture",
      "root":{"id":"root","type":"row","style":{"backgroundColor":"#E2E6EE","gap":80,"padding":40},"children":[
        {"id":"branch","type":"column","transformMode":"snapshot","transform":{"position":[6,0]},"style":{"width":110,"height":68,"backgroundColor":"#1066BB","padding":4},"children":[
          {"id":"label","type":"text","label":"Instrument","style":{"height":22,"color":"#FFFFFF"}},
          {"id":"edit","type":"textInput","label":"Value","style":{"height":30}}
        ]},
        {"id":"sibling","type":"button","label":"Unrelated sibling","style":{"width":120,"height":35,"backgroundColor":"#882211"}}
      ]}})"));
    const auto emit = [](std::string_view) {};
    const auto host = CreateWindowExW(WS_EX_LAYERED, L"STATIC", L"Private host", WS_POPUP | WS_CLIPCHILDREN,
        0, 0, 600, 450, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(host != nullptr, "cannot create host");
    struct Destroy { HWND hwnd; ~Destroy() { DestroyWindow(hwnd); } } destroy{host};
    auto popup = mount_embedded_win32(host, {20, 20, 480, 300}, "node-private", source, emit, [] {});
    popup->show();
    ShowWindow(host, SW_SHOWNA);
    const auto panel = GetWindow(host, GW_CHILD);
    const auto edit = GetDlgItem(panel, 103);
    const auto sibling = GetDlgItem(panel, 104);
    check(edit && sibling, "ordinary edit and sibling HWNDs unavailable");
    const auto base_edit = box(edit, panel), base_sibling = box(sibling, panel);
    const auto dpi = GetDpiForWindow(panel);
    const auto dp = [dpi](int x) { return MulDiv(x, dpi, 96); };
    check(base_edit.left == dp(50), "authored child displacement not applied before mount");
    check(SetWindowTextW(edit, L"0123456789"), "initial edit failed");
    popup->apply_node_transform("edit", {12, 24});
    auto moved = box(edit, panel), same_sibling = box(sibling, panel);
    check(moved.left == base_edit.left + dp(12) && moved.top == base_edit.top + dp(24) &&
          EqualRect(&base_sibling, &same_sibling) && IsWindowVisible(edit), "translation changed sibling or detached live edit");
    SendMessageW(edit, EM_SETSEL, 2, 4);
    SendMessageW(edit, WM_CHAR, L'X', 0);
    wchar_t buffer[32]{};
    GetWindowTextW(edit, buffer, 32);
    check(std::wstring_view(buffer) == L"01X456789", "translated HWND not editable");
    popup->apply_node_transform("edit", {});
    const auto before = embedded_win32_frame(*popup);
    check(before.pixels && before.interactive, "embedded host has no live frame");
    const auto sibling_pixel = sample(before, base_sibling.left + dp(4), base_sibling.top + dp(4));
    const PanelTransform rotated{6, 0, 1, 1, 90};
    popup->apply_node_transform("branch", rotated);
    auto after = embedded_win32_frame(*popup);
    check(after.pixels && after.interactive && GetDlgItem(panel, 103) == edit && IsWindowVisible(edit),
          "rotated subtree detached native HWND or fenced unrelated input");
    const auto branch_top = base_edit.top - dp(26);
    unsigned rotated_pixels = 0;
    for (LONG y = branch_top - dp(18); y < branch_top; ++y)
        for (LONG x = dp(68); x < dp(135); ++x)
            if (sample(after, x, y) == 0x1066bb) ++rotated_pixels;
    check(sample(after, base_sibling.left + dp(4), base_sibling.top + dp(4)) == sibling_pixel &&
          rotated_pixels > 100, "rendered rotated subtree missed extent or changed sibling pixels");
    auto click = [&](int x, int y) {
        SendMessageW(panel, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        SendMessageW(panel, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    };
    const PanelTransform diagonal{6, 0, 1.2, .8, 37};
    popup->apply_node_transform("branch", diagonal);
    auto point = [&](LONG x, LONG y) {
        const auto m = NodeAffine::around(dp(101), branch_top + dp(34), diagonal);
        return POINT{std::lround(m.a * x + m.c * y + m.x), std::lround(m.b * x + m.d * y + m.y)};
    };
    const auto near_start = point(base_edit.left + dp(9), base_edit.top + dp(10));
    SendMessageW(edit, EM_SETSEL, 9, 9);
    click(near_start.x, near_start.y);
    DWORD start{}, end{};
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    check(start == end && start < 4 && GetFocus() == edit, "diagonal inverse pointer did not focus the native EDIT caret");
    SendMessageW(edit, WM_CHAR, L'!', 0);
    GetWindowTextW(edit, buffer, 32);
    check(std::wstring_view(buffer).find(L'!') == start, "rotated edit did not insert at the native caret");
    SendMessageW(edit, EM_SETSEL, 3, 6);
    popup->apply_node_transform("label", {0, 0, 1, 1, 12});
    popup->apply_node_transform("branch", diagonal, true);
    check(!IsWindowVisible(edit) && IsWindowVisible(sibling), "snapshot did not fence only its subtree");
    SendMessageW(edit, WM_CHAR, L'~', 0);
    const auto frozen = embedded_win32_frame(*popup);
    check(frozen.pixels && frozen.interactive, "snapshot fenced the entire panel");
    std::vector<std::uint32_t> saved(frozen.pixels, frozen.pixels + frozen.stride * frozen.source_height);
    check(popup->apply({SetText{"label", "Changed during snapshot"}}) == MutationStatus::Applied, "snapshot rejected mutation");
    popup->apply_node_transform("label", {12, 4, 1, 1, -15});
    auto updated = embedded_win32_frame(*popup);
    check(std::equal(saved.begin(), saved.end(), updated.pixels), "snapshot raster was repainted from changed source");
    popup->apply_node_transform("branch", diagonal, false);
    updated = embedded_win32_frame(*popup);
    check(!std::equal(saved.begin(), saved.end(), updated.pixels) && IsWindowVisible(edit), "held rotated endpoint did not resume live paint");
    DWORD restored_first{}, restored_last{};
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&restored_first), reinterpret_cast<LPARAM>(&restored_last));
    check(restored_first == 3 && restored_last == 6 && GetFocus() == edit, "snapshot did not restore the original focus and selection");
    popup->apply_node_transform("branch", {6, 0});
    moved = box(edit, panel);
    GetWindowTextW(edit, buffer, 32);
    check(EqualRect(&base_edit, &moved) && std::wstring_view(buffer).find(L'!') == start &&
          std::wstring_view(buffer).find(L'~') == std::wstring_view::npos,
          "identity did not restore the original edit and draft");
    auto reject = [&](std::string_view id, PanelTransform transform) {
        try { popup->apply_node_transform(id, transform); } catch (const std::invalid_argument&) { return; }
        throw std::runtime_error("unsupported native node transform accepted");
    };
    reject("root", {});
    reject("absent", {});
    reject("branch", {.5, .5, 1, 1, 0, PositionSpace::Travel});

    auto standalone = mount_popup("independent", source, emit, 480, 300);
    auto window = FindWindowW(L"Domiro.NativePanel", L"Child property fixture");
    while (window && GetParent(window)) window = FindWindowExW(nullptr, window, L"Domiro.NativePanel", L"Child property fixture");
    RECT area{};
    check(window && GetClientRect(window, &area), "standalone popup not mounted");
    standalone->apply_node_transform("branch", rotated);
    NodePixels memory(area.right, area.bottom);
    SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(memory.dc), PRF_CLIENT);
    GdiFlush();
    unsigned standalone_pixels = 0;
    const auto standalone_top = box(GetDlgItem(window, 103), window).top - dp(26);
    for (LONG y = standalone_top - dp(18); y < standalone_top; ++y)
        for (LONG x = dp(68); x < dp(135); ++x)
            if ((memory.data[static_cast<std::size_t>(y) * memory.width() + x] & 0xffffff) == 0x1066bb) ++standalone_pixels;
    check(standalone_pixels > 100 && !standalone->visible(), "standalone affine failed paint or changed visibility");
}
}

int main() try {
    const auto name = L"Domiro.Node.Test." + std::to_wstring(GetCurrentProcessId());
    const auto desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_CREATEMENU | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    check(desktop != nullptr, "cannot create private desktop");
    std::exception_ptr failure;
    std::thread test([&] { try { probe(desktop); } catch (...) { failure = std::current_exception(); } });
    test.join();
    CloseDesktop(desktop);
    if (failure) std::rethrow_exception(failure);
    std::cout << "Private standalone/embedded child transform: rotated EDIT, untouched sibling, snapshot reconcile\n";
    return 0;
} catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; return 1; }
