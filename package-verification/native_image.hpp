// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace domiro::package_verification::detail {
class Image {
public:
    explicit Image(std::string_view data) : data_(data) {}
    void range(std::uint64_t start, std::uint64_t length) const {
        if (start > data_.size() || length > data_.size() - start) throw std::runtime_error("truncated native frame image");
    }
    std::uint64_t number(std::uint64_t start, unsigned n, bool bigEndian = false) const {
        range(start, n);
        std::uint64_t value = 0;
        for (unsigned i = 0; i < n; ++i) {
            const auto shift = (bigEndian ? n - 1 - i : i) * 8;
            value |= std::uint64_t(static_cast<unsigned char>(data_[start + i])) << shift;
        }
        return value;
    }
    std::string_view name(std::uint64_t start, std::uint64_t limit) const {
        range(start, limit);
        const auto value = data_.substr(start, std::min<std::uint64_t>(limit, 129));
        const auto end = value.find('\0');
        if (!end || end == value.npos) throw std::runtime_error("invalid native frame dependency name");
        return value.substr(0, end);
    }
private:
    std::string_view data_;
};

inline void need(bool yes) {
    if (!yes) throw std::runtime_error("invalid or unsupported native frame library image");
}

struct UnsupportedArchitecture : std::runtime_error {
    UnsupportedArchitecture() : std::runtime_error("unsupported architecture (expected x64)") {}
};

struct Region { std::uint64_t address, offset, size; };
inline Region atAddress(const std::vector<Region>& regions, std::uint64_t address, std::uint64_t length) {
    for (const auto& r : regions) {
        if (address < r.address || address - r.address > r.size) continue;
        const auto offset = address - r.address;
        if (length <= r.size - offset) return { address, r.offset + offset, r.size - offset };
    }
    throw std::runtime_error("native frame image reference outside mapped file");
}

