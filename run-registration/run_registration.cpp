// SPDX-License-Identifier: MIT
#include "run_registration.hpp"
#include "../runtime-host/vendor/json.hpp"

#include <array>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <userenv.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace domiro {
namespace {
namespace fs = std::filesystem;

#ifdef _WIN32
[[noreturn]] void fail(const char* context) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), context);
}

class Handle {
public:
    explicit Handle(HANDLE value = INVALID_HANDLE_VALUE) noexcept : value_(value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != INVALID_HANDLE_VALUE; }
    HANDLE release() noexcept { return std::exchange(value_, INVALID_HANDLE_VALUE); }
    void reset(HANDLE value = INVALID_HANDLE_VALUE) noexcept {
        if (*this) CloseHandle(value_);
        value_ = value;
    }
private:
    HANDLE value_;
};

fs::path authenticatedProfile() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) fail("open current user token");
    Handle token(raw);
    std::wstring profile(32768, L'\0');
    DWORD size = static_cast<DWORD>(profile.size());
    if (!GetUserProfileDirectoryW(token.get(), profile.data(), &size)) fail("locate current user profile");
    profile.resize(size - 1); // API includes NUL.
    if (!fs::path(profile).is_absolute()) throw std::runtime_error("current user profile is not absolute");
    Handle directory(CreateFileW(profile.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!directory) fail("open current user profile");
    std::wstring canonical(32768, L'\0');
    size = GetFinalPathNameByHandleW(directory.get(), canonical.data(), static_cast<DWORD>(canonical.size()),
                                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!size) fail("resolve current user profile");
    if (size >= canonical.size()) throw std::runtime_error("current user profile path is too long");
    canonical.resize(size);
    return fs::path(std::move(canonical));
}

void fillRandom(std::array<unsigned char, 16>& bytes) {
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("generate Run UUID using Windows system RNG");
}

bool sameIdentity(const BY_HANDLE_FILE_INFORMATION& a, const BY_HANDLE_FILE_INFORMATION& b) noexcept {
    return a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
           a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow;
}
#else
[[noreturn]] void fail(const char* context) {
    throw std::system_error(errno, std::generic_category(), context);
}

class Handle {
public:
    explicit Handle(int value = -1) noexcept : value_(value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    int get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ >= 0; }
    int release() noexcept { return std::exchange(value_, -1); }
    void reset(int value = -1) noexcept {
        if (*this) ::close(value_);
        value_ = value;
    }
private:
    int value_;
};

void fillRandom(std::array<unsigned char, 16>& bytes) {
    std::size_t length = 0;
    while (length < bytes.size()) {
        const auto n = ::getrandom(bytes.data() + length, bytes.size() - length, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail("generate Run UUID using Linux system RNG");
        if (!n) throw std::runtime_error("empty response from Linux system RNG");
        length += static_cast<std::size_t>(n);
    }
}
#endif

std::string uuid() {
    std::array<unsigned char, 16> bytes{};
    fillRandom(bytes);
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    static constexpr char hex[] = "0123456789abcdef";
    std::string text;
    text.reserve(36);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) text.push_back('-');
        text.push_back(hex[bytes[i] >> 4]);
        text.push_back(hex[bytes[i] & 0xf]);
    }
    return text;
}
} // namespace

struct RunRegistration::State {
    explicit State(std::string project);
    void publish();
    void remove() noexcept;

    std::string runId = uuid();
    fs::path endpoint;
    fs::path record;
    std::string json;
    Handle directory;
    Handle identity; // Retain the published inode/file ID until teardown.
    bool published = false;
};

