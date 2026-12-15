#pragma once

#include "../include/domiro_web.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>
#include <vector>

namespace osr {
namespace asset_detail {

struct Asset {
    std::string_view path;
    const unsigned char* data;
    std::size_t size;
};

// No pointers, native struct layout, padding or terminators are put on the wire.
// After magic + LE64 count, records in path order are LE64 path length, LE64
// body length, path bytes, then body bytes.
inline constexpr unsigned char magic[] = {'D', 'O', 'M', 'A', 'S', 'S', 'E', 1};
inline constexpr std::size_t headerBytes = sizeof(magic) + 8;
inline constexpr std::size_t recordBytes = 16;
inline constexpr auto maxBytes = static_cast<std::size_t>((std::numeric_limits<std::ptrdiff_t>::max)());

// The signed web package uses ASCII URL-safe filenames. The same raw, relative
// key must be valid in both the snapshot and the Chromium URL path.
inline bool canonicalPath(std::string_view path) {
    for (;;) {
        const auto slash = path.find('/');
        const auto part = path.substr(0, slash);
        if (part.empty() || part == "." || part == "..") return false;
        for (const auto ch : part) {
            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                  (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.' || ch == '~'))
                return false;
        }
        if (slash == std::string_view::npos) return true;
        path.remove_prefix(slash + 1);
    }
}

inline void write64(unsigned char*& dst, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8)
        *dst++ = static_cast<unsigned char>(value >> shift);
}

inline std::uint64_t read64(const unsigned char*& src) {
    std::uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 8)
        value |= static_cast<std::uint64_t>(*src++) << shift;
    return value;
}

// Borrow source paths and bodies while sizing/packing; only the metadata is sorted.
inline std::size_t describe(const DomiroWebFile* files, std::size_t count,
                            std::vector<Asset>& assets) {
    if (!files || !count || count > maxBytes / sizeof(DomiroWebFile) ||
        count > (maxBytes - headerBytes) / (recordBytes + 1)) return 0;

    std::size_t bytes = headerBytes;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& file = files[i];
        if (!file.path || (file.size && !file.data)) return 0;
        const std::string_view path(file.path);
        if (!canonicalPath(path) || recordBytes > maxBytes - bytes) return 0;
        bytes += recordBytes;
        if (path.size() > maxBytes - bytes) return 0;
        bytes += path.size();
        if (file.size > maxBytes - bytes) return 0;
        bytes += file.size;
        assets.push_back({path, file.data, file.size});
    }
    std::sort(assets.begin(), assets.end(), [](const Asset& a, const Asset& b) {
        return a.path < b.path;
    });
    for (std::size_t i = 1; i < assets.size(); ++i)
        if (assets[i - 1].path == assets[i].path) return 0;
    return bytes;
}

// The caller owns the immutable mapping. Returned views borrow that mapping.
inline bool unpack(const unsigned char* data, std::size_t bytes, std::vector<Asset>& out) {
    if (!data || bytes < headerBytes || bytes > maxBytes ||
        std::memcmp(data, magic, sizeof(magic)) != 0) return false;

    auto* src = data + sizeof(magic);
    const auto count = read64(src);
    std::size_t remaining = bytes - headerBytes;
    if (!count || count > remaining / (recordBytes + 1)) return false;

    std::vector<Asset> assets;
    for (std::uint64_t i = 0; i < count; ++i) {
        if (remaining < recordBytes) return false;
        const auto pathBytes = read64(src);
        const auto fileBytes = read64(src);
        remaining -= recordBytes;
        if (!pathBytes || pathBytes > remaining) return false;
        const auto pathSize = static_cast<std::size_t>(pathBytes);
        const std::string_view path(reinterpret_cast<const char*>(src), pathSize);
        if (!canonicalPath(path) || (!assets.empty() && assets.back().path >= path)) return false;
        src += pathSize;
        remaining -= pathSize;
        if (fileBytes > remaining) return false;
        const auto fileSize = static_cast<std::size_t>(fileBytes);
        assets.push_back({path, src, fileSize});
        src += fileSize;
        remaining -= fileSize;
    }
    if (remaining != 0) return false;
    out.swap(assets);
    return true;
}

inline void writeAssets(unsigned char* dst, const std::vector<Asset>& assets) {
    std::memcpy(dst, asset_detail::magic, sizeof(asset_detail::magic));
    dst += sizeof(asset_detail::magic);
    write64(dst, assets.size());
    for (const auto& asset : assets) {
        write64(dst, asset.path.size());
        write64(dst, asset.size);
        std::memcpy(dst, asset.path.data(), asset.path.size());
        dst += asset.path.size();
        if (asset.size) {
            std::memcpy(dst, asset.data, asset.size);
            dst += asset.size;
        }
    }
}

} // namespace asset_detail

// Source paths are NUL-terminated; the caller holds all source data immutable
// while sizing and packing into a separate buffer.
inline std::size_t assetBytes(const DomiroWebFile* files, std::size_t count) {
    std::vector<asset_detail::Asset> assets;
    return asset_detail::describe(files, count, assets);
}

inline bool packAssets(unsigned char* dst, std::size_t bytes, const DomiroWebFile* files,
                       std::size_t count) {
    if (!dst || bytes < asset_detail::headerBytes || bytes > asset_detail::maxBytes) return false;
    std::vector<asset_detail::Asset> assets;
    const auto required = asset_detail::describe(files, count, assets);
    if (!required || required != bytes) return false;
    asset_detail::writeAssets(dst, assets);
    return true;
}

} // namespace osr
