#include "host.hpp"

#include <iostream>
#include <stdexcept>

namespace {
#ifdef _WIN32
using Arg = std::wstring_view;
constexpr Arg runFlag = L"--run", endpointFlag = L"--endpoint", manifestFlag = L"--manifest";
constexpr Arg capabilitiesFlag = L"--capabilities", checkManifestFlag = L"--check-manifest";
#else
using Arg = std::string_view;
constexpr Arg runFlag = "--run", endpointFlag = "--endpoint", manifestFlag = "--manifest";
constexpr Arg capabilitiesFlag = "--capabilities", checkManifestFlag = "--check-manifest";
#endif

int run(int argc, const std::filesystem::path::value_type* const* argv) {
    try {
        if (argc == 2 && Arg(argv[1]) == capabilitiesFlag) {
            std::cout << domiro::capabilities().dump() << '\n';
            return 0;
        }
        if (argc == 3 && Arg(argv[1]) == checkManifestFlag) {
            domiro::Host::checkManifest(std::filesystem::path(argv[2]));
            return 0;
        }
        if (argc != 7) throw std::invalid_argument("usage: domiro-host --run <uuid> --endpoint <path> --manifest <file>");
        Arg runId, endpoint, manifest;
        for (int i = 1; i < argc; i += 2) {
            const Arg flag = argv[i];
            const Arg value = argv[i + 1];
            if (value.empty()) throw std::invalid_argument("empty argument value");
            if (flag == runFlag && runId.empty()) runId = value;
            else if (flag == endpointFlag && endpoint.empty()) endpoint = value;
            else if (flag == manifestFlag && manifest.empty()) manifest = value;
            else throw std::invalid_argument("unknown or duplicate argument");
        }
        std::string id;
        if (runId.size() == 36) {
            for (const auto c : runId) {
                if (static_cast<unsigned long>(c) > 127UL) throw std::invalid_argument("invalid run UUID");
                id.push_back(static_cast<char>(c));
            }
        }
        if (!domiro::isUuid(id)) throw std::invalid_argument("invalid run UUID");
        domiro::HostOptions options;
        options.onReady = [] { std::cout << "READY\n" << std::flush; };
        domiro::Host host(id, std::filesystem::path(manifest), std::move(options));
        return domiro::serve(host, std::filesystem::path(endpoint));
    } catch (const std::exception& e) {
        std::cerr << "domiro-host: " << e.what() << '\n';
        return 1;
    }
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return run(argc, argv); }
#else
int main(int argc, char** argv) { return run(argc, argv); }
#endif
