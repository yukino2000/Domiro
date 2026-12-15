// SPDX-License-Identifier: MIT
#include "run_registration.hpp"
#include "../runtime-host/vendor/json.hpp"

#include <fstream>
#include <iostream>
#include <regex>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <userenv.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
namespace fs = std::filesystem;
using domiro::RunRegistration;

void require(bool condition, const char* problem) {
    if (!condition) throw std::runtime_error(problem);
}

fs::path expectedRoot() {
#ifdef _WIN32
    HANDLE token{};
    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token), "cannot query test token");
    wchar_t profile[32768];
    DWORD size = sizeof(profile) / sizeof(profile[0]);
    const bool success = GetUserProfileDirectoryW(token, profile, &size);
    CloseHandle(token);
    require(success, "cannot locate test account profile");
    require(SetEnvironmentVariableW(L"USERPROFILE", L"Z:\\untrusted-profile"), "cannot alter test environment");
    return fs::path(profile) / L".domiro-runs";
#else
    return fs::path("/tmp") / ("domiro-run-" + std::to_string(::getuid()));
#endif
}

struct Cleanup {
    fs::path path;
    ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
};
}

int main() try {
    const auto root = expectedRoot();
    const std::string project = "test \"quoted\" \\ \n \xe6\x89\x8b";
    RunRegistration first(project);
    RunRegistration neighbor("neighbor");
    const std::regex uuid("[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}");
    require(std::regex_match(first.runId(), uuid) && first.runId() != neighbor.runId(), "bad or reused Run ID");
#ifdef _WIN32
    require(first.endpoint().wstring() == L"\\\\.\\pipe\\domiro-" + fs::path(first.runId()).wstring(), "wrong pipe name");
#else
    require(first.endpoint() == root / (first.runId() + ".sock"), "wrong socket name");
    struct stat info{};
    require(::stat(root.c_str(), &info) == 0 && info.st_uid == ::getuid() && (info.st_mode & 0777) == 0700,
            "registry is not private");
#endif
    const auto firstPath = root / (first.runId() + ".json");
    const auto neighborPath = root / (neighbor.runId() + ".json");
    require(!fs::exists(firstPath), "registration escaped before readiness callback");
    Cleanup replacement{firstPath};
    Cleanup moved{root / (first.runId() + ".test")};
    std::ofstream(firstPath) << "existing";
    bool rejected = false;
    try { first.publish(); } catch (const std::system_error&) { rejected = true; }
    require(rejected && std::ifstream(firstPath).peek() == 'e', "publication replaced a preexisting registration");
    fs::remove(firstPath);
    first.publish();
    neighbor.publish();
    {
        std::ifstream file(firstPath, std::ios::binary);
        const auto json = nlohmann::json::parse(file);
        require(json == nlohmann::json{{"runId", first.runId()}, {"projectId", project}}, "invalid registry JSON");
    }
#ifndef _WIN32
    require(::stat(firstPath.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600, "Run record is not private");
#endif
    fs::rename(firstPath, moved.path);
    std::ofstream(firstPath) << "replacement";
    first.remove();
    require(std::ifstream(firstPath).peek() == 'r' && fs::exists(neighborPath), "teardown removed a different entry");
    neighbor.remove();
    require(!fs::exists(neighborPath), "teardown left its own record");
    fs::path destructorPath;
    {
        RunRegistration scoped("scoped");
        destructorPath = root / (scoped.runId() + ".json");
        scoped.publish();
        require(fs::exists(destructorPath), "publication missing before destruction");
    }
    require(!fs::exists(destructorPath), "destructor left its own record");
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
