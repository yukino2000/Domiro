// SPDX-License-Identifier: MIT
#include "popup.hpp"
#include <dwmapi.h>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro::panel;
void check(bool yes, const char* message) { if (!yes) throw std::runtime_error(message); }

struct Image {
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    const std::uint32_t* pixels = nullptr;
    LONG width = 0, height = 0;

    explicit Image(HWND hwnd, UINT print_window_flags = 0) {
        RECT rect{};
        check(dc && GetClientRect(hwnd, &rect), "cannot obtain HWND client capture");
        width = rect.right;
        height = rect.bottom;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        check(bitmap && bits, "cannot allocate HWND capture DIB");
        old = SelectObject(dc, bitmap);
        std::fill_n(static_cast<std::uint32_t*>(bits), width * height, 0xff00ff);
        if (print_window_flags) {
            check(PrintWindow(hwnd, dc, print_window_flags), "PrintWindow(HWND) failed");
        } else {
            SendMessageW(hwnd, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_ERASEBKGND);
        }
        GdiFlush();
        pixels = static_cast<const std::uint32_t*>(bits);
    }
    ~Image() { SelectObject(dc, old); DeleteObject(bitmap); DeleteDC(dc); }
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
    std::uint32_t at(LONG x, LONG y) const {
        check(x >= 0 && x < width && y >= 0 && y < height, "sample outside HWND client capture");
        return pixels[y * width + x] & 0xffffff;
    }
};

const std::string_view authored = R"({"id":"styles","title":"Domiro StyleBox HWND pixel fixture",
  "theme":{"styles":{"card":{"backgroundColor":"#ECF4FC","borderColor":"#71859B","borderWidth":2,
    "cornerRadius":16,"padding":12,"focusBorderColor":"#0968C9",
    "shadow":{"color":"#000000B0","offsetX":4,"offsetY":8,"blur":14}}}},
  "root":{"id":"window","type":"panel","style":{"backgroundColor":"#FAFAFA","padding":24},"children":[
    {"id":"card","type":"column","styleName":"card","style":{"height":112,"gap":10},"children":[
      {"id":"label","type":"text","label":"Wide opaque-looking caption","style":{"height":18,"fontSize":14}},
      {"id":"row","type":"row","style":{"height":32,"gap":8},"children":[
        {"id":"edit","type":"textInput","label":"Draft","style":{"height":32,"grow":1,"fontSize":14}},
        {"id":"send","type":"button","label":"Send","style":{"height":32,"width":64,
          "hoverBackgroundColor":"#C0D1EF","pressedBackgroundColor":"#1543CA","disabledBackgroundColor":"#BBC0DD",
          "backgroundColor":"#406CF2","color":"#FFFFFF","cornerRadius":12,"padding":4}}]}]}]}})";
constexpr std::uint32_t base = 0xfafafa, fill = 0xecf4fc, border = 0x71859b, ring = 0x0968c9;

void invalid_patch(std::string_view style) {
    const auto json = std::string(R"({"id":"bad","title":"Bad","root":{"type":"panel","id":"root","style":)") +
        std::string(style) + "}}";
    try { Definition::parse(json); }
    catch (const std::exception&) { return; }
    throw std::runtime_error("accepted invalid StyleBox patch");
}

