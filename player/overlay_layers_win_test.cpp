// SPDX-License-Identifier: MIT
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "overlay_layers_win.hpp"
#include "win32_present.hpp"
#include <iostream>

namespace {
using namespace domiro;
using namespace domiro::player;

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

Frame blank(int width, int height) {
    return {width, height, std::vector<Pixel>(static_cast<std::size_t>(width) * height)};
}

Pixel& at(Frame& f, int x, int y) { return f.pixels.at(static_cast<std::size_t>(y) * f.width + x); }

void check_composition() {
    // Both scan directions must find low alpha in unaligned SIMD blocks,
    // across row boundaries and in the scalar remainder.
    for (int width : {15,16,17,31,32,33,65}) {
        auto strip=blank(width,3);
        std::fill(strip.pixels.begin(),strip.pixels.end(),Pixel{255,128,7,0});
        for(int x=0;x<width;++x) {
            at(strip,x,1).a=1;
            RECT expected{x,1,x+1,2};
            auto actual=scene_alpha_bounds(strip);
            require(EqualRect(&actual,&expected),"sparse alpha bound across SIMD lanes");
            at(strip,x,1).a=0;
        }
    }
    auto scene = blank(12, 8);
    // Alpha 1 must remain visual, RGB at alpha 0 need not extend bounds.
    at(scene, 11, 5) = {3, 12, 7, 1};
    at(scene, 2, 1) = {20, 40, 60, 255};
    at(scene, 0, 7) = {255, 255, 255, 0};
    RECT expected{2, 1, 12, 6};
    auto actual = scene_alpha_bounds(scene);
    require(EqualRect(&actual, &expected), "actual scene alpha was dropped or expanded");

    Frame base{};
    RECT admitted{};
    std::vector<std::uint8_t> mask(scene.pixels.size());
    mask[14] = 1;
    actual = partition_layer(scene, base, admitted, mask, {2, 1, 3, 2});
    require(at(scene, 2, 1).a == 0 && at(scene, 11, 5).a == 1 && at(base, 2, 1).a == 255,
            "hit pixel duplicated, or scene lost unadmitted alpha");
    expected = {2, 1, 3, 2};
    require(EqualRect(&actual, &expected), "partition damaged unrelated pixels");

    RetainedEmbeddedLayer panel;
    reset_layer_extent(panel.image, base);
    // Two rows, padded stride; left column lies outside the desktop surface.
    const std::uint32_t clipped[]{0xffffffff, 0xff010203, 0xff010203, 0xff010203, 0,
                                  0xffffffff, 0xff111213, 0, 0x80402010, 0};
    panel.compose(base, panel.capture(clipped, {-1, 0, 3, 2}, 5));
    const auto p = at(panel.image, 2, 1);
    require(p.b == 26 && p.g == 52 && p.r == 94 && p.a == 255 && at(panel.image, 0, 1).r == 17,
            "partial-alpha or clipped/strided chat composition changed");
    const std::uint32_t moved[]{0xffc08040};
    actual = panel.capture(moved, {8, 5, 9, 6}, 1);
    expected = {0, 0, 9, 6};
    require(EqualRect(&actual, &expected), "motion did not damage old and new locations");
    panel.compose(base, actual);
    require(at(panel.image, 0, 1).a == 0 && at(panel.image, 2, 1).r == 60 &&
            at(panel.image, 8, 5).r == 192, "old panel did not erase/restore scene on motion");
    panel.compose(base, panel.capture(nullptr, {}, 0));
    require(!at(panel.image, 8, 5).a && at(panel.image, 2, 1).a == 255, "hide failed to erase panel pixels");

    scene = blank(12, 8);
    actual = partition_layer(scene, base, admitted, {}, {});
    expected = {2, 1, 3, 2};
    require(EqualRect(&actual, &expected) && IsRectEmpty(&admitted) && !at(base, 2, 1).a,
            "old hit area did not erase when the scene moved or disappeared");
}

struct PrivateDesktop {
    const HDESK original = GetThreadDesktop(GetCurrentThreadId());
    const std::wstring name = L"DomiroLayerDamage-" + std::to_wstring(GetCurrentProcessId());
    const HDESK handle = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    ~PrivateDesktop() { if (handle) { SetThreadDesktop(original); CloseDesktop(handle); } }
};

struct Window {
    HWND hwnd;
    ~Window() { if (hwnd) DestroyWindow(hwnd); }
};

void check_native() {
    const PrivateDesktop desktop;
    require(desktop.handle && SetThreadDesktop(desktop.handle), "cannot attach private test desktop");
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW klass{};
    klass.hInstance = instance;
    klass.lpfnWndProc = DefWindowProcW;
    klass.lpszClassName = L"Domiro.RetainedLayerSmoke";
    require(RegisterClassW(&klass), "private test window class registration failed");
    const Window lower{CreateWindowExW(0, klass.lpszClassName, L"", WS_POPUP | WS_VISIBLE,
                                       60, 60, 120, 120, nullptr, nullptr, instance, nullptr)};
    const Window top{CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE, klass.lpszClassName,
                                     L"", WS_POPUP, 60, 60, 96, 96, nullptr, nullptr, instance, nullptr)};
    require(lower.hwnd && top.hwnd, "private test window creation failed");
    LayeredFrameUploader upload;
    auto image = blank(96, 96);
    at(image, 6, 8) = {50, 40, 30, 255};
    at(image, 30, 30) = {1, 1, 1, 128};
    require(upload.upload(top.hwnd, image, RECT{}), "first empty-damage update must fully initialize native pixels");
    ShowWindow(top.hwnd, SW_SHOWNOACTIVATE);
    const auto hit = [](int x, int y) { return WindowFromPoint({60 + x, 60 + y}); };
    require(hit(6, 8) == top.hwnd && hit(23, 10) == lower.hwnd, "initial native alpha did not route hits");