RunRegistration::State::State(std::string project) {
    if (project.empty() || project.size() > 256) throw std::invalid_argument("invalid Run projectId");
    json = nlohmann::json{{"runId", runId}, {"projectId", std::move(project)}}.dump();
#ifdef _WIN32
    const auto root = authenticatedProfile() / L".domiro-runs";
    // The authenticated profile supplies the inherited account ACL; never use USERPROFILE.
    if (!CreateDirectoryW(root.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        fail("create current user's Run registry");
    directory.reset(CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!directory) fail("open current user's Run registry");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(directory.get(), &info)) fail("inspect Run registry");
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("unsafe Run registry; expected a non-reparse profile directory");
    endpoint = fs::path(L"\\\\.\\pipe\\domiro-") += fs::path(runId);
    record = root / (runId + ".json");
#else
    const auto uid = ::getuid();
    if (::geteuid() != uid) throw std::runtime_error("Run registry cannot run with a different effective UID");
    Handle parent(::open("/tmp", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!parent) fail("open /tmp for user Run registry");
    struct stat info{};
    if (::fstat(parent.get(), &info) < 0) fail("inspect /tmp for user Run registry");
    if (info.st_uid != 0 || ((info.st_mode & 0022) && !(info.st_mode & S_ISVTX)))
        throw std::runtime_error("unsafe /tmp for user Run registry");
    const auto leaf = "domiro-run-" + std::to_string(uid);
    if (::mkdirat(parent.get(), leaf.c_str(), 0700) < 0 && errno != EEXIST) fail("create current user's Run registry");
    directory.reset(::openat(parent.get(), leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!directory) fail("open current user's Run registry");
    if (::fstat(directory.get(), &info) < 0) fail("inspect Run registry");
    if (info.st_uid != uid || (info.st_mode & 0777) != 0700)
        throw std::runtime_error("unsafe Run registry; expected a private 0700 directory owned by the current uid");
    endpoint = fs::path("/tmp") / leaf / (runId + ".sock");
    if (endpoint.native().size() >= sizeof(sockaddr_un::sun_path)) throw std::runtime_error("Run socket path is too long");
    record = runId + ".json"; // Use only the pinned private directory FD for record operations.
#endif
}

void RunRegistration::State::publish() {
    if (published) throw std::logic_error("Run registration may only be published once");
    const auto temporaryName = uuid() + ".tmp";
#ifdef _WIN32
    const auto temporary = record.parent_path() / temporaryName;
    Handle output(CreateFileW(temporary.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!output) fail("create private Run record");
    try {
        auto length = static_cast<DWORD>(json.size());
        DWORD written = 0;
        if (!WriteFile(output.get(), json.data(), length, &written, nullptr)) fail("write private Run record");
        if (written != length) throw std::runtime_error("short write of private Run record");
        if (!MoveFileExW(temporary.c_str(), record.c_str(), MOVEFILE_WRITE_THROUGH)) fail("publish Run record without replacing existing ID");
    } catch (...) {
        output.reset();
        DeleteFileW(temporary.c_str());
        throw;
    }
#else
    Handle output(::openat(directory.get(), temporaryName.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output) fail("create private Run record");
    try {
        if (::fchmod(output.get(), 0600) < 0) fail("restrict private Run record");
        std::size_t length = 0;
        while (length < json.size()) {
            const auto n = ::write(output.get(), json.data() + length, json.size() - length);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) fail("write private Run record");
            if (!n) throw std::runtime_error("short write of private Run record");
            length += static_cast<std::size_t>(n);
        }
        // linkat publishes the completed inode atomically and cannot clobber an existing identity.
        if (::linkat(directory.get(), temporaryName.c_str(), directory.get(), record.c_str(), 0) < 0)
            fail("publish Run record without replacing existing ID");
    } catch (...) {
        ::unlinkat(directory.get(), temporaryName.c_str(), 0);
        throw;
    }
    ::unlinkat(directory.get(), temporaryName.c_str(), 0);
#endif
    identity.reset(output.release());
    published = true;
}

void RunRegistration::State::remove() noexcept {
    if (!identity) return;
#ifdef _WIN32
    Handle candidate(CreateFileW(record.c_str(), DELETE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION own{}, found{};
    if (candidate && GetFileInformationByHandle(identity.get(), &own) && GetFileInformationByHandle(candidate.get(), &found) &&
        !(found.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) && sameIdentity(own, found)) {
        FILE_DISPOSITION_INFO remove{TRUE};
        SetFileInformationByHandle(candidate.get(), FileDispositionInfo, &remove, sizeof(remove));
    }
#else
    struct stat own{}, found{};
    if (::fstat(identity.get(), &own) == 0 &&
        ::fstatat(directory.get(), record.c_str(), &found, AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISREG(found.st_mode) && own.st_dev == found.st_dev && own.st_ino == found.st_ino)
        ::unlinkat(directory.get(), record.c_str(), 0);
#endif
    identity.reset();
}

RunRegistration::RunRegistration(std::string projectId) : state_(std::make_unique<State>(std::move(projectId))) {}
RunRegistration::~RunRegistration() { remove(); }
const std::string& RunRegistration::runId() const noexcept { return state_->runId; }
const fs::path& RunRegistration::endpoint() const noexcept { return state_->endpoint; }
void RunRegistration::publish() { state_->publish(); }
void RunRegistration::remove() noexcept { state_->remove(); }

} // namespace domiro