int run() {
    invalid_patch(R"({"cornerRadius":128.00001})");
    invalid_patch(R"({"pressedBackgroundColor":"#FFFFFF"})");
    invalid_patch(R"({"shadow":{"color":"#000000","blur":12}})");
    invalid_patch(R"({"shadow":{"color":"#00000060","offsetY":64.0001}})");
    invalid_patch(R"({"shadow":{"color":"#00000060","spread":12}})");
    const auto definition = std::make_shared<const Definition>(Definition::parse(authored));
    unsigned presses = 0;
    auto popup = mount_popup("style-test", definition, [](std::string_view) {}, 240, 180);
    popup->set_local_handler([&](const LocalControlEvent& event) {
        if (event.target == "send" && event.signal == LocalControlSignal::Pressed) ++presses;
    });
    const auto panel = FindWindowW(L"Domiro.NativePanel", L"Domiro StyleBox HWND pixel fixture");
    check(panel && !popup->visible(), "could not locate hidden native StyleBox fixture");
    const auto label = GetDlgItem(panel, 102), edit = GetDlgItem(panel, 104), button = GetDlgItem(panel, 105);
    check(label && edit && button, "native StyleBox HWNDs missing");
    check((GetWindowLongPtrW(edit, GWL_EXSTYLE) & WS_EX_CLIENTEDGE) == 0, "styled edit retained classic frame");
    check((GetWindowLongPtrW(button, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW, "styled Button lost native owner draw");
    const auto native_dpi = GetDpiForWindow(panel);
    const auto px = [native_dpi](int dip) { return MulDiv(dip, native_dpi, 96); };
    const Image unaligned(panel);
    check(unaligned.at(px(8), px(8)) == base && unaligned.at(px(120), px(25)) == border &&
          unaligned.at(px(120), px(29)) == fill && unaligned.at(px(24), px(24)) == base,
          "rounded card background/inset stroke/corner mismatch");
    const auto darkest = unaligned.at(px(120), px(139));
    const auto middle = unaligned.at(px(120), px(145));
    const auto faintest = unaligned.at(px(120), px(150));
    check(darkest < middle && middle < faintest && faintest < base && unaligned.at(px(120), px(160)) == base &&
          unaligned.at(px(219), px(100)) < unaligned.at(px(20), px(100)), "shadow missing finite offset falloff");
    std::cout << "DPI=" << native_dpi << " lower shadow RGB=" << std::hex << darkest << ',' << middle << ',' << faintest << std::dec << '\n';

    const Image caption(label), input(edit), send(button);
    std::cout << "Styled HWND RGB label/edit/send/corner=" << std::hex << caption.at(px(2), px(17)) << '/'
              << input.at(px(16), px(23)) << '/' << send.at(px(24), px(5)) << '/' << send.at(0, 0) << std::dec << '\n';
    SendMessageW(button, WM_MOUSEMOVE, 0, MAKELPARAM(8, 8));
    check(Image(button).at(px(24), px(5)) == 0xc0d1ef, "hover background not painted");
    SendMessageW(button, BM_SETSTATE, TRUE, 0);
    check(Image(button).at(px(24), px(5)) == 0x1543ca, "held state did not override hover");
    SendMessageW(button, BM_SETSTATE, FALSE, 0);
    SendMessageW(button, WM_MOUSELEAVE, 0, 0);
    check(Image(button).at(px(24), px(5)) == 0x406cf2, "press/leave did not restore button background");
    EnableWindow(button, FALSE);
    check(Image(button).at(px(24), px(5)) == 0xbbc0dd, "disabled button color not applied");
    EnableWindow(button, TRUE);
    check(caption.at(px(2), px(17)) == fill && input.at(px(16), px(23)) == fill &&
          send.at(px(24), px(5)) == 0x406cf2 && send.at(0, 0) == fill,
          "native Static, Edit or Button clobbered the styled background");
    check(popup->apply({SetText{"label", "I"}}) == MutationStatus::Applied, "cannot update caption");
    const Image shorter(label);
    bool removed_glyph = false;
    for (LONG y = 0; y < shorter.height; ++y) {
        for (LONG x = px(10); x < shorter.width; ++x) {
            if (caption.at(x, y) != fill && shorter.at(x, y) == fill) removed_glyph = true;
        }
    }
    check(removed_glyph, "mutated label did not repaint former glyphs with its surface");

    // Show off the desktop without activating. No synthetic system input and no
    // external window interaction; SetFocus only addresses this process's HWNDs.
    const auto offscreen = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 80;
    SetWindowPos(panel, nullptr, offscreen, 60, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(panel, SW_SHOWNOACTIVATE);
    UpdateWindow(panel);
    const Image printed(panel, PW_CLIENTONLY);
    check(printed.at(px(120), px(139)) == darkest, "client PrintWindow did not capture the StyleBox shadow");
    // UpdateWindow paints synchronously, but full-content capture can still
    // read the compositor's initial black frame until it presents.
    DwmFlush();
    const Image compositor_capture(panel, PW_CLIENTONLY | 2u); // PW_RENDERFULLCONTENT.
    check(compositor_capture.at(px(120), px(139)) == darkest, "full-content PrintWindow missed the StyleBox shadow");
    SetFocus(edit);
    check(GetFocus() == edit && Image(panel).at(px(120), px(25)) == ring, "descendant focus did not draw the focus ring");
    SetFocus(button);
    check(GetFocus() == button && Image(panel).at(px(120), px(25)) == ring, "focus within did not include the native button");
    SendMessageW(button, BM_CLICK, 0, 0);
    check(presses == 1, "styled native button did not emit its press");
    SetFocus(panel);
    check(Image(panel).at(px(120), px(25)) == border, "focus leaving the card did not restore the base border");
    ShowWindow(panel, SW_HIDE);

    popup->resize(280, 180);
    const Image resized(panel);
    check(resized.at(px(217), px(110)) == fill && resized.at(px(254), px(110)) == border,
          "resize did not repaint old card/shadow geometry");

    // The workstation has one display. Exercise the actual HWND DPI-change
    // message and capture its result; this is not a monitor migration test.
    const UINT updated = native_dpi == 144 ? 192 : 144;
    RECT next{};
    GetWindowRect(panel, &next);
    next.right += 300;
    next.bottom += 200;
    SendMessageW(panel, WM_DPICHANGED, MAKEWPARAM(updated, updated), reinterpret_cast<LPARAM>(&next));
    const auto dp = [updated](int dip) { return MulDiv(dip, updated, 96); };
    const Image scaled(panel);
    check(scaled.at(dp(90), dp(24)) == border && scaled.at(dp(90), dp(26) - 1) == border &&
          scaled.at(dp(90), dp(26)) == fill && scaled.at(dp(90), dp(150)) < base &&
          scaled.at(dp(90), dp(160)) == base, "DIP geometry/stroke/shadow did not scale on WM_DPICHANGED");
    RECT edit_bounds{};
    GetWindowRect(edit, &edit_bounds);
    check(edit_bounds.bottom - edit_bounds.top == dp(32), "native child and styled DPI geometry diverged");
    std::cout << "WM_DPICHANGED=" << updated << " captured " << scaled.width << 'x' << scaled.height << '\n';
    return EXIT_SUCCESS;
}
} // namespace

int main() try { return run(); }
catch (const std::exception& e) { std::cerr << e.what() << '\n'; return EXIT_FAILURE; }
