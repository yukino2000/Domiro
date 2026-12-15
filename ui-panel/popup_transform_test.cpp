// SPDX-License-Identifier: MIT
#include "popup.hpp"
#include "anchor.hpp"
#include "toss_surface_win32.hpp"
#include <dwmapi.h>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <thread>

namespace {
using namespace domiro::panel;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

void probe(HDESK desktop) {
    check(SetThreadDesktop(desktop), "cannot attach to private desktop");
    check(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != nullptr, "PM v2 unavailable");
    const auto source = R"({"id":"panel","title":"Native property pose fixture","root":{"type":"panel","id":"root",
      "style":{"backgroundColor":"#EEE8FA","padding":12},"children":[
      {"type":"textInput","id":"draft","label":"Draft","style":{"height":40}}]}})";
    auto definition = std::make_shared<const Definition>(Definition::parse(source));
    auto popup = mount_popup("pose", definition, [](std::string_view) {}, 260, 190, true);
    const auto hwnd = FindWindowW(L"Domiro.NativePanel", L"Native property pose fixture");
    const auto edit = GetDlgItem(hwnd, 101);
    const auto proxy = [] { return FindWindowW(TossPresentation::class_name, nullptr); };
    unsigned dismissed = 0;
    popup->set_user_dismissed([&] { ++dismissed; });
    check(hwnd && edit && SetWindowTextW(edit, L"native property draft"), "missing native edit");
    RECT rest{};
    GetWindowRect(hwnd, &rest);
    const auto width = rest.right - rest.left, height = rest.bottom - rest.top;
    MONITORINFO monitor{sizeof(monitor)};
    check(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor), "missing popup work area");
    const auto active = GetActiveWindow();
    try {
        popup->apply_transform({0, 0, 1, 0, 25});
        throw std::logic_error("accepted a singular pose");
    } catch (const std::invalid_argument&) {}
    popup->apply_transform({1, .25, .5, .8, 90, PositionSpace::Travel}, true);
    check(!popup->visible() && !proxy(), "property setter revealed hidden popup");
    popup->show();
    RECT moved{};
    const auto visual = proxy();
    DWORD cloaked = 0;
    check(visual && popup->visible() && SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
          cloaked && SendMessageW(visual, WM_NCHITTEST, 0, 0) == HTTRANSPARENT && GetWindowRect(visual, &moved) &&
          moved.right == monitor.rcWork.right && moved.right - moved.left == std::lround(.8 * height) &&
          moved.bottom - moved.top == std::lround(.5 * width) && GetActiveWindow() == active,
          "animated AABB did not use travel space, anisotropic scale or native focus semantics");
    TossDib capture(moved.right - moved.left, moved.bottom - moved.top);
    SendMessageW(visual, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(capture.dc), PRF_CLIENT);
    GdiFlush();
    check(capture.pixels[capture.width / 2 + capture.width * (capture.height * 3 / 4)] == 0xffeee8fau,
          "proxy did not contain transformed native panel background");
    popup->apply_transform({.8, .4, .5, .8, 24, PositionSpace::Travel}, true);
    RECT held{};
    check(proxy() == visual && GetWindowRect(visual, &held) && held.left != moved.left,
          "second authored sample did not move existing visual");
    Sleep(55);
    check(GetWindowRect(visual, &moved) && EqualRect(&held, &moved), "native visual continued without another sample");
    // Snapshot unlocks at the held nonidentity pose without recreating the proxy or EDIT.
    popup->apply_transform({.8, .4, .5, .8, 24, PositionSpace::Travel});
    check(proxy() == visual && SendMessageW(visual, WM_NCHITTEST, 0, 0) == HTCLIENT,
          "nonneutral held pose did not restore live pointer targeting");
    POINT click{4, 14};
    ClientToScreen(edit, &click);
    const double angle = 24 * 3.14159265358979323846 / 180;
    const double dx = (click.x - rest.left - width / 2.0) * .5;
    const double dy = (click.y - rest.top - height / 2.0) * .8;
    const auto x = std::lround((held.right - held.left) / 2.0 + std::cos(angle) * dx - std::sin(angle) * dy);
    const auto y = std::lround((held.bottom - held.top) / 2.0 + std::sin(angle) * dx + std::cos(angle) * dy);
    SendMessageW(edit, EM_SETSEL, 21, 21);
    SendMessageW(visual, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(visual, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    DWORD begin = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&begin), reinterpret_cast<LPARAM>(&end));
    check(GetFocus() == edit && begin == end && begin <= 1, "rotated popup click failed to focus native EDIT and move the caret");
    SendMessageW(edit, WM_CHAR, L'!', 1);
    popup->apply_transform({1, 1, 1, 1, 360, PositionSpace::Travel});
    check(!proxy() && popup->visible() && GetWindowRect(hwnd, &moved) && moved.right == monitor.rcWork.right &&
          moved.bottom == monitor.rcWork.bottom && GetDlgItem(hwnd, 101) == edit,
          "upright terminal sample failed to restore native HWND at sampled location");
    wchar_t text[32]{};
    GetWindowTextW(edit, text, 32);
    check(std::wstring_view(text) == (begin ? L"n!ative property draft" : L"!native property draft"),
          "typing at the projected native caret did not survive restore");
    const auto dpi = GetDpiForWindow(hwnd);
    popup->apply_transform({20, -8});
    check(GetWindowRect(hwnd, &moved) && moved.left == rest.left + MulDiv(20, dpi, 96) &&
          moved.top == rest.top - MulDiv(8, dpi, 96), "relative DIP sampled from previous pose, not rest");
    popup->hide();
    popup->apply_transform({});
    check(!popup->visible() && GetWindowRect(hwnd, &moved) && EqualRect(&moved, &rest), "hidden rest application differs");
    check(dismissed == 0, "programmatic hide reported a user dismissal");
    popup->show();
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    check(!popup->visible() && dismissed == 1, "native dismissal was not an exact hidden transition");
    const auto host = CreateWindowExW(0, L"STATIC", nullptr, WS_OVERLAPPEDWINDOW, 40, 80, 640, 480,
                                      nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(host != nullptr, "cannot create opaque viewport");
    struct Destroy { HWND window; ~Destroy() { DestroyWindow(window); } } destroy{host};
    auto anchored = mount_anchored({host, true}, {15, 22, 250, 180}, "anchor", definition,
        [](std::string_view) {});
    anchored->apply_transform({19, -4});
    check(!anchored->visible(), "opaque placement revealed a hidden anchor");
    ShowWindow(host, SW_SHOWNOACTIVATE);
    anchored->show();
    check(anchored->placed({34, 18, 250, 180}), "opaque anchor changed size or ignored pre-show DIP position");
    anchored->place({21, 10, 250, 180});
    check(anchored->placed({40, 6, 250, 180}), "moving the anchor lost its property offset");
    anchored->apply_transform({});
    check(anchored->placed({21, 10, 250, 180}), "identity lost the new opaque rest position");
    try {
        anchored->apply_transform({0, 0, .5, .5});
        throw std::logic_error("opaque anchor accepted an unsupported raster transform");
    } catch (const std::invalid_argument&) {}
    std::cout << "Win32 property samples: transformed Travel edge, anisotropic dimensions, no timer, native terminal location/draft\n";
}
}

int main() try {
    const auto name = L"Domiro.PropertyPose.Test." + std::to_wstring(GetCurrentProcessId());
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
