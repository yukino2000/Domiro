// SPDX-License-Identifier: MIT
#include "popup.hpp"

#include <dwmapi.h>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro::panel;
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }

std::shared_ptr<const Definition> definition(const char* title) {
    const auto json = std::string(R"({"id":"chrome","title":")") + title + R"(",
      "root":{"type":"panel","id":"root","style":{"padding":14,"gap":32},"children":[
        {"type":"row","id":"header","style":{"height":30,"gap":12},"children":[
          {"type":"text","id":"title","label":"Document title","style":{"width":150,"height":24}},
          {"type":"textInput","id":"search","label":"Search","style":{"height":24,"grow":1}}]},
        {"type":"column","id":"compose","children":[
          {"type":"textInput","id":"draft","label":"Draft","multiline":true,"style":{"height":52}},
          {"type":"button","id":"send","label":"Send","style":{"height":30}}]}]}})";
    return std::make_shared<const Definition>(Definition::parse(json));
}

void verify_rect(HWND hwnd, int width, int height, bool framed) {
    const auto dpi = GetDpiForWindow(hwnd);
    RECT outer{}, client{};
    POINT origin{};
    check(dpi && GetWindowRect(hwnd, &outer) && GetClientRect(hwnd, &client) && ClientToScreen(hwnd, &origin),
          "cannot read actual popup HWND geometry");
    check(client.right == MulDiv(width, dpi, 96) && client.bottom == MulDiv(height, dpi, 96),
          "client geometry did not match requested DIPs");
    if (framed) {
        check(origin.x > outer.left && origin.y > outer.top && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION,
              "default popup lost its native frame");
    } else {
        check(origin.x == outer.left && origin.y == outer.top && client.right == outer.right - outer.left &&
              client.bottom == outer.bottom - outer.top, "borderless popup reserved non-client frame pixels");
        const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        const auto extra = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        check((style & (WS_CAPTION | WS_THICKFRAME | WS_SYSMENU)) == (WS_THICKFRAME | WS_SYSMENU) &&
              !(extra & (WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED)),
              "borderless native popup disabled normal sizing, closing or focus");
        BOOL rendering = TRUE;
        check(SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_NCRENDERING_ENABLED, &rendering, sizeof(rendering))) &&
              !rendering, "DWM still renders native popup chrome");
    }
}

void hit(HWND hwnd, POINT point, LRESULT expected, const char* why) {
    check(ClientToScreen(hwnd, &point), "cannot map hit-test sample to screen coordinates");
    const auto actual = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
    if (actual != expected) {
        std::cerr << "native hit at (" << point.x << ',' << point.y << ") got " << actual << " expected " << expected << '\n';
        throw std::runtime_error(why);
    }
}

POINT inside(HWND child) {
    RECT area{};
    GetClientRect(child, &area);
    POINT point{area.right / 2, area.bottom / 2};
    MapWindowPoints(child, GetParent(child), &point, 1);
    return point;
}

void verify_draft(HWND edit) {
    wchar_t text[32]{};
    GetWindowTextW(edit, text, 32);
    check(std::wstring_view(text) == L"a\u95EE", "native child lost its typed Unicode draft");
}

