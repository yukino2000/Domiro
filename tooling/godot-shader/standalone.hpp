// SPDX-License-Identifier: MIT
#pragma once

#include "core/string/string_name.h"

#include <array>
#include <cstdio>
#include <type_traits>

namespace domiro_standalone {
// Formatting for diagnostics only. The engine Variant registry is not linked.
inline String as_text(const String &v) { return v; }
inline String as_text(const StringName &v) { return String(v); }
inline String as_text(const char *v) { return String(v); }
inline String as_text(const char32_t *v) { return String(v); }
template <typename T, std::enable_if_t<std::is_arithmetic_v<T>, int> = 0>
String as_text(T v) {
    if constexpr (std::is_floating_point_v<T>) return String::num(v);
    else if constexpr (std::is_unsigned_v<T>) return String::num_uint64(v);
    else return itos(v);
}
template <typename T, std::enable_if_t<std::is_enum_v<T>, int> = 0>
String as_text(T v) { return as_text(static_cast<std::underlying_type_t<T>>(v)); }

template <typename T>
String format_arg(const T &v, char32_t spec) {
    if constexpr (std::is_integral_v<T>) {
        if (spec == U'x' || spec == U'X') return String::num_uint64(static_cast<uint64_t>(v), 16, spec == U'X');
    }
    return as_text(v);
}

template <typename... Args>
String format(const String &text, const Args &...args) {
    using Formatter = String (*)(const void *, char32_t);
    const std::array<Formatter, sizeof...(Args)> formatters{+[](const void *v, char32_t spec) {
        return format_arg(*static_cast<const Args *>(v), spec);
    }...};
    const std::array<const void *, sizeof...(Args)> values{&args...};
    String out;
    int pos = 0;
    size_t arg = 0;
    for (int i = 0; i < text.length(); ++i) {
        if (text[i] != U'%') continue;
        out += text.substr(pos, i - pos);
        const int percent = i++;
        while (i < text.length() && (text[i] == U'.' || text[i] == U'-' || (text[i] >= U'0' && text[i] <= U'9'))) ++i;
        if (i == text.length()) return out + text.substr(percent);
        if (text[i] == U'%') out += U'%';
        else if (arg < values.size()) {
            out += formatters[arg](values[arg], text[i]);
            ++arg;
        } else out += text.substr(percent, i + 1 - percent);
        pos = i + 1;
    }
    return out + text.substr(pos);
}
}