    at(image, 6, 8) = {};
    at(image, 23, 10) = {40, 30, 60, 1};
    const RECT update{6, 8, 24, 11};
    require(upload.upload(top.hwnd, image, update), "changed native region was not submitted");
    require(hit(6, 8) == lower.hwnd && hit(23, 10) == top.hwnd && hit(30, 30) == top.hwnd,
            "regional native submit did not erase old alpha, add new alpha, and preserve untouched alpha");
    require(!upload.upload(top.hwnd, image, update), "identical pixels redundantly submitted");

    {
        const Window cover{CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, klass.lpszClassName, L"",
            WS_POPUP, 60, 60, 96, 96, nullptr, nullptr, instance, nullptr)};
        require(cover.hwnd, "private test occluder creation failed");
        ShowWindow(cover.hwnd, SW_SHOWNOACTIVATE);
        require(hit(23, 10) == cover.hwnd, "private native occluder did not cover the retained layer");
        at(image, 23, 10) = {};
        at(image, 45, 11) = {10, 70, 80, 255};
        require(upload.upload(top.hwnd, image, RECT{23, 10, 46, 12}), "covered region did not submit pending damage");
    }
    require(hit(23, 10) == lower.hwnd && hit(45, 11) == top.hwnd && hit(30, 30) == top.hwnd,
            "reveal resurrected stale input or dropped retained pixels");

    // Force the native size to diverge: the dirty NORESIZE call must fall
    // back to a full submit from a DIB that still has the unchanged pixels.
    require(SetWindowPos(top.hwnd, nullptr, 0, 0, 60, 60, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE),
            "cannot change the test HWND's native extent");
    at(image, 76, 63) = {10, 70, 80, 255};
    require(upload.upload(top.hwnd, image, RECT{76, 63, 77, 64}) &&
            hit(76, 63) == top.hwnd && hit(30, 30) == top.hwnd,
            "partial rejection lost unaffected DIB pixels or failed to restore native extent");

    image = blank(112, 105);
    at(image, 108, 100) = {120, 100, 90, 200};
    require(upload.upload(top.hwnd, image, RECT{}), "resize must reinitialize the native image");
    require(hit(23, 10) == lower.hwnd && hit(30, 30) == lower.hwnd && hit(108, 100) == top.hwnd,
            "resize retained stale old hits or omitted newly exposed pixels");
    at(image, 108, 100) = {};
    require(upload.upload(top.hwnd, image, RECT{108, 100, 109, 101}) && hit(108, 100) == lower.hwnd,
            "fully transparent retained window still intercepted a click");
}
} // namespace

int main() try {
    check_composition();
    check_native();
    std::cout << "Retained overlay partition, composition, and private native hits passed\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
