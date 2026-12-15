// SPDX-License-Identifier: MIT
#pragma once

#include "core/string/ustring.h"

#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace domiro_shader {
struct PreprocessInput {
    static constexpr size_t max_file = 256 * 1024;
    std::map<std::string, String, std::less<>> includes;
    std::string missing;

    bool load(const std::filesystem::path &path, std::string &error);
    static bool decode(std::string_view bytes, String &source);
    static bool valid_source_path(std::string_view path);
    static Error resolve(void *context, const String &current, const String &reference, String &canonical, String &code);
};
}
