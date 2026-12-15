// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
namespace domiro::player {
// Explorer's hierarchy is not a stable Windows API. Inspect it read-only and
// refuse unknown arrangements; never send private shell messages to create a plane.
inline bool explorer_process(DWORD pid) {
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t actual[MAX_PATH]{}, expected[MAX_PATH]{};
    DWORD length = MAX_PATH;
    const bool queried = QueryFullProcessImageNameW(process, 0, actual, &length) != 0;
    CloseHandle(process);
    if (!queried) return false;
    const auto root = GetWindowsDirectoryW(expected, MAX_PATH);
    constexpr wchar_t exe[] = L"\\explorer.exe";
    if (!root || root >= MAX_PATH || root + ARRAYSIZE(exe) > MAX_PATH) return false;
    for (unsigned i = 0; i < ARRAYSIZE(exe); ++i) expected[root + i] = exe[i];
    return CompareStringOrdinal(actual, length, expected, -1, TRUE) == CSTR_EQUAL;
}

struct WallpaperPlacement {
    HWND parent{};
    HWND icons{}; // Raised desktop: insert directly below this Progman child.
};

inline WallpaperPlacement wallpaper_placement() {
    const auto shell = GetShellWindow();
    DWORD pid = 0;
    if (!shell || !GetWindowThreadProcessId(shell, &pid) || !explorer_process(pid)) return {};
    const auto belongs = [pid](HWND hwnd) {
        DWORD actual = 0;
        return hwnd && GetWindowThreadProcessId(hwnd, &actual) && pid == actual;
    };
    const auto visible = [&](HWND hwnd) {
        return belongs(hwnd) && IsWindowVisible(hwnd) &&
               !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST);
    };
    const auto usable = [&](HWND plane) {
        return visible(plane) &&
               !FindWindowExW(plane, nullptr, L"SHELLDLL_DefView", nullptr);
    };
    const auto manager = FindWindowW(L"Progman", nullptr);
    if (!belongs(manager)) return {};
    const auto icons = FindWindowExW(manager, nullptr, L"SHELLDLL_DefView", nullptr);
    if (belongs(icons)) {
        // On a raised desktop WorkerW itself paints wallpaper. A child of
        // that window can be obscured by other Progman children. The sibling
        // slot after DefView is behind icons but above the wallpaper worker.
        const auto worker = FindWindowExW(manager, icons, L"WorkerW", nullptr);
        if (worker) {
            if (!visible(manager) || !usable(worker) ||
                GetAncestor(icons, GA_PARENT) != manager || GetAncestor(worker, GA_PARENT) != manager)
                return {};
            return {manager, icons};
        }
    }
    // Classic desktop: a top-level WorkerW behind the icon host.
    auto window = GetTopWindow(nullptr);
    for (unsigned i = 0; window && i < 1024; ++i, window = GetWindow(window, GW_HWNDNEXT)) {
        if (!belongs(window) || !belongs(FindWindowExW(window, nullptr, L"SHELLDLL_DefView", nullptr))) continue;
        const auto plane = FindWindowExW(nullptr, window, L"WorkerW", nullptr);
        if (usable(plane)) return {plane};
    }
    return {};
}
} // namespace domiro::player
