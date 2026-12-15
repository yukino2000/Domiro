// SPDX-License-Identifier: MIT
#ifdef _WIN32
#include "win32.hpp"
#else
#include "gtk3.hpp"
#endif

#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
int run(const std::filesystem::path& path, bool inspect) {
    std::ifstream source(path, std::ios::binary);
    if (!source) throw std::runtime_error("cannot open panel definition");
    std::string contents(256 * 1024 + 1, '\0');
    source.read(contents.data(), static_cast<std::streamsize>(contents.size()));
    contents.resize(static_cast<std::size_t>(source.gcount()));
    if (inspect) {
        std::cout << domiro::panel::inspect_styles(contents) << '\n';
        return 0;
    }
    auto def = domiro::panel::Definition::parse(contents);
    auto local = [](const domiro::panel::LocalControlEvent& event) {
        if (event.signal != domiro::panel::LocalControlSignal::Changed)
            std::cout << (event.signal == domiro::panel::LocalControlSignal::Submitted
                ? "entry.submit " : "button.press ") << event.target << '\n';
    };
    auto emit = [](std::string_view event) { std::cout << event << '\n' << std::flush; };
#ifdef _WIN32
    return domiro::panel::run_win32(def, RECT{120, 120, 600, 340}, "local-note", emit, local);
#else
    return domiro::panel::run_gtk3(def, 480, 220, "local-note", emit, local);
#endif
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    const bool inspect = argc > 1 && std::filesystem::path(argv[1]) == "--styles";
    if (argc != (inspect ? 3 : 2)) {
        std::cerr << "usage: domiro-native-panel [--styles] <definition.panel.json>\n";
        return 2;
    }
    try { return run(argv[inspect ? 2 : 1], inspect); }
    catch (const std::exception& error) { std::cerr << "native panel: " << error.what() << '\n'; return 1; }
}
