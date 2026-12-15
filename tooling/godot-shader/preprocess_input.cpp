// SPDX-License-Identifier: MIT
#include "preprocess_input.hpp"

#include <fstream>
#include <optional>
#include <vector>

namespace domiro_shader {
namespace {
constexpr std::string_view root = "res://";
constexpr size_t max_path = 1024;
constexpr size_t max_count = 32;
constexpr size_t max_total = 1024 * 1024;
constexpr size_t max_snapshot = max_total + max_count * (8 + max_path);
constexpr std::string_view include_suffix = ".gdshaderinc";

bool component_ok(std::string_view part) {
    if (part.empty() || part.back() == '.' || part.back() == ' ') return false;
    for (char c : part) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '_' || c == '-' || c == '.' || c == ' ')) return false;
    }
    const auto stem = part.substr(0, part.find('.'));
    char folded[4]{};
    if (stem.size() == 3 || stem.size() == 4) {
        for (size_t i = 0; i < stem.size(); ++i) {
            const char c = stem[i];
            folded[i] = (c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c;
        }
        const std::string_view device(folded, stem.size());
        if (device == "CON" || device == "PRN" || device == "AUX" || device == "NUL" ||
                (device.size() == 4 && (device.starts_with("COM") || device.starts_with("LPT")) &&
                        device[3] >= '0' && device[3] <= '9')) return false;
    }
    return true;
}

bool split(std::string_view path, std::vector<std::string_view> &parts, bool relative) {
    for (;;) {
        const auto slash = path.find('/');
        const auto part = path.substr(0, slash);
        if (relative && part == "..") {
            if (parts.empty()) return false;
            parts.pop_back();
        } else if (!(relative && part == ".")) {
            if (!component_ok(part)) return false;
            parts.push_back(part);
        }
        if (slash == path.npos) return true;
        path.remove_prefix(slash + 1);
    }
}

bool canonical_ok(std::string_view path, std::string_view suffix) {
    if (path.size() > max_path || !path.starts_with(root) || !path.ends_with(suffix)) return false;
    std::vector<std::string_view> parts;
    if (!split(path.substr(root.size()), parts, false)) return false;
    return parts.back().size() > suffix.size();
}

std::optional<std::string> canonical_include(std::string_view current, std::string_view reference) {
    if (reference.size() > max_path || !reference.ends_with(include_suffix)) return {};
    if (reference.starts_with(root)) {
        return canonical_ok(reference, include_suffix) ? std::optional<std::string>(reference) : std::nullopt;
    }
    if (!current.starts_with(root)) return {};
    std::vector<std::string_view> parts;
    if (!split(current.substr(root.size()), parts, false)) return {};
    parts.pop_back();
    if (!split(reference, parts, true) || parts.empty() || parts.back().size() <= include_suffix.size()) return {};
    std::string path(root);
    for (const auto part : parts) {
        if (path.size() != root.size()) path += '/';
        path += part;
    }
    if (path.size() > max_path) return {};
    return path;
}

uint32_t read_length(const char *bytes) {
    const auto *p = reinterpret_cast<const unsigned char *>(bytes);
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
}

bool PreprocessInput::decode(std::string_view bytes, String &source) {
    if (bytes.find('\0') != bytes.npos || source.append_utf8(bytes.data(), static_cast<int>(bytes.size())) != OK ||
            source.contains_char(0xffff)) return false;
    if (source.contains_char('\r')) source = source.replace("\r\n", "\n").replace("\r", "\n");
    if (!source.is_empty() && source[source.length() - 1] != '\n') source += U'\n';
    return true;
}

bool PreprocessInput::valid_source_path(std::string_view path) {
    return canonical_ok(path, ".gdshader") || canonical_ok(path, ".shader");
}

bool PreprocessInput::load(const std::filesystem::path &path, std::string &error) {
    auto fail = [&](const char *message) { error = message; return false; };
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return fail("expected a regular --include-snapshot file");
    std::ifstream in(path, std::ios::binary);
    if (!in) return fail("cannot open --include-snapshot");
    std::string bytes(max_snapshot + 1, '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (in.bad() || static_cast<size_t>(in.gcount()) > max_snapshot) return fail("include snapshot byte limit exceeded");
    std::string_view data(bytes.data(), static_cast<size_t>(in.gcount()));
    size_t total = 0;
    while (!data.empty()) {
        if (includes.size() == max_count) return fail("include snapshot exceeds 32 files");
        if (data.size() < 8) return fail("truncated include snapshot header");
        const uint32_t key_size = read_length(data.data());
        const uint32_t code_size = read_length(data.data() + 4);
        data.remove_prefix(8);
        if (key_size > max_path || code_size > max_file || total + code_size > max_total) {
            return fail("include snapshot path or text size limit exceeded");
        }
        if (data.size() < key_size + code_size) return fail("truncated include snapshot record");
        const auto key = data.substr(0, key_size);
        if (!canonical_ok(key, include_suffix)) return fail("invalid canonical include snapshot path");
        if (includes.contains(key)) return fail("duplicate include snapshot path");
        String code;
        if (!decode(data.substr(key_size, code_size), code)) return fail("invalid UTF-8 include snapshot source");
        includes.emplace(key, std::move(code));
        data.remove_prefix(key_size + code_size);
        total += code_size;
    }
    return true;
}

Error PreprocessInput::resolve(void *context, const String &current, const String &reference, String &canonical, String &code) {
    auto &snapshot = *static_cast<PreprocessInput *>(context);
    const auto current_bytes = current.utf8();
    const auto ref_bytes = reference.utf8();
    const auto path = canonical_include(current_bytes.get_data(), ref_bytes.get_data());
    if (!path) return ERR_INVALID_PARAMETER;
    canonical = path->c_str(); // Canonical path components are restricted to ASCII.
    const auto found = snapshot.includes.find(*path);
    if (found == snapshot.includes.end()) {
        if (snapshot.includes.size() == max_count) return ERR_OUT_OF_MEMORY;
        snapshot.missing = *path;
        return ERR_FILE_NOT_FOUND;
    }
    code = found->second;
    return OK;
}
}
