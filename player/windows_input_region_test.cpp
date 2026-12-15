// SPDX-License-Identifier: MIT
#include "windows_input_region.hpp"
#include <commctrl.h>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace {
namespace input = domiro::player::input_region_detail;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::wstring desktop_name(HDESK desktop) {
    wchar_t name[128]{};
    require(desktop && GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), nullptr),
            "cannot read desktop identity");
    return name;
}

struct DesktopHandle {
    HDESK handle;
    ~DesktopHandle() { if (handle) CloseDesktop(handle); }
};

std::wstring input_desktop_name() {
    const DesktopHandle desktop{OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS)};
    return desktop_name(desktop.handle);
}

HWND fixture(DWORD ex, DWORD style, int x, int y, int w, int h, HWND parent = nullptr,
             const wchar_t* cls = L"Domiro.DesktopHitTest.Fixture") {
    const auto window = CreateWindowExW(ex, cls, L"", style, x, y, w, h, parent, nullptr,
                                       GetModuleHandleW(nullptr), nullptr);
    require(window != nullptr, "cannot create private fixture window");
    return window;
}

void show(HWND hwnd, HWND after) {
    require(SetWindowPos(hwnd, after, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE,
            "cannot position private fixture window");
}

void submit_alpha(HWND window) {
    constexpr LONG width = 128, height = 96;
    const auto dc = CreateCompatibleDC(nullptr);
    require(dc != nullptr, "cannot create memory-only DC");
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bytes = nullptr;
    const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bytes, nullptr, 0);
    require(bitmap && bytes, "cannot create synthetic alpha buffer");
    const auto previous = SelectObject(dc, bitmap);
    require(previous && previous != HGDI_ERROR, "cannot select synthetic alpha buffer");
    auto* pixels = static_cast<std::uint32_t*>(bytes);
    for (LONG y = 0; y < height; ++y)
        for (LONG x = 0; x < width; ++x) pixels[y * width + x] = x < width / 2 ? 0 : 0xff00ff00u;
    SIZE extent{width, height};
    POINT origin{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const auto submitted = UpdateLayeredWindow(window, nullptr, nullptr, &extent, dc, &origin, 0, &blend, ULW_ALPHA);
    SelectObject(dc, previous);
    DeleteObject(bitmap);
    DeleteDC(dc);
    require(submitted != FALSE, "cannot submit private alpha fixture");
}

bool is_on(HWND ancestor, POINT point) {
    const auto hit = WindowFromPoint(point);
    return hit && (hit == ancestor || IsChild(ancestor, hit));
}

void exercise(const std::wstring& expected) {
    // Never switch or attach to the input desktop. Even local focus operations
    // run only after this independent child's actual desktop has been checked.
    require(desktop_name(GetThreadDesktop(GetCurrentThreadId())) == expected && input_desktop_name() != expected,
            "refusing to create fixtures on an unexpected or input desktop");
    WNDCLASSW cls{};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"Domiro.DesktopHitTest.Fixture";
    require(RegisterClassW(&cls) != 0, "cannot register fixture window class");
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES};
    require(InitCommonControlsEx(&controls) != FALSE, "cannot initialize ListView");
    const auto root = fixture(0, WS_POPUP | WS_VISIBLE, 30, 40, 380, 260);
    const auto icons = fixture(0, WS_CHILD | WS_VISIBLE | LVS_ICON, 0, 0, 380, 260, root, WC_LISTVIEWW);
    show(icons, HWND_TOP);
    const input::Desktop desktop{icons, root, GetCurrentProcessId()};

    const auto focused = fixture(0, WS_POPUP | WS_VISIBLE, 45, 65, 36, 36);
    SetFocus(focused);
    require(GetFocus() == focused, "local focus did not reach the ordinary private window");
    const auto layered = fixture(WS_EX_LAYERED, WS_POPUP, 115, 105, 128, 96);
    submit_alpha(layered);
    show(layered, HWND_TOPMOST);
    const POINT clear{143, 137}, opaque{211, 137}, ordinary{56, 81};
    const input::Accessible view(icons);
    require(view.object && input::blank(*view.object, clear), "synthetic desktop point must be blank by real MSAA");
    require(WindowFromPoint(clear) == icons, "native hit must pass zero-alpha pixel to the exact desktop ListView");
    require(is_on(layered, opaque), "native hit must stop at opaque pixel of the same layered window");
    require(is_on(focused, ordinary), "native hit must stop at ordinary occlusion");
    HWND after{};
    require(input::exposed(desktop, nullptr, clear, after), "zero-alpha layered pixel falsely blocks desktop exposure");
    require(!input::exposed(desktop, nullptr, opaque, after), "opaque layered pixel admitted desktop input");
    require(!input::exposed(desktop, nullptr, ordinary, after), "ordinary occlusion admitted desktop input");

    // An opaque lower window seen *through* the higher zero-alpha pixel still blocks.
    const auto blocker = fixture(0, WS_POPUP, 134, 124, 24, 24);
    show(blocker, HWND_TOP);
    require(is_on(blocker, clear), "layered transparent pixel must reveal lower ordinary blocker");
    require(!input::exposed(desktop, nullptr, clear, after), "lower ordinary blocker was ignored");
    require(DestroyWindow(blocker) != FALSE, "cannot remove owned lower blocker");
    require(input::exposed(desktop, nullptr, clear, after), "private desktop did not re-expose behind layered window");

    const RECT bounds{130, 125, 256, 158};
    const auto proxy = input::create(bounds, DefWindowProcW, nullptr);
    require(proxy && input::shape(proxy, bounds, {{130, 125, 155, 158}, {197, 125, 256, 158}}, {}),
            "cannot create disjoint private native proxy");
    show(proxy, after);
    const POINT gap{169, 137}, second{249, 137};
    require(GetWindow(proxy, GW_HWNDNEXT) == root &&
            !(GetWindowLongPtrW(proxy, GWL_EXSTYLE) & WS_EX_TOPMOST), "proxy must remain immediately above desktop and below apps");
    require(WindowFromPoint(clear) == proxy && WindowFromPoint(second) == proxy &&
            WindowFromPoint(gap) == icons && is_on(layered, opaque),
            "native hits must distinguish transparent pixel, opaque pixel, and proxy gap");
    require(input::exposed(desktop, proxy, clear, after) &&
            input::exposed(desktop, proxy, gap, after) &&
            !input::exposed(desktop, proxy, opaque, after), "proxy must not change exposure under layered pixels");
    require(GetFocus() == focused && input_desktop_name() != expected, "proxy stole local focus or moved the input desktop");
    std::puts("Private Win32: layered alpha hit-through, ordinary occlusion and re-exposure, shaped proxy Z and focus passed");
}