inline void auditNativeImage(std::string_view bytes) {
    const Image i(bytes);
    std::vector<Region> regions;
#ifdef _WIN32
    need(i.number(0, 2) == 0x5a4d);
    const auto pe = i.number(60, 4);
    need(i.number(pe, 4) == 0x4550 && (i.number(pe + 22, 2) & 0x2002) == 0x2002);
    const auto count = i.number(pe + 6, 2), header = i.number(pe + 20, 2), opt = pe + 24;
    const auto magic = i.number(opt, 2);
    need(count > 0 && count <= 96 &&
         ((magic == 0x20b && header >= 112) || (magic == 0x10b && header >= 96)));
    i.range(opt, header + 40 * count);
    if (i.number(pe + 4, 2) != 0x8664) throw UnsupportedArchitecture();
    need(header >= 240 && magic == 0x20b && i.number(opt + 108, 4) >= 16);
    // Delay, bound and CLR imports require separate resolution policy; reject all.
    for (const auto entry : {11u, 13u, 14u}) need(!i.number(opt + 112 + 8 * entry, 8));
    regions.reserve(count);
    for (std::uint64_t s = 0; s < count; ++s) {
        const auto p = opt + header + 40 * s;
        const auto size = i.number(p + 16, 4), offset = i.number(p + 20, 4);
        i.range(offset, size);
        regions.push_back({i.number(p + 12, 4), offset, size});
    }
    auto address = i.number(opt + 120, 4), imports = i.number(opt + 124, 4);
    if (!address && !imports) return;
    need(address && imports >= 20 && imports <= 20 * 257);
    while (imports >= 20) {
        const auto p = atAddress(regions, address, 20).offset;
        if (!i.number(p, 8) && !i.number(p + 8, 8) && !i.number(p + 16, 4)) return;
        const auto n = atAddress(regions, i.number(p + 12, 4), 1);
        auto name = std::string(i.name(n.offset, n.size));
        for (auto& c : name) if (c >= 'A' && c <= 'Z') c = char(c + 'a' - 'A');
        constexpr std::string_view allowed[] = {"kernel32.dll", "ntdll.dll", "msvcrt.dll", "ucrtbase.dll", "advapi32.dll",
            "bcrypt.dll", "api-ms-win-crt-runtime-l1-1-0.dll", "api-ms-win-crt-heap-l1-1-0.dll",
            "api-ms-win-crt-string-l1-1-0.dll", "api-ms-win-crt-stdio-l1-1-0.dll", "api-ms-win-crt-math-l1-1-0.dll",
            "api-ms-win-crt-private-l1-1-0.dll", "api-ms-win-crt-convert-l1-1-0.dll",
            "api-ms-win-crt-locale-l1-1-0.dll", "api-ms-win-crt-environment-l1-1-0.dll",
            "api-ms-win-crt-filesystem-l1-1-0.dll", "api-ms-win-crt-time-l1-1-0.dll", "api-ms-win-crt-utility-l1-1-0.dll"};
        if (std::find(std::begin(allowed), std::end(allowed), name) == std::end(allowed)) throw std::runtime_error("unsafe native frame dependency");
        address += 20; imports -= 20;
    }
    need(false);
#else
    need(i.number(0, 4) == 0x464c457f);
    const auto elfClass = i.number(4, 1), encoding = i.number(5, 1);
    need((elfClass == 1 || elfClass == 2) && (encoding == 1 || encoding == 2) && i.number(6, 1) == 1);
    i.range(0, elfClass == 2 ? 64 : 52);
    const bool bigEndian = encoding == 2;
    need(i.number(16, 2, bigEndian) == 3);
    if (i.number(18, 2, bigEndian) != 62) throw UnsupportedArchitecture();
    need(elfClass == 2 && !bigEndian);
    const auto ph = i.number(32, 8), size = i.number(54, 2), count = i.number(56, 2);
    need(size == 56 && count > 0 && count <= 128);
    i.range(ph, size * count);
    std::uint64_t dynamic = 0, dynamicSize = 0;
    for (std::uint64_t s = 0; s < count; ++s) {
        const auto p = ph + size * s, kind = i.number(p, 4);
        const auto offset = i.number(p + 8, 8), len = i.number(p + 32, 8);
        if (kind == 1 || kind == 2) i.range(offset, len);
        if (kind == 1) regions.push_back({i.number(p + 16, 8), offset, len});
        if (kind == 2) { need(!dynamicSize && len >= 16 && len % 16 == 0 && len <= 64 * 1024); dynamic = offset; dynamicSize = len; }
        need(kind != 3); // single library, no interpreter
    }
    need(dynamicSize != 0);
    std::vector<std::uint64_t> deps;
    std::uint64_t address = 0, strings = 0;
    bool ended = false;
    for (std::uint64_t t = dynamic; t < dynamic + dynamicSize; t += 16) {
        const auto tag = i.number(t, 8), value = i.number(t + 8, 8);
        if (!tag) { ended = true; break; }
        if (tag == 1) { need(deps.size() < 64); deps.push_back(value); }
        if (tag == 5) { need(!address); address = value; }
        if (tag == 10) { need(!strings); strings = value; }
        // Search path, audit/filter/auxiliary loading, and text relocation are not supported.
        if (tag == 15 || tag == 29 || tag == 22 || tag == 0x6ffffefb || tag == 0x6ffffefc ||
            tag == 0x7ffffffd || tag == 0x7fffffff || (tag == 30 && (value & 4)))
            throw std::runtime_error("unsafe native frame dependency metadata");
    }
    need(ended && address && strings);
    const auto table = atAddress(regions, address, strings);
    constexpr std::string_view allowed[] = {"libc.so.6", "libm.so.6", "libdl.so.2", "libpthread.so.0", "librt.so.1",
        "libgcc_s.so.1", "libstdc++.so.6", "ld-linux-x86-64.so.2"};
    for (const auto offset : deps) {
        need(offset < strings);
        const auto name = i.name(table.offset + offset, strings - offset);
        if (std::find(std::begin(allowed), std::end(allowed), name) == std::end(allowed)) throw std::runtime_error("unsafe native frame dependency");
    }
#endif
}
}
