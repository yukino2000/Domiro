// SPDX-License-Identifier: MIT
#include "win32.hpp"
#include "toss_surface_win32.hpp"
#include "toss_gpu_win32.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {
using namespace domiro::panel;
using namespace std::chrono_literals;
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }

void verify_gpu_raster() {
    constexpr int width = 720, height = 650;
    std::vector<std::uint32_t> source(width * height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            source[static_cast<std::size_t>(y) * width + x] = x < width / 2 ? 0xff3465dcu : 0xffeee8fau;
    GpuPanelTransform gpu;
    gpu.upload(source.data(), width, height, 1100);
    const auto sample = [=](PanelTransform pose) {
        return resolve_transform(pose, 0, 0, width, height, 1, 0, 0, 2560, 1392);
    };
    const auto first = sample({0, 0, .1, .1});
    check(first.width == 72 && first.height == 65 && gpu.paint(first) && gpu.pixels()[first.width * 20 + 8] == 0xff3465dcu,
          "10% hardware sampling lost authored color");
    const auto rotated = sample({1, .1, 1, .9, 51, PositionSpace::Travel});
    check(gpu.paint(rotated), "hardware rotation did not render");
    unsigned translucent = 0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(rotated.width) * rotated.height; ++i) {
        const auto p = gpu.pixels()[i], a = p >> 24;
        check((p & 255u) <= a && ((p >> 8) & 255u) <= a && ((p >> 16) & 255u) <= a,
              "GPU edge pixels lost premultiplied alpha");
        translucent += a > 0 && a < 255;
    }
    check(gpu.pixels()[0] == 0 && translucent > 100, "hardware rotation lost fractional edge coverage");
    const auto final = sample({});
    check(gpu.paint(final) && std::equal(source.begin(), source.end(), gpu.pixels()),
          "upright hardware frame changed native pixels");
    std::vector<double> samples;
    for (int i = 0; i < 42; ++i) {
        const auto frame = sample({0, 0, 1, .9, 5.0 + i * 3});
        const auto t = std::chrono::steady_clock::now();
        check(gpu.paint(frame), "measured hardware transform failed");
        samples.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
    }
    std::sort(samples.begin(), samples.end());
    std::wcout << L"Hardware panel adapter=" << gpu.adapter().Description << L", 720x650 transform + ROI readback wall p50="
               << samples[21] << L"ms p95=" << samples[39] << L"ms\n";
}

