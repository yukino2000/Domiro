// SPDX-License-Identifier: MIT
#pragma once
#include "../js-host/behavior_digest.hpp"
#include "../package-verification/package_verification.hpp"
#ifdef DOMIRO_TEST_CEF
#include "../js-host/engine/include/web_api.hpp"
#endif
#include <array>
#include <fstream>
#include <stdexcept>

namespace domiro::fixture {
// Test/benchmark callers intentionally trust their build's staged fixture binary.
inline package_verification::BehaviorComponent component(const std::filesystem::path& directory) {
#ifdef _WIN32
    constexpr auto leaf = "domiro-behavior-runtime.dll";
#else
    constexpr auto leaf = "libdomiro-behavior-runtime.so";
#endif
    const auto path = std::filesystem::canonical(directory) / leaf;
    constexpr std::size_t jsLimit = 32 * 1024 * 1024, webLimit = 512 * 1024 * 1024;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path)))
        throw std::runtime_error("invalid staged fixture component");
    const auto size = std::filesystem::file_size(path);
    if (size > webLimit) throw std::runtime_error("invalid staged fixture component");
    const auto limit = size > jsLimit ? webLimit : jsLimit;
    std::ifstream input(path, std::ios::binary);
    behavior::Sha256 hash;
    std::array<char, 65536> buffer;
    while (input.read(buffer.data(), buffer.size()) || input.gcount())
        hash.update(buffer.data(), static_cast<std::size_t>(input.gcount()));
    if (!input.eof() || input.bad()) throw std::runtime_error("cannot read staged fixture component");
    return {path, hash.finish(), limit};
}
#ifdef DOMIRO_TEST_CEF
class WebScope {
    package_verification::LoadedBehaviorComponent module;
    const DomiroWebApi* api;
public:
    explicit WebScope(const package_verification::BehaviorComponent& image):module(image){
        auto get=reinterpret_cast<DomiroWebGetter>(module.symbol("domiro_web_v3"));
        if(!get || !(api=get()) || !api->start())throw std::runtime_error("cannot start fixture CEF");
    }
    ~WebScope(){if(!api->stop())std::terminate();}
};
#endif
}
