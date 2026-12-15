// SPDX-License-Identifier: MIT
#include "popup.hpp"
#include "win32.hpp"
#include "toss_surface_win32.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {
using namespace domiro::panel;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

constexpr auto source = R"({"id":"drag","title":"Native local pointer fixture","root":
{"type":"column","id":"root","style":{"padding":12,"gap":8},"children":[
 {"type":"row","id":"handle","pointer":true,"style":{"height":32,"backgroundColor":"#6DA1E1"},"children":[]},
 {"type":"textInput","id":"editor","label":"Draft","style":{"height":32}},
 {"type":"row","id":"track","pointer":true,"style":{"width":160,"height":28,"backgroundColor":"#858890"},"children":[
  {"type":"panel","id":"thumb","style":{"width":16,"height":28,"backgroundColor":"#527AE0"},"children":[]}]}
]}})";

void overlay_probe(std::shared_ptr<const Definition> definition) {
    WNDCLASSW type{};
    type.lpfnWndProc = DefWindowProcW;
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = L"Domiro.Pointer.Test.Witness";
    check(RegisterClassW(&type), "missing witness class");
    const auto make_host = [&](DWORD ex) {
        return CreateWindowExW(ex, type.lpszClassName, nullptr, WS_POPUP | WS_CLIPCHILDREN, 30, 40, 480, 360,
                               nullptr, nullptr, type.hInstance, nullptr);
    };
    const auto witness = make_host(0), host = make_host(WS_EX_LAYERED | WS_EX_TOOLWINDOW);
    check(witness && host, "missing overlay witness windows");
    struct Close { HWND host, witness; ~Close() { DestroyWindow(host); DestroyWindow(witness); } } close{host, witness};
    std::vector<LocalPointer> events;
    auto pane = mount_embedded_win32(host, {140, 90, 240, 170}, "drag", std::move(definition),
        [](std::string_view) {}, [] {});
    pane->set_pointer_sink([&](const LocalPointer& e) { events.push_back(e); });
    pane->show();
    TossDib layer(480, 360);
    std::fill_n(layer.pixels, 480 * 360, 0u);
    for (int y = 12; y < 32; ++y) std::fill_n(layer.pixels + y * 480 + 12, 20, 0xff7c4281);
    const auto frame = embedded_win32_frame(*pane);
    check(frame.pixels && frame.bounds.right <= 480 && frame.bounds.bottom <= 360, "missing overlay panel backing");
    for (LONG y = frame.bounds.top; y < frame.bounds.bottom; ++y)
        std::copy_n(frame.pixels + static_cast<std::size_t>(y - frame.bounds.top) * frame.stride, frame.stride,
                    layer.pixels + y * 480 + frame.bounds.left);
    SIZE size{480, 360};
    POINT zero{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    check(UpdateLayeredWindow(host, nullptr, nullptr, &size, layer.dc, &zero, 0, &blend, ULW_ALPHA), "overlay upload failed");
    ShowWindow(witness, SW_SHOWNOACTIVATE);
    ShowWindow(host, SW_SHOWNOACTIVATE);
    const auto child = GetWindow(host, GW_CHILD);
    const auto dpi = GetDpiForWindow(child);
    POINT handle{MulDiv(25, dpi, 96), MulDiv(25, dpi, 96)};
    ClientToScreen(child, &handle);
    check(WindowFromPoint(handle) == child && WindowFromPoint({50, 60}) == host && WindowFromPoint({90, 90}) == witness,
          "overlay panel, grip coverage and transparent passthrough no longer distinct");
    POINT at{handle};
    ScreenToClient(host, &at);
    check(!embedded_win32_pointer(*pane, host, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20)),
          "pointer stole an unclaimed model grip press");
    check(embedded_win32_pointer(*pane, host, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(at.x, at.y)) &&
          GetCapture() == host && events.back().node == "handle", "overlay did not capture a panel handle");
    check(embedded_win32_pointer(*pane, host, WM_LBUTTONUP, 0, MAKELPARAM(20, 20)) &&
          !GetCapture() && events.back().phase == PointerPhase::Release,
          "overlay released the captured press into the model grip");
}

