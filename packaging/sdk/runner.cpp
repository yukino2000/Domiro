#include "domiro_behavior.h"
#include "json.hpp"
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {
using Json = nlohmann::json;
constexpr std::size_t max_request = 65536;
constexpr std::size_t max_steps = 4096;

struct Library {
#if defined(_WIN32)
    HMODULE handle;
    explicit Library(const std::filesystem::path &file)
        : handle(LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) {
        if (!handle) throw std::runtime_error("could not load native module: " + std::to_string(GetLastError()));
    }
    ~Library() { FreeLibrary(handle); }
#else
    void *handle;
    explicit Library(const std::filesystem::path &file) : handle(dlopen(file.c_str(), RTLD_LOCAL | RTLD_NOW)) {
        if (!handle) throw std::runtime_error(std::string("could not load native module: ") + dlerror());
    }
    ~Library() { dlclose(handle); }
#endif
    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;

    const DomiroBehaviorV1 &api() const {
#if defined(_WIN32)
        auto symbol = GetProcAddress(handle, DOMIRO_BEHAVIOR_ENTRY);
#else
        auto symbol = dlsym(handle, DOMIRO_BEHAVIOR_ENTRY);
#endif
        if (!symbol) throw std::runtime_error("native module has no " DOMIRO_BEHAVIOR_ENTRY);
        DomiroBehaviorQueryV1 query;
        static_assert(sizeof(query) == sizeof(symbol));
        std::memcpy(&query, &symbol, sizeof(query));
        const auto *table = query();
        if (!table || table->size < sizeof(*table) || table->version != DOMIRO_BEHAVIOR_ABI_VERSION ||
            !table->create || !table->step || !table->destroy) throw std::runtime_error("invalid native behavior ABI 1 table");
        return *table;
    }
};

int32_t int32(const Json &value) {
    if (!value.is_number_integer()) throw std::runtime_error("expected signed int32");
    if (value.is_number_unsigned() && value.get<uint64_t>() > uint64_t(INT32_MAX)) throw std::runtime_error("integer out of int32 range");
    const auto n = value.get<int64_t>();
    if (n < INT32_MIN || n > INT32_MAX) throw std::runtime_error("integer out of int32 range");
    return static_cast<int32_t>(n);
}

Json execute(const Json &request) {
    if (!request.is_object() || request.size() != 3 || !request.contains("library") ||
        !request.contains("initial") || !request.contains("deltas")) throw std::runtime_error("expected {library, initial, deltas}");
    const auto &filename = request["library"].get_ref<const std::string &>();
    if (filename.find('\0') != std::string::npos) throw std::runtime_error("invalid native library path");
    const auto file = std::filesystem::u8path(filename);
    if (!file.is_absolute() || !std::filesystem::is_regular_file(file)) throw std::runtime_error("library must be an absolute regular file path");
    auto initial = int32(request["initial"]);
    const auto &steps = request["deltas"];
    if (!steps.is_array() || steps.size() > max_steps) throw std::runtime_error("deltas must have at most 4096 signed int32 values");
    std::vector<int32_t> deltas;
    deltas.reserve(steps.size());
    for (const auto &delta : steps) deltas.push_back(int32(delta));

    const Library library(file);
    const auto &api = library.api();
    std::unique_ptr<void, decltype(api.destroy)> state(api.create(initial), api.destroy);
    if (!state) throw std::runtime_error("native create callback failed");
    for (auto &delta : deltas) {
        int32_t next = 0;
        if (api.step(state.get(), delta, &next) != 0) throw std::runtime_error("native step callback failed");
        delta = next;
    }
    return Json{{"values", std::move(deltas)}};
}
} // namespace

int main(int argc, char **argv) {
    if (argc != 2 || std::strcmp(argv[1], "--stdin-v1") != 0) {
        std::cerr << "usage: domiro-native-behavior --stdin-v1 (native modules run with the current user's privileges)\n";
        return 2;
    }
    try {
        std::string input(max_request + 1, '\0');
        std::cin.read(input.data(), static_cast<std::streamsize>(input.size()));
        if (std::cin.bad() || std::cin.gcount() > static_cast<std::streamsize>(max_request)) throw std::runtime_error("invalid or oversized request");
        input.resize(static_cast<std::size_t>(std::cin.gcount()));
        std::cout << execute(Json::parse(input)).dump() << '\n';
        return std::cout ? 0 : 1;
    } catch (const std::exception &error) {
        std::cerr << "domiro-native-behavior: " << error.what() << '\n';
        return 1;
    }
}