int run_private() {
    const auto original = input_desktop_name();
    const auto name = L"DomiroDesktopHit-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const DesktopHandle desktop{CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr)};
    require(desktop.handle && desktop_name(desktop.handle) == name && name != original,
            "cannot establish never-switched desktop");
    wchar_t path[32768];
    const auto length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    require(length && length < ARRAYSIZE(path), "cannot locate private fixture executable");
    auto location = L"WinSta0\\" + name;
    auto command = L"\"" + std::wstring(path, length) + L"\" " + name;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = location.data();
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION process{};
    require(CreateProcessW(path, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process),
            "cannot launch fixture on private desktop");
    CloseHandle(process.hThread);
    const bool exited = WaitForSingleObject(process.hProcess, 12000) == WAIT_OBJECT_0;
    if (!exited) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 3000);
    }
    DWORD code{};
    const bool got_code = GetExitCodeProcess(process.hProcess, &code) != FALSE;
    CloseHandle(process.hProcess);
    require(input_desktop_name() == original, "input desktop changed during private test");
    require(exited && got_code, "private test child did not report an exit code");
    return code == 0 ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 1) return run_private();
        require(argc == 2, "expected only the fixture's generated private desktop name");
        const std::string name(argv[1]);
        require(name.rfind("DomiroDesktopHit-", 0) == 0, "wrong private desktop name prefix");
        exercise(std::wstring(name.begin(), name.end()));
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
