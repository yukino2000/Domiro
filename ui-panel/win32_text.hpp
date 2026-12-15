// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <richedit.h>
#include <stdexcept>
#include <string>
#include <string_view>

namespace domiro::panel {

inline HWND create_panel_text(DWORD flags, HWND parent, HMENU id, HINSTANCE instance) {
    static const auto dll = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) throw std::runtime_error("cannot load Windows Rich Edit");
    const auto hwnd = CreateWindowExW(0, MSFTEDIT_CLASS, L"", flags | WS_TABSTOP | ES_MULTILINE | ES_READONLY |
        ES_NOHIDESEL, 0, 0, 0, 0, parent, id, instance, nullptr);
    if (hwnd) {
        SendMessageW(hwnd, EM_SETUNDOLIMIT, 0, 0);
        SendMessageW(hwnd, EM_EXLIMITTEXT, 0, 64 * 1024);
    }
    return hwnd;
}

inline LONG text_length(HWND edit) {
    GETTEXTLENGTHEX args{GTL_PRECISE | GTL_NUMCHARS, 1200};
    return static_cast<LONG>(SendMessageW(edit, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&args), 0));
}

inline std::wstring normalized_panel_text(std::wstring_view text) {
    std::wstring result;
    result.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
        result += text[i] == L'\n' ? L'\r' : text[i];
    }
    return result;
}

inline void write_panel_text(HWND edit, std::wstring_view text, bool append) {
    const auto stable = normalized_panel_text(text);
    CHARRANGE old{};
    SendMessageW(edit, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&old));
    CHARRANGE replace{append ? text_length(edit) : 0, -1};
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&replace));
    SendMessageW(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(stable.c_str()));
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&old));
}

inline void size_panel_text(HWND edit, RECT rect, UINT dpi, LONG pad) {
    InflateRect(&rect, -pad, -pad);
    if (IsRectEmpty(&rect)) return;
    SendMessageW(edit, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&rect));
    if (const auto dc = GetDC(edit)) {
        SendMessageW(edit, EM_SETTARGETDEVICE, reinterpret_cast<WPARAM>(dc), MulDiv(rect.right - rect.left, 1440, dpi));
        ReleaseDC(edit, dc);
    }
}

} // namespace domiro::panel