int run() {
    check(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != nullptr, "PM v2 unavailable");
    const auto on_event = [](std::string_view) {};
    auto framed = mount_popup("frame", definition("Domiro Framed Popup Fixture"), on_event, 320, 220);
    const auto classic = FindWindowW(L"Domiro.NativePanel", L"Domiro Framed Popup Fixture");
    check(classic && !framed->visible(), "classic popup not mounted hidden");
    verify_rect(classic, 320, 220, true);
    framed.reset();

    auto popup = mount_popup("chrome", definition("Domiro Borderless Popup Fixture"), on_event, 320, 220, true);
    unsigned submitted = 0, reverse = 0, changed = 0;
    popup->set_local_handler([&](const LocalControlEvent& event) {
        if (event.target == "draft" && event.signal == LocalControlSignal::Submitted) ++submitted;
        if (event.target == "search" && event.signal == LocalControlSignal::Submitted && event.reverse) ++reverse;
        if (event.target == "draft" && event.signal == LocalControlSignal::Changed) ++changed;
    });
    const auto hwnd = FindWindowW(L"Domiro.NativePanel", L"Domiro Borderless Popup Fixture");
    check(hwnd && !popup->visible(), "borderless popup not mounted hidden");
    verify_rect(hwnd, 320, 220, false);
    popup->resize(340, 230);
    verify_rect(hwnd, 340, 230, false);
    const auto dpi = GetDpiForWindow(hwnd);
    const auto dip = [dpi](int n) { return MulDiv(n, dpi, 96); };
    const auto label = GetDlgItem(hwnd, 102), search = GetDlgItem(hwnd, 103), edit = GetDlgItem(hwnd, 105);
    check(label && search && edit, "native children missing");

    // Move only this process's fixture outside the virtual desktop and show
    // without activating. No SendInput, mouse hooks or desktop changes.
    const int offscreen = GetSystemMetrics(SM_XVIRTUALSCREEN) - dip(340) - 40;
    check(SetWindowPos(hwnd, nullptr, offscreen, 60, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE),
          "cannot position fixture offscreen");
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    const auto width = dip(340), height = dip(230);
    hit(hwnd, {0, 0}, HTTOPLEFT, "upper left resize hit lost");
    hit(hwnd, {width - 1, 0}, HTTOPRIGHT, "upper right resize hit lost");
    hit(hwnd, {0, height - 1}, HTBOTTOMLEFT, "lower left resize hit lost");
    hit(hwnd, {width - 1, height - 1}, HTBOTTOMRIGHT, "lower right resize hit lost");
    hit(hwnd, {width / 2, 0}, HTTOP, "top resize hit lost");
    hit(hwnd, {width / 2, height - 1}, HTBOTTOM, "bottom resize hit lost");
    hit(hwnd, {0, height / 2}, HTLEFT, "left resize hit lost");
    hit(hwnd, {width - 1, height / 2}, HTRIGHT, "right resize hit lost");
    hit(hwnd, {dip(40), dip(12)}, HTCAPTION, "blank top band cannot drag");
    hit(hwnd, inside(label), HTCAPTION, "non-interactive title cannot drag");
    hit(hwnd, inside(search), HTCLIENT, "drag band stole a search-field hit");
    hit(hwnd, {dip(20), dip(58)}, HTCLIENT, "ordinary blank composer area became draggable");
    hit(hwnd, inside(edit), HTCLIENT, "native composer hit became non-client");

    SetFocus(search);
    check(GetFocus() == search, "native search could not receive keyboard focus");
    MSG tab{};
    tab.hwnd = search;
    tab.message = WM_KEYDOWN;
    tab.wParam = VK_TAB;
    check(popup->handle_message(tab) && GetFocus() == edit, "normal native panel tab route lost focus");
    SendMessageW(edit, WM_CHAR, L'a', 1);
    SendMessageW(edit, WM_CHAR, L'\u95EE', 1);
    verify_draft(edit);
    check(changed == 2, "native committed edits did not emit exactly one change each");
    const auto enter = [&](HWND child, bool shift, bool composing, bool repeated = false) {
        BYTE original[256]{};
        check(GetKeyboardState(original) != FALSE, "native keyboard state unavailable");
        BYTE modified[256]{};
        std::copy_n(original, 256, modified);
        modified[VK_SHIFT] = shift ? 0x80 : 0;
        check(SetKeyboardState(modified) != FALSE, "cannot set private thread modifiers");
        MSG key{};
        key.hwnd = child;
        key.message = WM_KEYDOWN;
        key.wParam = VK_RETURN;
        key.lParam = repeated ? (1LL << 30) : 0;
        check(popup->handle_message(key) != composing, "native Enter routing mismatch");
        key.message = WM_KEYUP;
        popup->handle_message(key);
        check(SetKeyboardState(original) != FALSE, "cannot restore private thread modifiers");
    };
    enter(edit, true, false);
    check(popup->read_node_text("draft") == "a\xe9\x97\xae\n" && changed == 3 && submitted == 0,
          "Shift+Enter did not insert one local LF without submit");
    const std::string max_line(4094, 'a');
    check(popup->can_write_node_text("draft", max_line + "\n") &&
          popup->can_write_node_text("draft", max_line + "\r\n") &&
          !popup->can_write_node_text("draft", max_line + "\na") &&
          !popup->write_node_text("draft", max_line + "\na") &&
          popup->read_node_text("draft") == "a\xe9\x97\xae\n" && changed == 3,
          "multiline preflight disagreed with native CRLF capacity or changed the draft");
    SendMessageW(edit, WM_IME_STARTCOMPOSITION, 0, 0);
    check(!popup->clear_node_text("draft"), "authorized write overwrote active IME composition");
    enter(edit, false, true);
    SendMessageW(edit, WM_IME_ENDCOMPOSITION, 0, 0);
    enter(edit, false, false, true);
    check(submitted == 0 && changed == 3, "composition or repeat emitted an extra entry intent");
    enter(edit, false, false);
    check(submitted == 1 && popup->read_node_text("draft") == "a\xe9\x97\xae\n",
          "submit changed or lost the committed draft");
    check(popup->write_node_text("draft", "a\xe9\x97\xae") && changed == 3,
          "script write did not silently restore draft");
    SetFocus(search);
    enter(search, true, false);
    check(reverse == 1 && submitted == 1 && changed == 3, "single-line reverse navigation intent missing");
    SetFocus(edit);

    SendMessageW(edit, WM_SYSKEYDOWN, VK_F4, 0x203e0001);
    // Some Windows keyboard paths post the system-close command.
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    check(!popup->visible() && IsWindow(hwnd) && IsWindow(edit), "Alt+F4 did not hide and retain the borderless popup");
    verify_draft(edit);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    check(!popup->visible() && submitted == 1 && GetDlgItem(hwnd, 105) == edit, "WM_CLOSE did not preserve native popup semantics");
    verify_draft(edit);
    std::cout << "DPI=" << dpi << " outer=client=" << width << 'x' << height
              << "; 8 resize zones, top-only drag, native focus/Unicode, Alt+F4 and WM_CLOSE\n";
    return EXIT_SUCCESS;
}
} // namespace

int main() try { return run(); }
catch (const std::exception& error) { std::cerr << error.what() << '\n'; return EXIT_FAILURE; }
