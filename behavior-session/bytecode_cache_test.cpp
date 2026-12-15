// SPDX-License-Identifier: MIT
#include "bytecode_cache.hpp"
#include "scene_behavior.hpp"
#include <fstream>
#include <iostream>
#include <iterator>

int main(int argc, char** argv) try {
    if (argc != 3) return 2;
    const auto manifest = std::filesystem::absolute(argv[2]);
    std::ifstream open(manifest, std::ios::binary);
    if (!open) return 2;
    const std::string bytes{std::istreambuf_iterator<char>(open), {}};
    const auto mode = std::string_view(argv[1]) == "populate" ? domiro::BytecodeCacheMode::populate : domiro::BytecodeCacheMode::readOnly;
    const auto loaded = domiro::AuthorizedBehavior::read(manifest, bytes, mode);
    if (!loaded) { std::cout << "data only\n"; return 0; }
    domiro::SceneBehavior run(loaded->source(), loaded->paired(), false, nullptr, nullptr, nullptr, {}, &loaded->component());
    run.advance(2 * run.stepSeconds());
    const auto xyz = run.positions().at(0).position;
    std::cout << (loaded->cacheHit() ? "hit" : loaded->paired().empty() ? "source" : "compiled")
              << ' ' << run.ticks() << ' ' << xyz.x << ' ' << xyz.y << ' ' << xyz.z << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