void probe(HDESK desktop) {
    check(SetThreadDesktop(desktop), "cannot attach to private desktop");
    check(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != nullptr, "PM v2 unavailable");
    auto const definition = std::make_shared<const Definition>(Definition::parse(source));
    auto panel = mount_popup("drag", definition, [](std::string_view) {}, 260, 160, true);
    const auto hwnd = FindWindowW(L"Domiro.NativePanel", L"Native local pointer fixture");
    const auto edit = GetDlgItem(hwnd, 102);
    check(hwnd && edit, "native controls unavailable");
    const auto dpi = GetDpiForWindow(hwnd);
    const auto dip = [=](int x) { return MulDiv(x, dpi, 96); };
    const auto mouse = [&](UINT msg, int x, int y) {
        SendMessageW(hwnd, msg, msg == WM_LBUTTONUP ? 0 : MK_LBUTTON, MAKELPARAM(dip(x), dip(y)));
    };
    std::vector<LocalPointer> events;
    panel->set_pointer_sink([&](const LocalPointer& e) { events.push_back(e); });
    panel->show();
    SetFocus(edit);
    RECT rest{}, moved{};
    GetWindowRect(hwnd, &rest);
    POINT handle{dip(26), dip(23)};
    ClientToScreen(hwnd, &handle);
    check(SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(handle.x, handle.y)) == HTCLIENT,
          "authored handle was treated as native caption");
    mouse(WM_LBUTTONDOWN, 26, 23);
    check(events.size() == 1 && events.back().node == "handle" && events.back().phase == PointerPhase::Press &&
          GetCapture() == hwnd && GetFocus() == edit, "handle press did not capture without disturbing the editor");
    mouse(WM_MOUSEMOVE, 65, 35);
    check(events.size() == 2 && events.back().phase == PointerPhase::Move && std::abs(events.back().dx - 39) < 1,
          "press-relative motion was not reported");
    // An app consumes typed input, then decides which typed property to write.
    panel->apply_transform({events.back().dx, events.back().dy});
    GetWindowRect(hwnd, &moved);
    check(moved.left - rest.left == dip(39) && moved.top - rest.top == dip(12), "application position policy did not move the native popup");
    mouse(WM_MOUSEMOVE, 27, 24);
    check(std::abs(events.back().dx - 40) < 1, "moved native panel fed its motion back into capture delta");
    mouse(WM_LBUTTONUP, -60, 80);
    check(events.back().phase == PointerPhase::Release && events.back().x < 0 && !GetCapture(),
          "captured outside release was lost");

    SetWindowTextW(edit, L"draft");
    const auto before_edit = events.size();
    SendMessageW(edit, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(3, 10));
    SendMessageW(edit, WM_LBUTTONUP, 0, MAKELPARAM(3, 10));
    SendMessageW(edit, WM_CHAR, L'!', 1);
    check(GetWindowTextLengthW(edit) == 6 && events.size() == before_edit, "ordinary native EDIT leaked a drag or lost typing");

    mouse(WM_LBUTTONDOWN, 37, 103);
    check(events.back().node == "track" && events.back().phase == PointerPhase::Press, "custom slider track missed");
    mouse(WM_MOUSEMOVE, 340, 105);
    const double slider = std::clamp(events.back().x, 0.0, 144.0);
    panel->apply_node_transform("thumb", {slider, 0});
    RECT bounds{};
    GetClientRect(hwnd, &bounds);
    TossDib readback(bounds.right, bounds.bottom);
    SendMessageW(hwnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(readback.dc), PRF_CLIENT);
    GdiFlush();
    const auto pixel = [&](int x, int y) { return readback.pixels[dip(x) + dip(y) * readback.width] & 0xffffffu; };
    check(pixel(20, 105) == 0x858890u && pixel(164, 105) == 0x527ae0u,
          "typed slider write did not move the actual rendered thumb");
    const auto last = events.back();
    SendMessageW(hwnd, WM_CANCELMODE, 0, 0);
    check(slider == 144 && events.back().phase == PointerPhase::Cancel && events.back().dx == last.dx && !GetCapture(),
          "slider cancellation did not close capture at its last position");
    const auto after_cancel = events.size();
    mouse(WM_MOUSEMOVE, 50, 105);
    mouse(WM_LBUTTONUP, 50, 105);
    check(events.size() == after_cancel, "cancelled pointer remained subscribed to unrelated motion");
    mouse(WM_LBUTTONDOWN, 43, 105);
    check(GetCapture() == hwnd && events.back().phase == PointerPhase::Press, "slider could not capture again");
    const auto prior = events.back();
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(dip(52), dip(105)));
    check(!GetCapture() && events.back().phase == PointerPhase::Cancel && events.back().x == prior.x &&
          events.back().dx == prior.dx, "lost-button cancellation used an unaccepted sample");
    mouse(WM_LBUTTONDOWN, 43, 105);
    check(GetCapture() == hwnd && events.back().phase == PointerPhase::Press, "lost-button cancellation kept capture busy");
    panel->hide();
    check(!GetCapture() && events.back().phase == PointerPhase::Cancel, "hiding did not cancel captured slider");
    check(!panel->relative_panel_position(), "a hidden popup exposed a presented offset");
    panel->show();
    panel->apply_transform({.55, .31, 1, 1, 0, PositionSpace::Travel});
    RECT landed{};
    GetWindowRect(hwnd, &landed);
    const auto origin = panel->relative_panel_position();
    check(origin && ((*origin)[0] || (*origin)[1]), "travel placement lost its current relative position");
    panel->apply_transform({(*origin)[0], (*origin)[1]});
    GetWindowRect(hwnd, &moved);
    check(EqualRect(&landed, &moved), "starting a relative drag after travel jumped back to rest");
    panel->hide();
    overlay_probe(definition);
    std::cout << "Private HWND: app-authored handle moved popup, local slider clamped, EDIT typed, outside release, cancel/reacquire and hide\n";
}
}

int main() try {
    const auto name = L"Domiro.LocalPointer.Test." + std::to_wstring(GetCurrentProcessId());
    const auto desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_CREATEMENU | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    check(desktop != nullptr, "cannot create private desktop");
    std::exception_ptr failure;
    std::thread test([&] { try { probe(desktop); } catch (...) { failure = std::current_exception(); } });
    test.join();
    CloseDesktop(desktop);
    if (failure) std::rethrow_exception(failure);
    return EXIT_SUCCESS;
} catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; return EXIT_FAILURE; }
