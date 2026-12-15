// SPDX-License-Identifier: MIT
#pragma once
#include <string>
#include <string_view>

namespace domiro::behavior {
namespace detail {
struct InputNamedKey { unsigned vk; std::string_view code; };
// Win32 virtual-key numbers, expressed without a platform header. Generic
// modifiers have no sided W3C code; platform adapters can resolve them first.
inline constexpr InputNamedKey inputNamedKeys[] = {
    {0x08,"Backspace"}, {0x09,"Tab"}, {0x0d,"Enter"}, {0x13,"Pause"}, {0x14,"CapsLock"},
    {0x1b,"Escape"}, {0x20,"Space"}, {0x21,"PageUp"}, {0x22,"PageDown"}, {0x23,"End"}, {0x24,"Home"},
    {0x25,"ArrowLeft"}, {0x26,"ArrowUp"}, {0x27,"ArrowRight"}, {0x28,"ArrowDown"},
    {0x2c,"PrintScreen"}, {0x2d,"Insert"}, {0x2e,"Delete"},
    {0x5b,"MetaLeft"}, {0x5c,"MetaRight"}, {0x5d,"ContextMenu"}, {0x5f,"Sleep"},
    {0x6a,"NumpadMultiply"}, {0x6b,"NumpadAdd"}, {0x6c,"NumpadComma"},
    {0x6d,"NumpadSubtract"}, {0x6e,"NumpadDecimal"}, {0x6f,"NumpadDivide"},
    {0x90,"NumLock"}, {0x91,"ScrollLock"},
    {0xa0,"ShiftLeft"}, {0xa1,"ShiftRight"}, {0xa2,"ControlLeft"}, {0xa3,"ControlRight"},
    {0xa4,"AltLeft"}, {0xa5,"AltRight"},
    {0xa6,"BrowserBack"}, {0xa7,"BrowserForward"}, {0xa8,"BrowserRefresh"}, {0xa9,"BrowserStop"},
    {0xaa,"BrowserSearch"}, {0xab,"BrowserFavorites"}, {0xac,"BrowserHome"},
    {0xad,"AudioVolumeMute"}, {0xae,"AudioVolumeDown"}, {0xaf,"AudioVolumeUp"},
    {0xb0,"MediaTrackNext"}, {0xb1,"MediaTrackPrevious"}, {0xb2,"MediaStop"}, {0xb3,"MediaPlayPause"},
    {0xb4,"LaunchMail"}, {0xb5,"MediaSelect"}, {0xb6,"LaunchApp1"}, {0xb7,"LaunchApp2"},
    {0xba,"Semicolon"}, {0xbb,"Equal"}, {0xbc,"Comma"}, {0xbd,"Minus"}, {0xbe,"Period"},
    {0xbf,"Slash"}, {0xc0,"Backquote"}, {0xdb,"BracketLeft"}, {0xdc,"Backslash"},
    {0xdd,"BracketRight"}, {0xde,"Quote"}, {0xe2,"IntlBackslash"},
};

inline unsigned inputCodeNumber(std::string_view code, std::string_view prefix, unsigned limit) noexcept {
    if (code.substr(0, prefix.size()) != prefix) return 0;
    code.remove_prefix(prefix.size());
    if (code.empty() || code.size() > 3 || code.front() == '0') return 0;
    unsigned value = 0;
    for (const auto c : code) {
        if (c < '0' || c > '9') return 0;
        value = value * 10 + static_cast<unsigned>(c - '0');
    }
    return value <= limit ? value : 0;
}

inline bool inputCodeChar(std::string_view code, std::string_view prefix, char first, char last) noexcept {
    return code.size() == prefix.size() + 1 && code.substr(0, prefix.size()) == prefix &&
        code.back() >= first && code.back() <= last;
}
}

inline std::string inputKeyName(unsigned vk) {
    if (vk == 0 || vk > 254) return {};
    if (vk >= 0x41 && vk <= 0x5a) return std::string("Key") + static_cast<char>(vk);
    if (vk >= 0x30 && vk <= 0x39) return std::string("Digit") + static_cast<char>(vk);
    if (vk >= 0x60 && vk <= 0x69) return std::string("Numpad") + static_cast<char>('0' + vk - 0x60);
    if (vk >= 0x70 && vk <= 0x87) return "F" + std::to_string(vk - 0x70 + 1);
    for (const auto& row : detail::inputNamedKeys) if (row.vk == vk) return std::string(row.code);
    return "VK" + std::to_string(vk);
}

inline bool validInputKeyCode(std::string_view code) noexcept {
    using namespace detail;
    if (inputCodeChar(code, "Key", 'A', 'Z') || inputCodeChar(code, "Digit", '0', '9') ||
        inputCodeChar(code, "Numpad", '0', '9') || inputCodeNumber(code, "F", 24) ||
        inputCodeNumber(code, "VK", 254) || code == "NumpadEnter") return true;
    for (const auto& row : inputNamedKeys) if (row.code == code) return true;
    return false;
}

inline bool validInputKey(std::string_view selector) noexcept {
    return selector == "Any" || validInputKeyCode(selector);
}

inline std::string canonicalInputKey(std::string code) {
    if (const auto vk = detail::inputCodeNumber(code, "VK", 254)) return inputKeyName(vk);
    return code;
}
}
