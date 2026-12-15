// SPDX-License-Identifier: MIT
#pragma once
#include "../js-host/behavior_component.h"
#include <array>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <userenv.h>
#else
#include <cerrno>
#include <csignal>
#include <dlfcn.h>
#include <fcntl.h>
#include <pwd.h>
#include <spawn.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace domiro::bytecode_detail {
namespace fs = std::filesystem;
inline void require(bool ok) { if (!ok) throw std::runtime_error("local behavior cache unavailable"); }

#ifdef _WIN32
inline constexpr auto compilerName = L"domiro-behavior.exe";
struct File {
    HANDLE value;
    explicit File(HANDLE handle) : value(handle) { require(handle != INVALID_HANDLE_VALUE && handle != nullptr); }
    ~File() { CloseHandle(value); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};
inline fs::path executableDirectory() {
    std::wstring path(32768, L'\0');
    const auto count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    require(count && count < path.size()); path.resize(count);
    return fs::canonical(fs::path(path)).parent_path();
}
inline fs::path userProfile() {
    HANDLE h{};
    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &h)); const File token(h);
    std::wstring path(32768, L'\0'); DWORD count = static_cast<DWORD>(path.size());
    require(GetUserProfileDirectoryW(token.value, path.data(), &count) && count > 1);
    path.resize(count - 1);
    return fs::canonical(fs::path(path));
}
inline void privateDirectory(const fs::path& path, bool create) {
    if (create && !CreateDirectoryW(path.c_str(), nullptr)) require(GetLastError() == ERROR_ALREADY_EXISTS);
    const auto a = GetFileAttributesW(path.c_str());
    // Inherit the authenticated Windows profile ACL, never follow a reparse point.
    require(a != INVALID_FILE_ATTRIBUTES && (a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY);
}
inline std::string randomBytes() {
    std::string key(32, '\0');
    require(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(key.data()), 32, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0);
    return key;
}
inline std::string readFile(const fs::path& path, std::size_t limit, bool) {
    const File fd(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    require(GetFileInformationByHandle(fd.value, &info) && GetFileType(fd.value) == FILE_TYPE_DISK &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
            !info.nFileSizeHigh && info.nFileSizeLow <= limit);
    std::string out(info.nFileSizeLow, '\0'); DWORD count = 0;
    require(ReadFile(fd.value, out.data(), info.nFileSizeLow, &count, nullptr) && count == info.nFileSizeLow);
    return out;
}
inline void writeNew(const fs::path& path, std::string_view bytes) {
    const File fd(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD count = 0;
    require(WriteFile(fd.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) && count == bytes.size());
}
inline bool publish(const fs::path& from, const fs::path& to, bool replace) {
    return MoveFileExW(from.c_str(), to.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0) != 0;
}
inline void compile(const fs::path& tool, const fs::path& root, const fs::path& in, const fs::path& out) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const File input(CreateFileW(in.c_str(), GENERIC_READ, FILE_SHARE_READ, &inherit, OPEN_EXISTING, 0, nullptr));
    const File output(CreateFileW(out.c_str(), GENERIC_WRITE, 0, &inherit, CREATE_NEW, 0, nullptr));
    const File error(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr));
    std::array<HANDLE, 3> pipes{input.value, output.value, error.value};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    require(InitializeProcThreadAttributeList(attrs, 1, 0, &size));
    struct Free { LPPROC_THREAD_ATTRIBUTE_LIST value; ~Free() { DeleteProcThreadAttributeList(value); } } free{attrs};
    require(UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pipes.data(), sizeof(pipes), nullptr, nullptr));
    STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof(si); si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = input.value; si.StartupInfo.hStdOutput = output.value; si.StartupInfo.hStdError = error.value;
    si.lpAttributeList = attrs;
    PROCESS_INFORMATION pi{};
    wchar_t argv[] = L"domiro-behavior --compile-v1";
    wchar_t env[2]{};
    require(CreateProcessW(tool.c_str(), argv, nullptr, nullptr, TRUE,
             EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env, root.c_str(), &si.StartupInfo, &pi));
    const File process(pi.hProcess), thread(pi.hThread);
    if (WaitForSingleObject(process.value, 5000) != WAIT_OBJECT_0) {
        TerminateProcess(process.value, 1); WaitForSingleObject(process.value, 1000); require(false);
    }
    DWORD status{}; require(GetExitCodeProcess(process.value, &status) && status == 0);
}
#else
inline constexpr auto compilerName = "domiro-behavior";
struct File {
    int value;
    explicit File(int fd) : value(fd) { require(fd >= 0); }
    ~File() { ::close(value); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};
inline fs::path executableDirectory() { return fs::canonical("/proc/self/exe").parent_path(); }
inline fs::path userProfile() {
    passwd entry{}, *found = nullptr; std::array<char, 65536> buffer;
    require(::getpwuid_r(::geteuid(), &entry, buffer.data(), buffer.size(), &found) == 0 && found && entry.pw_dir);
    return fs::canonical(fs::path(entry.pw_dir));
}
inline void privateDirectory(const fs::path& path, bool create) {
    if (create && ::mkdir(path.c_str(), 0700) < 0) require(errno == EEXIST);
    struct stat info{};
    require(::lstat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == ::geteuid() && !(info.st_mode & 0077));
}
inline std::string randomBytes() {
    std::string key(32, '\0');
    for (std::size_t pos = 0; pos < key.size();) {
        const auto n = ::getrandom(key.data() + pos, key.size() - pos, 0);
        if (n < 0 && errno == EINTR) continue;
        require(n > 0); pos += static_cast<std::size_t>(n);
    }
    return key;
}
inline std::string readFile(const fs::path& path, std::size_t limit, bool privateFile) {
    const File fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat info{};
    require(::fstat(fd.value, &info) == 0 && S_ISREG(info.st_mode) && info.st_size >= 0 &&
            static_cast<std::uintmax_t>(info.st_size) <= limit &&
            (!privateFile || (info.st_uid == ::geteuid() && !(info.st_mode & 0077))));
    std::string out(info.st_size, '\0');
    for (std::size_t cursor = 0; cursor < out.size();) {
        const auto n = ::read(fd.value, out.data() + cursor, out.size() - cursor);
        if (n < 0 && errno == EINTR) continue;
        require(n > 0); cursor += static_cast<std::size_t>(n);
    }
    char extra; ssize_t n; do { n = ::read(fd.value, &extra, 1); } while (n < 0 && errno == EINTR);
    require(n == 0);
    return out;
}
inline void writeNew(const fs::path& path, std::string_view bytes) {
    const File fd(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    while (!bytes.empty()) {
        const auto n = ::write(fd.value, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) continue;
        require(n > 0); bytes.remove_prefix(static_cast<std::size_t>(n));
    }
}
inline bool publish(const fs::path& from, const fs::path& to, bool replace) {
    return replace ? ::rename(from.c_str(), to.c_str()) == 0 : ::link(from.c_str(), to.c_str()) == 0;
}
inline void compile(const fs::path& tool, const fs::path&, const fs::path& in, const fs::path& out) {
    posix_spawn_file_actions_t actions;
    require(posix_spawn_file_actions_init(&actions) == 0);
    struct Free { posix_spawn_file_actions_t* value; ~Free() { posix_spawn_file_actions_destroy(value); } } free{&actions};
    require(posix_spawn_file_actions_addopen(&actions, 0, in.c_str(), O_RDONLY | O_NOFOLLOW, 0) == 0 &&
            posix_spawn_file_actions_addopen(&actions, 1, out.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600) == 0 &&
            posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0) == 0);
    char name[] = "domiro-behavior", mode[] = "--compile-v1";
    char* argv[]{name, mode, nullptr}; char* env[]{nullptr};
    pid_t pid{}; require(posix_spawn(&pid, tool.c_str(), &actions, nullptr, argv, env) == 0);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    int status{};
    while (std::chrono::steady_clock::now() < end) {
        const auto result = ::waitpid(pid, &status, WNOHANG);
        if (result == pid) { require(WIFEXITED(status) && WEXITSTATUS(status) == 0); return; }
        if (result < 0 && errno != EINTR) require(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ::kill(pid, SIGKILL);
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    require(false);
}
#endif
} // namespace domiro::bytecode_detail
