// SPDX-License-Identifier: MIT
#include "bytecode_cache.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using Path = std::filesystem::path;
int start(int argc, const Path::value_type* const* argv) try {
    if (argc < 2 || argc > 3)
        throw std::invalid_argument("usage: domiro-prepare-behavior-cache <absolute app.manifest.json> [absolute compiler]");
    const Path manifest(argv[1]);
    if (!manifest.is_absolute() || manifest.filename() != "app.manifest.json" ||
        !std::filesystem::is_regular_file(std::filesystem::symlink_status(manifest)))
        throw std::invalid_argument("expected an absolute regular app.manifest.json");
    constexpr std::size_t limit = 256 * 1024;
    std::ifstream input(manifest, std::ios::binary);
    std::string bytes(limit + 1, '\0');
    if (!input) throw std::runtime_error("cannot open app.manifest.json");
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.bad() || static_cast<std::size_t>(input.gcount()) > limit)
        throw std::runtime_error("cannot read app.manifest.json within size limit");
    bytes.resize(static_cast<std::size_t>(input.gcount()));
    const Path compiler = argc == 3 ? Path(argv[2]) : Path{};
    if (argc == 3 && !compiler.is_absolute()) throw std::invalid_argument("expected an absolute compiler path");
    const auto behavior = domiro::AuthorizedBehavior::read(manifest, bytes, domiro::BytecodeCacheMode::populate, compiler);
    const char* state = !behavior ? "data-only" : behavior->cacheHit() ? "hit" : behavior->paired().empty() ? "source" : "compiled";
    std::cout << "{\"format\":\"domiro.behavior.cache-prepare/1\",\"state\":\"" << state << "\"}\n";
    return std::cout ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
}
#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return start(argc, argv); }
#else
int main(int argc, char** argv) { return start(argc, argv); }
#endif