void probe(HDESK desktop) {
    check(SetThreadDesktop(desktop), "cannot enter private thread desktop");
    check(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != nullptr, "no PMv2");
    verify_gpu_raster();
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = L"Domiro.Embedded.Test.Host";
    check(RegisterClassW(&wc), "cannot register fixture host class");
    auto create = [&](DWORD ex, const wchar_t* label) {
        return CreateWindowExW(ex, wc.lpszClassName, label, WS_POPUP | WS_CLIPCHILDREN, 0, 0, 640, 480,
                               nullptr, nullptr, instance, nullptr);
    };
    const auto witness = create(0, L"Underlying private witness");
    const auto host = create(WS_EX_LAYERED | WS_EX_TOOLWINDOW, L"Shared overlay input plane");
    check(host && witness, "native fixture windows missing");
    struct Close { HWND host, witness; ~Close() { DestroyWindow(host); DestroyWindow(witness); } } close{host, witness};
    const auto def = std::make_shared<const Definition>(Definition::parse(R"({"id":"chat","title":"Embedded fixture",
      "root":{"type":"panel","id":"root","style":{"backgroundColor":"#EEE8FA","padding":10,"gap":8},"children":[
        {"id":"feed","type":"text","label":"Embedded native transcript","selectable":true,"style":{"height":55}},
        {"id":"draft","type":"textInput","label":"Draft","multiline":true,"style":{"height":44}},
        {"id":"send","type":"button","label":"Send","style":{"height":24,"backgroundColor":"#3465DC"}}]}})"));
    unsigned changed = 0, presses = 0;
    auto panel = mount_embedded_win32(host, {120, 80, 240, 175}, "embedded", def,
        [](std::string_view) {}, [&] { ++changed; });
    panel->set_local_handler([&](const LocalControlEvent& event) {
        if (event.target == "send" && event.signal == LocalControlSignal::Pressed) ++presses;
    });
    panel->show();
    const auto child = GetWindow(host, GW_CHILD);
    const auto edit = GetDlgItem(child, 102);
    const auto feed = GetDlgItem(child, 101);
    const auto send = GetDlgItem(child, 103);
    check(child && GetParent(child) == host && edit && feed && send, "native child hierarchy missing");
    TossDib layer(640, 480);
    const auto upload = [&] {
        std::fill_n(layer.pixels, 640 * 480, 0u);
        // Small existing whale-grip admission mark in the same plane.
        for (int y = 25; y < 45; ++y) std::fill_n(layer.pixels + y * layer.width + 25, 20, 0xff7c4281u);
        const auto frame = embedded_win32_frame(*panel);
        RECT clip{}, screen{0, 0, layer.width, layer.height};
        if (frame.pixels && IntersectRect(&clip, &frame.bounds, &screen))
            for (auto y = clip.top; y < clip.bottom; ++y)
                std::copy_n(frame.pixels + static_cast<std::size_t>(y - frame.bounds.top) * frame.stride + clip.left - frame.bounds.left,
                            clip.right - clip.left, layer.pixels + y * layer.width + clip.left);
        SIZE size{layer.width, layer.height};
        POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        check(UpdateLayeredWindow(host, nullptr, nullptr, &size, layer.dc, &origin, 0, &blend, ULW_ALPHA), "cannot compose layered fixture");
        return frame;
    };
    auto frame = upload();
    ShowWindow(witness, SW_SHOWNOACTIVATE);
    ShowWindow(host, SW_SHOWNOACTIVATE);
    check(frame.interactive && frame.pixels && frame.pixels[0] == 0xffeee8fau, "embedded initial raster missing");
    POINT hit{5, 5};
    ClientToScreen(edit, &hit);
    check(WindowFromPoint(hit) == edit && WindowFromPoint({35, 35}) == host && WindowFromPoint({70, 50}) == witness,
          "Win32 hit routing did not distinguish edit, grip and click-through");
    const auto changes_before = changed;
    SetFocus(edit);
    check(GetFocus() == edit, "native embedded edit would not focus");
    SendMessageW(edit, WM_CHAR, L'q', 1);
    SendMessageW(edit, WM_CHAR, 0x95ee, 1);
    wchar_t draft[24]{};
    GetWindowTextW(edit, draft, 24);
    check(std::wstring_view(draft) == L"q\u95ee" && changed > changes_before, "native typing did not dirty the shared plane");
    frame = upload();
    SendMessageW(send, BM_CLICK, 0, 0);
    check(presses == 1, "embedded native button did not emit its press");
    panel->apply_transform({0, 0, .1, .1}, true);
    frame = upload();
    check(frame.pixels && !frame.interactive && !frame.input_quad && frame.bounds.right - frame.bounds.left < 40 &&
          !FindWindowW(TossPresentation::class_name, nullptr), "embedded transform escaped to another top-level HWND");
    panel->apply_transform({.4, .1, .8, .6, 27, PositionSpace::Travel}, true);
    frame = upload();
    check(frame.pixels && !frame.interactive && frame.bounds.right - frame.bounds.left > 80 && frame.pixels[0] == 0,
          "embedded hardware sample lost rotated alpha");
    panel->apply_transform({});
    frame = upload();
    check(frame.interactive && IsWindowVisible(child) && GetDlgItem(child, 102) == edit &&
          WindowFromPoint(hit) == edit, "embedded transform did not restore local edit target");
    GetWindowTextW(edit, draft, 24);
    check(std::wstring_view(draft) == L"q\u95ee", "embedded transform replaced draft");
    panel->hide();
    upload();
    check(WindowFromPoint(hit) == witness, "hidden chat still blocks input");

    // An input-only host keeps native editing while the player receives
    // transformed pixels, not a second visual or an untransformed snapshot.
    const auto retained_host = create(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, L"Overlay input region");
    check(retained_host, "cannot create native input host");
    struct Destroy { HWND value; ~Destroy() { DestroyWindow(value); } } destroy{retained_host};
    auto retained = mount_embedded_win32(retained_host, {120, 80, 240, 175}, "retained", def,
        [](std::string_view) {}, [] {});
    auto retained_child = GetWindow(retained_host, GW_CHILD);
    auto retained_edit = GetDlgItem(retained_child, 102);
    retained->show();
    ShowWindow(retained_host, SW_SHOWNOACTIVATE);
    SetWindowTextW(retained_edit, L"retained native draft");
    const auto static_frame = embedded_win32_frame(*retained);
    retained->apply_transform({0, 0, .1, .1}, true);
    const auto launch = embedded_win32_frame(*retained);
    check(launch.pixels && !launch.interactive && !launch.input_quad &&
          launch.source_width == std::ceil(static_frame.source_width * .1) &&
          launch.source_width == launch.bounds.right - launch.bounds.left,
          "input-only host did not return a scaled snapshot");
    const auto pixels = [](const EmbeddedFrame& raster) {
        return std::vector<std::uint32_t>(raster.pixels, raster.pixels + raster.stride * raster.source_height);
    };
    const PanelTransform tilted{.7, .3, .8, .6, 35, PositionSpace::Travel};
    retained->apply_transform(tilted, true);
    frame = embedded_win32_frame(*retained);
    check(frame.pixels && !frame.interactive && !frame.input_quad && !frame.pixels[0] &&
          frame.source_width == frame.bounds.right - frame.bounds.left,
          "snapshot did not return rotated pixels with transparent corners");
    const auto frozen = pixels(frame);
    SetWindowTextW(retained_edit, L"updated native draft");
    check(pixels(embedded_win32_frame(*retained)) == frozen, "editing changed a frozen transform snapshot");
    retained->apply_transform(tilted);
    frame = embedded_win32_frame(*retained);
    check(frame.input_quad && frame.interactive && pixels(frame) != frozen,
          "held nonneutral embedded endpoint did not unlock hit testing");
    auto projected = [&](LONG x, LONG y) -> POINT {
        POINT at{x, y};
        MapWindowPoints(retained_edit, retained_child, &at, 1);
        const auto& q = *frame.input_quad;
        const double u = double(at.x) / static_frame.source_width;
        const double v = double(at.y) / static_frame.source_height;
        return {std::lround(q[0].x + u * (q[1].x - q[0].x) + v * (q[3].x - q[0].x)),
                std::lround(q[0].y + u * (q[1].y - q[0].y) + v * (q[3].y - q[0].y))};
    };
    SendMessageW(retained_edit, EM_SETSEL, 21, 21);
    const auto caret = projected(3, 14);
    check(embedded_win32_pointer(*retained, retained_host, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(caret.x, caret.y)),
          "no native pointer route for projected edit");
    embedded_win32_pointer(*retained, retained_host, WM_LBUTTONUP, 0, MAKELPARAM(caret.x, caret.y));
    DWORD begin = 0, end = 0;
    SendMessageW(retained_edit, EM_GETSEL, reinterpret_cast<WPARAM>(&begin), reinterpret_cast<LPARAM>(&end));
    check(GetFocus() == retained_edit && begin == end && begin <= 1, "inverse pointer did not focus and place native caret");
    check(embedded_win32_pointer(*retained, retained_host, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(caret.x, caret.y)) &&
          GetCapture() == retained_edit, "live rotated edit lost native selection capture");
    auto physical_end = projected(46, 14);
    ClientToScreen(retained_host, &physical_end);
    ScreenToClient(retained_edit, &physical_end);
    SendMessageW(retained_edit, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(physical_end.x, physical_end.y));
    SendMessageW(retained_edit, WM_LBUTTONUP, 0, MAKELPARAM(physical_end.x, physical_end.y));
    DWORD selected_from = 0, selected_to = 0;
    SendMessageW(retained_edit, EM_GETSEL, reinterpret_cast<WPARAM>(&selected_from), reinterpret_cast<LPARAM>(&selected_to));
    check(selected_from <= 1 && selected_to >= 4 && GetCapture() != retained_edit,
          "projected capture did not drag a selection or did not release");
    SendMessageW(retained_edit, EM_SETSEL, begin, begin);
    const auto before_typing = pixels(embedded_win32_frame(*retained));
    SendMessageW(retained_edit, WM_CHAR, 0x95ee, 1);
    frame = embedded_win32_frame(*retained);
    check(pixels(frame) != before_typing, "live native typing did not refresh transformed pixels");
    retained->apply_transform({});
    frame = embedded_win32_frame(*retained);
    check(frame.interactive && !frame.input_quad && EqualRect(&frame.bounds, &static_frame.bounds) &&
          IsWindowVisible(retained_child) && GetDlgItem(retained_child, 102) == retained_edit &&
          !FindWindowW(TossPresentation::class_name, nullptr), "retained transform did not restore the same native controls");
    GetWindowTextW(retained_edit, draft, 24);
    check(std::wstring_view(draft) == (begin ? L"u\u95eepdated native draft" : L"\u95eeupdated native draft"),
          "retained transform lost typing at the projected caret");
    std::cout << "Private layered host: child editor vs grip vs underlying HWND hit, Unicode and submit, memory-only rotate and reattach\n";
}
}

int main() try {
    const auto name = L"Domiro.Embedded.Test." + std::to_wstring(GetCurrentProcessId());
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
