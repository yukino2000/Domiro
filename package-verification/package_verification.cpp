// SPDX-License-Identifier: MIT
#include "package_verification.hpp"
#include "event_grants.hpp"
#include "behavior_digest.hpp"
#include "native_image.hpp"
#include "json.hpp"
#include "../js-host/framework_event_types.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <aclapi.h>
#include <userenv.h>
#include <bcrypt.h>
#else
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#ifdef DOMIRO_OPENSSL_SHA256
#include <openssl/evp.h>
#endif
#endif

namespace domiro::package_verification {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr std::size_t manifestLimit = 256 * 1024, sourceLimit = 2 * 1024 * 1024;
constexpr std::size_t componentLimit = 32 * 1024 * 1024, webComponentLimit = 512 * 1024 * 1024;
constexpr std::size_t nativeFrameMaxModules = 16;
constexpr auto sourceName = "behavior.source.json";
constexpr std::size_t webFileLimit = 16 * 1024 * 1024, webTotalLimit = 64 * 1024 * 1024, webFileCount = 256;
#ifdef _WIN32
// Stock Windows x64 CEF redistributables, the sandbox bootstrap and client DLL.
constexpr std::array<std::string_view, 16> webEngineFiles = {
    "chrome_100_percent.pak", "chrome_200_percent.pak", "chrome_elf.dll", "d3dcompiler_47.dll",
    "domiro_surface.dll", "domiro_surface.exe", "dxcompiler.dll", "icudtl.dat", "libcef.dll",
    "locales/en-US.pak", "locales/zh-CN.pak", "resources.pak", "v8_context_snapshot.bin",
    "vk_swiftshader.dll", "vk_swiftshader_icd.json", "vulkan-1.dll",
};
constexpr std::uint64_t webEngineBytesLimit = 512ull * 1024 * 1024;
#else
constexpr std::array<std::string_view, 12> webEngineFiles = {
    "chrome_100_percent.pak", "chrome_200_percent.pak", "domiro_surface", "icudtl.dat",
    "libcef.so", "libvk_swiftshader.so", "libvulkan.so.1", "locales/en-US.pak",
    "locales/zh-CN.pak", "resources.pak", "v8_context_snapshot.bin", "vk_swiftshader_icd.json",
};
constexpr std::uint64_t webEngineBytesLimit = 2ull * 1024 * 1024 * 1024;
#endif
struct FilePin {
    std::uint64_t size;
    std::string sha256;
};
using WebEnginePins = std::map<std::string, FilePin, std::less<>>;
#ifdef _WIN32
constexpr auto componentName = "domiro-behavior-runtime.dll";
#else
constexpr auto componentName = "libdomiro-behavior-runtime.so";
#endif

std::string nativeFrameLibraryName(std::size_t index) {
#ifdef _WIN32
    constexpr auto extension = ".dll";
#else
    constexpr auto extension = ".so";
#endif
    return "native-frame-" + std::to_string(index) + extension;
}

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::string digest(std::string_view bytes) {
    return behavior::sha256(bytes.data(), bytes.size());
}

bool hexDigest(const Json& value) {
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
    });
}

Json decode(std::string_view bytes) {
    // A parser callback bounds nesting before any recursive tree construction or destruction.
    std::vector<std::set<std::string>> keys;
    return Json::parse(bytes.begin(), bytes.end(), [&](int depth, Json::parse_event_t event, Json& value) {
        check(depth <= 32, "release JSON nesting exceeds limit");
        switch (event) {
        case Json::parse_event_t::object_start: keys.emplace_back(); break;
        case Json::parse_event_t::object_end: keys.pop_back(); break;
        case Json::parse_event_t::key:
            check(keys.back().insert(value.get_ref<const std::string&>()).second, "duplicate release JSON member");
            break;
        default: break;
        }
        return true;
    });
}

struct Identity {
    std::uint64_t dev, ino, birthtime;
    bool operator==(const Identity& other) const {
        return dev == other.dev && ino == other.ino && birthtime == other.birthtime;
    }
};

#ifdef _WIN32
struct Handle {
    HANDLE value;
    explicit Handle(HANDLE handle) : value(handle) { check(value != INVALID_HANDLE_VALUE, "cannot open release trust input"); }
    ~Handle() { CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

BY_HANDLE_FILE_INFORMATION information(HANDLE handle, bool directory, bool rejectReparse) {
    BY_HANDLE_FILE_INFORMATION info{};
    check(GetFileType(handle) == FILE_TYPE_DISK && GetFileInformationByHandle(handle, &info), "invalid release trust file handle");
    const auto attrs = info.dwFileAttributes;
    check(bool(attrs & FILE_ATTRIBUTE_DIRECTORY) == directory && (!rejectReparse || !(attrs & FILE_ATTRIBUTE_REPARSE_POINT)),
          "release trust forbids symlinks/reparse points and special files");
    return info;
}

std::uint64_t wide(DWORD high, DWORD low) { return (std::uint64_t(high) << 32) | low; }

std::wstring finalPath(HANDLE handle, const char* error) {
    std::wstring result(32768, L'\0');
    const auto count = GetFinalPathNameByHandleW(handle, result.data(), static_cast<DWORD>(result.size()), 0);
    check(count > 0 && count < result.size(), error);
    result.resize(count);
    return result;
}

struct Module {
    HMODULE value = nullptr;
    Module() = default;
    ~Module() { if (value) FreeLibrary(value); }
    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;
};

Identity windowsIdentity(const BY_HANDLE_FILE_INFORMATION& info) {
    const auto ino = wide(info.nFileIndexHigh, info.nFileIndexLow);
    const auto birth = wide(info.ftCreationTime.dwHighDateTime, info.ftCreationTime.dwLowDateTime);
    constexpr auto epoch = UINT64_C(116444736000000000);
    check(ino && birth > epoch && birth - epoch <= UINT64_MAX / 100, "release directory identity unavailable");
    return {info.dwVolumeSerialNumber, ino, (birth - epoch) * 100};
}

Identity identity(const fs::path& directory) {
    const Handle handle(CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    return windowsIdentity(information(handle.value, true, true));
}

fs::path profile() {
    HANDLE raw = nullptr;
    check(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw), "cannot open current user token");
    const Handle token(raw);
    std::wstring value(32768, L'\0');
    DWORD size = static_cast<DWORD>(value.size());
    check(GetUserProfileDirectoryW(token.value, value.data(), &size) && size > 1, "cannot resolve current Windows user profile");
    value.resize(size - 1);
    return fs::canonical(fs::path(value));
}

std::string file(const fs::path& path, std::size_t limit, Identity* id = nullptr) {
    const Handle handle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    const auto info = information(handle.value, false, true);
    if (id) *id = windowsIdentity(info);
    const auto size = wide(info.nFileSizeHigh, info.nFileSizeLow);
    check(size <= limit, "release file exceeds size limit");
    std::string bytes(static_cast<std::size_t>(size), '\0');
    DWORD read = 0;
    check(ReadFile(handle.value, bytes.data(), static_cast<DWORD>(size), &read, nullptr) && read == size, "release file changed while reading");
    return bytes;
}

#else
struct Handle {
    int value;
    explicit Handle(int handle) : value(handle) { check(value >= 0, "cannot open release trust input"); }
    ~Handle() { ::close(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

Identity identity(const fs::path& directory) {
    const Handle fd(::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct statx data{};
    check(::statx(fd.value, "", AT_EMPTY_PATH, STATX_INO | STATX_BTIME, &data) == 0 &&
          (data.stx_mask & (STATX_INO | STATX_BTIME)) == (STATX_INO | STATX_BTIME) && data.stx_ino && data.stx_btime.tv_sec > 0,
          "release directory filesystem lacks stable birth-time identity");
    return {makedev(data.stx_dev_major, data.stx_dev_minor), data.stx_ino,
            std::uint64_t(data.stx_btime.tv_sec) * 1000000000 + data.stx_btime.tv_nsec};
}

fs::path profile() {
    struct passwd entry{}, *found = nullptr;
    std::vector<char> buffer(65536);
    check(getpwuid_r(geteuid(), &entry, buffer.data(), buffer.size(), &found) == 0 && found && entry.pw_dir &&
          fs::path(entry.pw_dir).is_absolute(), "cannot resolve current Unix user profile");
    return fs::canonical(fs::path(entry.pw_dir));
}

std::string file(const fs::path& path, std::size_t limit, Identity* id = nullptr) {
    const Handle fd(::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    struct stat opened{};
    check(::fstat(fd.value, &opened) == 0 && S_ISREG(opened.st_mode), "invalid release file");
    if (id) *id = {static_cast<uint64_t>(opened.st_dev), static_cast<uint64_t>(opened.st_ino), 0};
    check(opened.st_size >= 0 && std::uintmax_t(opened.st_size) <= limit, "release file exceeds size limit");
    std::string bytes(static_cast<std::size_t>(opened.st_size), '\0');
    std::size_t read = 0;
    while (read < bytes.size()) {
        const auto n = ::read(fd.value, bytes.data() + read, bytes.size() - read);
        if (n < 0 && errno == EINTR) continue;
        check(n > 0, "release file changed while reading");
        read += static_cast<std::size_t>(n);
    }
    char extra;
    check(::read(fd.value, &extra, 1) == 0, "release file changed while reading");
    return bytes;
}
#endif

// Check the supplied manifest snapshot and package directory identity across
// verification of resources. These readers never map executable code.
struct ReleaseSnapshot {
    const fs::path parent, root;
    const Identity directory;
    Identity manifest{};

    ReleaseSnapshot(const fs::path& path, std::string_view bytes)
        : parent(fs::absolute(path).parent_path()), root(fs::canonical(parent)), directory(identity(root)) {
        check(file(root / "app.manifest.json", manifestLimit, &manifest) == bytes,
              "release manifest changed before validation");
    }

    void finish(std::string_view bytes) const {
        Identity after{};
        check(file(root / "app.manifest.json", manifestLimit, &after) == bytes && after == manifest,
              "release manifest changed during validation");
        check(fs::canonical(parent) == root && identity(root) == directory,
              "release directory changed during validation");
    }
};

bool same(const Json& object, const char* field, const std::string& expected) {
    const auto value = object.find(field);
    return value != object.end() && *value == expected;
}

const std::string& text(const Json& value, std::size_t max) {
    const auto& result = value.get_ref<const std::string&>();
    check(!result.empty() && result.size() <= max && result.find('\0') == std::string::npos,
          "invalid bounded text in release behavior input");
    return result;
}

#ifdef DOMIRO_OPENSSL_SHA256
class RuntimeHash {
    using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Context context{EVP_MD_CTX_new(), EVP_MD_CTX_free};
public:
    RuntimeHash() {
        check(context && EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) == 1, "cannot initialize SHA-256");
    }
    void update(const void* data, std::size_t size) {
        check(EVP_DigestUpdate(context.get(), data, size) == 1, "cannot hash runtime file");
    }
    std::string finish() {
        std::array<unsigned char, 32> bytes;
        unsigned int size = 0;
        check(EVP_DigestFinal_ex(context.get(), bytes.data(), &size) == 1 && size == bytes.size(),
              "cannot finalize runtime digest");
        return behavior::hexBytes(bytes.data(), bytes.size());
    }
};
#else
using RuntimeHash = behavior::Sha256;
#endif

#ifndef _WIN32
void validateWebImage(std::string_view name, std::string_view prefix, std::uint64_t size) {
    if (name == "vk_swiftshader_icd.json") {
        check(prefix.size() == size, "oversized SwiftShader ICD");
        const auto config = decode(prefix);
        check(same(config.at("ICD"), "library_path", "./libvk_swiftshader.so"),
              "SwiftShader ICD must reference the pinned sibling");
        return;
    }
    const bool helper = name == "domiro_surface";
    if (!helper && name.find(".so") == name.npos) return;
    Elf64_Ehdr header{};
    check(prefix.size() >= sizeof(header), "truncated web engine ELF image");
    std::memcpy(&header, prefix.data(), sizeof(header));
    check(!std::memcmp(header.e_ident, ELFMAG, SELFMAG) && header.e_ident[EI_CLASS] == ELFCLASS64 &&
          header.e_ident[EI_DATA] == ELFDATA2LSB && header.e_ident[EI_VERSION] == EV_CURRENT &&
          header.e_machine == EM_X86_64 && header.e_version == EV_CURRENT &&
          (header.e_type == ET_DYN || (helper && header.e_type == ET_EXEC)) &&
          (!helper || header.e_entry != 0) && header.e_ehsize == sizeof(header) &&
          header.e_phentsize == sizeof(Elf64_Phdr) && header.e_phnum && header.e_phoff <= size &&
          header.e_phnum * sizeof(Elf64_Phdr) <= size - header.e_phoff, "invalid x64 web engine ELF image");
}
#endif

// Hash the exact bytes copied; a Linux descriptor pins identity but cannot
// prevent another writer from changing the inode after static validation.
std::size_t verifyRuntimeFile(const Handle& input, std::uint64_t limit, const std::string& sha256,
                              int copy, std::string_view webName = {}) {
    RuntimeHash hash;
    std::array<char, 64 * 1024> buffer;
    std::size_t total = 0;
#ifdef _WIN32
    (void)copy;
    (void)webName;
    const auto info = information(input.value, false, true);
    const auto size = wide(info.nFileSizeHigh, info.nFileSizeLow);
#else
    struct stat info{};
    check(::fstat(input.value, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0,
          "invalid runtime file");
    const auto size = std::uintmax_t(info.st_size);
    if (!webName.empty()) {
        check(!(info.st_mode & (S_ISUID | S_ISGID | S_ISVTX)), "special mode bits on web engine file");
        if (webName == "domiro_surface")
            check(info.st_mode & S_IXUSR, "web surface helper must be executable");
        if (webName != componentName) check(size == limit, "web engine file size mismatch");
    }
    std::array<char, 4096> prefix;
#endif
    check(size > 0 && size <= limit, "behavior component exceeds size limit or is empty");
    for (;;) {
#ifdef _WIN32
        DWORD got = 0;
        check(ReadFile(input.value, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr),
              "cannot read behavior component");
#else
        const auto got = ::pread(input.value, buffer.data(), buffer.size(), static_cast<off_t>(total));
        if (got < 0 && errno == EINTR) continue;
        check(got >= 0, "cannot read runtime file");
#endif
        if (!got) break;
        const auto n = static_cast<std::size_t>(got);
        check(n <= size - total, "runtime file changed while reading");
        hash.update(buffer.data(), n);
#ifndef _WIN32
        if (!webName.empty() && total < prefix.size())
            std::memcpy(prefix.data() + total, buffer.data(), std::min(n, prefix.size() - total));
        if (copy >= 0) {
            for (std::size_t sent = 0; sent != n;) {
                const auto ret = ::write(copy, buffer.data() + sent, n - sent);
                if (ret < 0 && errno == EINTR) continue;
                check(ret > 0, "cannot pin runtime file");
                sent += static_cast<std::size_t>(ret);
            }
        }
#endif
        total += n;
    }
    check(total == size && hash.finish() == sha256, webName.empty() || webName == componentName
          ? "release behavior runtime component digest mismatch" : "web engine file digest mismatch");
#ifndef _WIN32
    if (!webName.empty()) validateWebImage(webName, {prefix.data(), std::min(total, prefix.size())}, size);
#endif
    return total;
}

std::size_t verifyComponent(const BehaviorComponent& component, const Handle& input, int copy = -1) {
    return verifyRuntimeFile(input, component.maxBytes, component.sha256, copy,
                             component.maxBytes == webComponentLimit ? componentName : "");
}

Handle openComponent(const BehaviorComponent& component) {
    check(component.path.is_absolute() && component.path.filename() == componentName, "invalid behavior component path");
#ifdef _WIN32
    return Handle(CreateFileW(component.path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
#else
    return Handle(::open(component.path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
#endif
}

fs::path executableDirectory() {
#ifdef _WIN32
    std::wstring value(32768, L'\0');
    const auto count = GetModuleFileNameW(nullptr, value.data(), static_cast<DWORD>(value.size()));
    check(count > 0 && count < value.size(), "cannot resolve executable directory");
    value.resize(count);
    return fs::canonical(fs::path(value)).parent_path();
#else
    return fs::canonical("/proc/self/exe").parent_path();
#endif
}

std::string foldAscii(std::string value) {
    for (auto& c : value) if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
    return value;
}

// Never use a catalogue from the package tree, nor substitute an installed
// image. Source URLs from a distribution catalogue are not used here.
void checkComponentCatalogue(const BehaviorComponent& component, bool web, std::size_t size,
                             EngineCatalogue policy = EngineCatalogue::ifInstalled,
                             const WebEnginePins* pins = nullptr) {
    const auto installed = executableDirectory();
    for (auto directory = installed;; directory = directory.parent_path()) {
        if (fs::equivalent(directory, component.path.parent_path())) {
            check(policy != EngineCatalogue::required, "managed web launch requires a catalogue outside the package");
            return;
        }
        if (directory == directory.root_path()) break;
    }
    const auto path = installed / "engines.json";
    if (fs::symlink_status(path).type() == fs::file_type::not_found) {
        check(policy != EngineCatalogue::required, "managed web launch requires the installed engine catalogue");
        return;
    }
    const auto doc = decode(file(path, 1024 * 1024));
#ifdef _WIN32
    constexpr auto platform = "win32-x64";
#else
    constexpr auto platform = "linux-x64";
#endif
    check(doc.is_object() && doc.size() == 2 && doc.at("version").is_number_integer() && doc.at("version") == 1 &&
          doc.at("platforms").is_object(), "invalid installed engine catalogue");
    const auto& engine = doc.at("platforms").at(platform).at(web ? "web" : "js");
    const auto& files = engine.at("files");
    check(engine.is_object() && engine.size() == 1 && files.is_array() && files.size() <= 256,
          "invalid installed engine catalogue inventory");
    std::size_t matched = 0;
    std::set<std::string> seen;
    for (const auto& row : files) {
        check(row.is_object() && row.size() == 4 && row.at("url").is_string() &&
              row.at("size").is_number_unsigned() && row.at("size").get<std::uint64_t>() > 0 &&
              hexDigest(row.at("sha256")), "invalid installed engine catalogue file");
        const auto& name = text(row.at("path"), 240);
        check(seen.insert(foldAscii(name)).second, "duplicate installed engine catalogue path");
        if (name == componentName) {
            check(row.at("size") == size && row.at("sha256") == component.sha256,
                  "packed behavior component does not match the installed engine catalogue");
            ++matched;
        } else if (pins) {
            const auto pinned = pins->find(name);
            if (pinned == pins->end()) {
#ifndef _WIN32
                constexpr std::string_view prefix = "licenses/domiro-behavior/";
                check(name == "domiro-behavior" ||
                      (name.compare(0, prefix.size(), prefix) == 0 && name.size() > prefix.size() &&
                       name.find_first_of("/\\", prefix.size()) == name.npos),
                      "undeclared Linux web engine catalogue file");
#endif
                continue;
            }
            check(row.at("size") == pinned->second.size && row.at("sha256") == pinned->second.sha256,
                  "packed web engine file does not match the installed engine catalogue");
            ++matched;
        }
    }
    check(matched == 1 + (pins ? pins->size() : 0), "installed engine catalogue must pin the packed engine inventory");
}

const Json* behaviorDescriptor(const Json& document) {
    const auto found = document.find("behavior");
    if (found == document.end()) return nullptr;
    check(same(document, "format", "domiro.app/1") && found->is_object() && found->size() == 4 &&
          same(*found, "format", "domiro.app.behavior/1") && same(*found, "source", sourceName) &&
          hexDigest(found->at("sha256")) && hexDigest(found->at("componentSha256")), "invalid release behavior descriptor");
    return &*found;
}

const Json* webComponentDigest(const Json& document, const Json* behavior) {
    const auto found = document.find("webComponentSha256");
    const bool web = document.contains("webSurfaces");
    check(web == (found != document.end()) && web == document.contains("webEngineFiles"),
          "webSurfaces, webComponentSha256 and webEngineFiles must be declared together");
    if (!web) return nullptr;
    check(hexDigest(*found) && (!behavior || *found == behavior->at("componentSha256")),
          "invalid or conflicting web behavior component digest");
    return &*found;
}

BehaviorComponent verifiedComponent(const ReleaseSnapshot& package, const Json& sha, bool web,
                                    EngineCatalogue policy = EngineCatalogue::ifInstalled,
                                    const WebEnginePins* pins = nullptr) {
    BehaviorComponent component{package.root / componentName, sha.get<std::string>(), web ? webComponentLimit : componentLimit};
    const auto input = openComponent(component);
    const auto size = verifyComponent(component, input);
    checkComponentCatalogue(component, web, size, policy, pins);
    return component;
}

void validateLocalDamage(const Json& damage) {
    check(damage.is_object() && damage.size() == 2 && damage.contains("shaderGlobal") && damage.contains("equals"),
          "web localDamage requires exactly shaderGlobal and equals");
    const auto& name = text(damage.at("shaderGlobal"), 96);
    check(!(name.front() >= '0' && name.front() <= '9') &&
          name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == name.npos,
          "invalid web localDamage shaderGlobal name");
    const auto& equals = damage.at("equals");
    check(equals.is_array() && equals.size() == 4, "web localDamage equals requires a vec4");
    for (const auto& lane : equals) {
        check(lane.is_number(), "web localDamage equals requires numeric components");
        const auto value = lane.get<double>();
        check(std::abs(value) <= std::numeric_limits<float>::max() && (value == 0 || static_cast<float>(value) != 0),
              "web localDamage equals requires finite float32 values without underflow to zero");
    }
}

// Validate the wire descriptors before either host input routing or asset loading.
std::set<std::string_view> validateWebTargets(const Json& manifest, const std::set<std::string_view>& postProcess) {
    const auto rows = manifest.find("webSurfaces");
    if (rows == manifest.end()) return {};
    check(rows->is_array() && !rows->empty() && rows->size() <= 8, "invalid web surface inventory");
    std::set<std::string_view> ids, targets, spatial;
    for (const auto& row : *rows) {
        const bool local = row.contains("localDamage");
        const auto network = row.find("network");
        check(row.is_object() && row.size() == 6u + local + (network != row.end()) &&
              row.contains("entry") && row.contains("files") &&
              row.contains("canvasItem") != row.contains("spatial"), "invalid web surface row");
        if (network != row.end())
            check(*network == "browser" || *network == "offline", "web surface network must be browser or offline");
        const auto& id = text(row.at("id"), 96);
        check(behavior::validWebPageId(id) && ids.insert(id).second, "invalid or duplicate web surface ID");
        if (row.contains("spatial")) {
            check(row.at("spatial") == true, "spatial web surface requires spatial:true");
            if (local) validateLocalDamage(row.at("localDamage"));
            spatial.insert(id);
        } else {
            check(!local, "web localDamage requires spatial:true");
            const auto& target = text(row.at("canvasItem"), 96);
            check(behavior::validInputComponentId(target) && targets.insert(target).second,
                  "invalid or duplicate web surface canvas item ID");
            check(!postProcess.count(target), "camera postProcess cannot bind a web surface");
        }
        for (const char* field : {"width", "height"}) {
            const auto& extent = row.at(field);
            check(extent.is_number_integer() && extent >= 1 && extent <= 4096, "invalid web surface extent");
        }
    }
    return spatial;
}

WebEnginePins webEnginePins(const Json& rows) {
    check(rows.is_array() && rows.size() == webEngineFiles.size(), "incomplete web engine inventory");
    WebEnginePins pins;
    std::uint64_t total = 0;
    for (const auto& row : rows) {
        check(row.is_object() && row.size() == 3, "invalid web engine inventory row");
        const auto& name = text(row.at("path"), 64);
        const auto& size = row.at("size");
        const auto& sha = row.at("sha256");
        check(std::find(webEngineFiles.begin(), webEngineFiles.end(), name) != webEngineFiles.end() &&
              size.is_number_unsigned() && hexDigest(sha), "invalid web engine file binding");
        const auto bytes = size.get<std::uint64_t>();
        check(bytes && bytes <= webEngineBytesLimit - total, "web engine is empty or exceeds its byte limit");
        total += bytes;
        check(pins.emplace(name, FilePin{bytes, sha.get<std::string>()}).second, "duplicate web engine file binding");
    }
    return pins;
}

#ifdef _WIN32
Handle pinDirectory(const fs::path& path) {
    return Handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
}

void verifyWebEngineFile(BCRYPT_ALG_HANDLE sha256, const Handle& file, const FilePin& pin) {
    const auto info = information(file.value, false, true);
    check(wide(info.nFileSizeHigh, info.nFileSizeLow) == pin.size, "web engine file size mismatch");
    struct Hash {
        BCRYPT_HASH_HANDLE value{};
        ~Hash() { if (value) BCryptDestroyHash(value); }
    } hash;
    check(BCryptCreateHash(sha256, &hash.value, nullptr, 0, nullptr, 0, 0) == 0, "cannot create web engine SHA-256");
    std::array<UCHAR, 64 * 1024> buffer;
    std::uint64_t read = 0;
    while (read < pin.size) {
        DWORD got = 0;
        check(ReadFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) &&
              got && got <= pin.size - read, "cannot read pinned web engine file");
        check(BCryptHashData(hash.value, buffer.data(), got, 0) == 0, "cannot hash pinned web engine file");
        read += got;
    }
    std::array<UCHAR, 32> hashBytes;
    check(BCryptFinishHash(hash.value, hashBytes.data(), static_cast<ULONG>(hashBytes.size()), 0) == 0 &&
          behavior::hexBytes(hashBytes.data(), hashBytes.size()) == pin.sha256, "web engine file digest mismatch");
}

bool windowsNameEquals(const std::wstring& name, const wchar_t* expected) {
    return CompareStringOrdinal(name.c_str(), -1, expected, -1, TRUE) == CSTR_EQUAL;
}

void checkWebEngineNeighbors(const fs::path& root) {
    // Never give the bootstrap an undeclared app-local DLL or redirect file.
    for (const auto& entry : fs::directory_iterator(root)) {
        const auto leaf = entry.path().filename();
        if (windowsNameEquals(leaf.native(), L"domiro_surface.exe.local") ||
            windowsNameEquals(leaf.native(), L"domiro_surface.exe.manifest"))
            throw std::runtime_error("undeclared web engine bootstrap redirection");
        if (!windowsNameEquals(leaf.extension().native(), L".dll") || leaf == componentName) continue;
        // Native frame modules have their own image and dependency policy.
        bool frameModule = false;
        for (std::size_t i = 0; i < nativeFrameMaxModules && !frameModule; ++i)
            frameModule = leaf == nativeFrameLibraryName(i);
        if (frameModule) continue;
        check(std::any_of(webEngineFiles.begin(), webEngineFiles.end(), [&](std::string_view name) {
            return leaf == fs::u8path(name);
        }), "undeclared app-local web engine DLL");
    }
    std::size_t locales = 0;
    for (const auto& entry : fs::directory_iterator(root / L"locales")) {
        const auto leaf = entry.path().filename();
        check(leaf == L"en-US.pak" || leaf == L"zh-CN.pak", "undeclared web engine locale");
        ++locales;
    }
    check(locales == 2, "missing web engine locale");
}
#endif

bool webPathPart(std::string_view name) {
    constexpr std::string_view first = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
    if (name.empty() || name.size() > 96 || first.find(name.front()) == first.npos || name.back() == '.' ||
        name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != name.npos) return false;
    const auto stem = foldAscii(std::string(name.substr(0, name.find('.'))));
    return stem != "con" && stem != "prn" && stem != "aux" && stem != "nul" &&
           !(stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) &&
             stem[3] >= '0' && stem[3] <= '9');
}

bool webAssetPath(std::string_view path, std::string_view prefix) {
    if (path.size() > 240 || path.substr(0, prefix.size()) != prefix || path.size() <= prefix.size() ||
        path[prefix.size()] != '/') return false;
    path.remove_prefix(prefix.size() + 1);
    for (;;) {
        const auto slash = path.find('/');
        if (!webPathPart(path.substr(0, slash))) return false;
        if (slash == path.npos) return true;
        path.remove_prefix(slash + 1);
    }
}

struct WebAsset {
    std::size_t size;
    std::string sha256;
    bool operator==(const WebAsset& other) const { return size == other.size && sha256 == other.sha256; }
};
using WebInventory = std::map<std::string, WebAsset>;
struct WebInventoryTree {
    WebInventory files;
    std::set<std::string> dirs;
};

WebInventoryTree webInventory(const Json& rows) {
    std::map<std::string, WebInventory> bundles;
    WebInventoryTree tree;
    std::size_t total = 0;
    for (const auto& row : rows) {
        const auto& entry = text(row.at("entry"), 240);
        check(entry.size() >= 6 && entry.compare(0, 4, "web/") == 0 && entry[4] >= '0' && entry[4] <= '7' &&
              webAssetPath(entry, std::string_view(entry).substr(0, 5)) && entry.find('/', 6) == entry.npos,
              "invalid web surface entry path");
        const auto dot = entry.rfind('.');
        const auto ext = dot == entry.npos ? std::string{} : foldAscii(entry.substr(dot));
        check(ext == ".html" || ext == ".htm", "web surface entry must be HTML");
        const auto prefix = entry.substr(0, 5);
        const auto& files = row.at("files");
        check(files.is_array() && !files.empty() && files.size() <= webFileCount, "invalid web bundle asset inventory");
        WebInventory inventory;
        for (const auto& fileRow : files) {
            check(fileRow.is_object() && fileRow.size() == 3, "invalid web bundle asset row");
            const auto& path = text(fileRow.at("path"), 240);
            const auto& size = fileRow.at("size");
            const auto& sha = fileRow.at("sha256");
            check(webAssetPath(path, prefix) && size.is_number_unsigned() && size <= webFileLimit && hexDigest(sha),
                  "invalid web bundle asset binding");
            check(inventory.emplace(path, WebAsset{size.get<std::size_t>(), sha.get<std::string>()}).second,
                  "duplicate web bundle asset path");
        }
        check(inventory.count(entry) == 1, "web surface entry is not declared in its asset inventory");
        const auto previous = bundles.find(prefix);
        if (previous != bundles.end()) {
            check(previous->second == inventory, "shared web entry directory requires identical inventories");
            continue;
        }
        for (const auto& [path, asset] : inventory) {
            check(tree.files.size() < webFileCount && asset.size <= webTotalLimit - total,
                  "web package exceeds asset count or byte limit");
            total += asset.size;
            tree.files.emplace(path, asset);
            for (auto slash = path.find('/', 4); slash != path.npos; slash = path.find('/', slash + 1))
                tree.dirs.insert(path.substr(0, slash));
            check(tree.dirs.size() <= 256, "web package exceeds directory limit");
        }
        bundles.emplace(prefix, std::move(inventory));
    }
    return tree;
}

void collectWebAssets(const fs::path& dir, const std::string& relative, const WebInventoryTree& tree,
                      std::map<std::string, std::string>& output) {
#ifdef _WIN32
    const Handle pinned(CreateFileW(dir.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    (void)information(pinned.value, true, true);
    const auto& scan = dir;
#else
    // A directory descriptor anchors all descendant opens even if renamed.
    const Handle pinned(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    const fs::path scan = "/proc/self/fd/" + std::to_string(pinned.value);
#endif
    const auto before = identity(dir);
    std::set<std::string> folded;
    for (const auto& child : fs::directory_iterator(scan)) {
        const auto leaf = child.path().filename().string();
        check(webPathPart(leaf) && folded.insert(foldAscii(leaf)).second, "invalid or case-colliding web asset path");
        const auto path = relative + '/' + leaf;
        if (tree.dirs.count(path)) {
            collectWebAssets(child.path(), path, tree, output);
        } else {
            const auto asset = tree.files.find(path);
            check(asset != tree.files.end(), "undeclared web asset");
            auto bytes = file(child.path(), asset->second.size);
            check(bytes.size() == asset->second.size && digest(bytes) == asset->second.sha256, "web asset size or digest mismatch");
            check(output.emplace(path, std::move(bytes)).second, "duplicate web asset");
        }
    }
    check(identity(dir) == before, "web package directory changed while reading");
}

bool localControlType(std::string_view type) {
    return type == "entry.change" || type == "entry.submit" || type == "button.press" || type == "pointer";
}

bool componentOnlySurface(const Json& manifest, const std::string& surface) {
    const auto display = manifest.find("display");
    if (display == manifest.end()) {
        check(surface == "main", "unknown surface input surface");
        return false;
    }
    const auto& surfaces = display->at("surfaces");
    check(surfaces.is_array(), "invalid release display surface inventory");
    const auto found = std::find_if(surfaces.begin(), surfaces.end(), [&](const Json& target) {
        return target.is_object() && same(target, "id", surface);
    });
    check(found != surfaces.end(), "unknown surface input surface");
    const auto& layer = found->at("layer");
    const bool restricted = layer == "wallpaper" || layer == "overlay";
    check(restricted || layer == "regular", "unknown surface input layer");
    return restricted;
}

void validateSurfaceInput(const Json& row, const Json& manifest, bool keyboard) {
    const bool component = row.contains("component");
    check(row.contains("surface") && (keyboard ? row.contains("key") && !component && row.size() == 3 :
          !row.contains("key") && row.size() == 2u + component), "invalid surface input selector fields");
    const auto& surface = text(row.at("surface"), 128);
    const bool restricted = componentOnlySurface(manifest, surface);
    if (keyboard) {
        check(behavior::validInputKey(text(row.at("key"), 32)), "invalid surface input key selector");
        if (!restricted) return;
    } else {
        check(component || !restricted, "wallpaper and overlay pointer selectors require a component");
        if (!component) return;
    }
    const auto found = manifest.find("inputComponents");
    check(found != manifest.end() && std::any_of(found->begin(), found->end(), [&](const Json& part) {
        return same(part, "surface", surface) && (keyboard || part.at("id") == row.at("component"));
    }), "surface input selector requires a matching component on the same surface");
}

void validatePublicInputNamespace(const Json& manifest) {
    if (const auto events = manifest.find("events"); events != manifest.end() && events->is_array()) {
        for (const auto& event : *events) {
            const auto type = event.find("type");
            if (type != event.end() && type->is_string()) {
                const auto& name = type->get_ref<const std::string&>();
                check(std::string_view(name).substr(0,6) != "input.",
                      "surface input event types cannot be public");
                check(name!="web.message","web message event type cannot be public");
            }
        }
    }
}

void validateCapabilities(const Json& value, const Json& manifest, bool native = false) {
    check(value.is_object() && (native ? !value.empty() : value.contains("events") && value.contains("actions")) &&
          value.size() == (native ? std::size_t(value.contains("events")) : 2u) + value.contains("positions")
              + value.contains("localEvents") + value.contains("uiText") + value.contains("frameworkEvents") + value.contains("projection") &&
          (!native || !value.contains("actions")),
          "invalid release behavior capabilities");
    if (value.contains("positions")) {
        check(same(value, "positions", "read"), "invalid release behavior capabilities.positions: expected \"read\"");
    }
    if(auto scopes=value.find("uiText");scopes!=value.end()){
        check(scopes->is_array()&&!scopes->empty()&&scopes->size()<=16,"invalid release UI text scope list");
        std::unordered_set<std::string> seen;
        for(const auto& scope:*scopes){
            check(scope.is_object()&&scope.size()==2,"invalid release UI text scope");
            const auto& panel = text(scope.at("panel"),128);
            text(scope.at("node"),128);
            if (native) {
                const auto panels = manifest.find("panels");
                check(panels != manifest.end() && panels->is_array() &&
                      std::any_of(panels->begin(), panels->end(), [&](const Json& p) {
                          return p.is_object() && same(p, "id", panel);
                      }), "unknown release UI text panel");
            }
            check(seen.insert(scope.dump()).second,"duplicate release UI text scope");
        }
    }
    if(auto scopes=value.find("projection");scopes!=value.end()){
        check(scopes->is_array()&&!scopes->empty()&&scopes->size()<=16,"invalid release projection scope list");
        const auto views=manifest.find("viewports"), posed=manifest.find("deformation");
        std::unordered_set<std::string> seen;
        for(const auto& scope:*scopes){
            check(scope.is_object()&&seen.insert(scope.dump()).second,"invalid or duplicate release projection scope");
            const auto& viewport=text(scope.at("viewport"),128);
            check(views!=manifest.end()&&views->is_array()&&std::any_of(views->begin(),views->end(),
                [&](const Json& v){return v.is_object()&&same(v,"id",viewport);}),"unknown release projection viewport");
            if(scope.contains("world"))check(scope.size()==2&&scope.at("world")==true,"invalid release world projection scope");
            else{
                check(scope.size()==4,"invalid release joint projection scope");
                const auto& instance=text(scope.at("instance"),128);
                const auto& mesh=text(scope.at("mesh"),512);
                text(scope.at("joint"),128);
                check(posed!=manifest.end()&&posed->is_array()&&std::any_of(posed->begin(),posed->end(),
                    [&](const Json& r){return r.is_object()&&same(r,"instance",instance)&&same(r,"mesh",mesh);}),
                    "unknown release projection occurrence");
            }
        }
    }
    std::unordered_set<std::string> eventTypes;
    for (const auto* field : {"events", "actions"}) {
        if (!value.contains(field)) continue;
        const auto& values = value.at(field);
        check(values.is_array() && values.size() <= 16, "invalid release behavior capability list");
        const bool events = std::string_view(field) == "events";
        const auto declarations = manifest.find(events ? "events" : "tools");
        std::unordered_set<std::string> names;
        for (const auto& item : values) {
            const auto& name = text(item, 128);
            check(name.find('*') == std::string::npos && names.insert(name).second,
                  "invalid or duplicate release behavior capability ID");
            check(!events || (!localControlType(name) && !behavior::reservedFrameworkEventType(name)),
                  "local UI event or internal framework event cannot be a public subscription");
            if (events) eventTypes.insert(name);
            check(declarations != manifest.end() && declarations->is_array() &&
                  std::any_of(declarations->begin(), declarations->end(), [&](const Json& declaration) {
                      return declaration.is_object() && same(declaration, events ? "type" : "name", name);
                  }), "undeclared release behavior capability ID");
        }
    }
    if (auto local = value.find("localEvents"); local != value.end()) {
        check(local->is_array() && local->size() <= 16, "invalid release local UI selector list");
        std::unordered_set<std::string> routes;
        const auto id = [](const Json& value) -> const std::string& {
            const auto& result = text(value, 96);
            check(result.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._:-") ==
                  std::string::npos, "invalid release local UI selector ID");
            return result;
        };
        const auto panels = manifest.find("panels");
        for (const auto& row : *local) {
            check(row.is_object() && row.size() == 3 && row.contains("panel") && row.contains("node") &&
                  row.contains("type"), "invalid release local UI selector");
            const auto& panel = id(row.at("panel"));
            id(row.at("node"));
            const auto& type = text(row.at("type"), 16);
            check(localControlType(type) && routes.insert(row.dump()).second,
                  "invalid or duplicate release local UI selector");
            check(panels != manifest.end() && panels->is_array() &&
                  std::any_of(panels->begin(), panels->end(), [&](const Json& p) {
                      return p.is_object() && same(p, "id", panel);
                  }), "unknown release local UI selector panel");
            eventTypes.insert(type);
        }
    }
    if(const auto routes=value.find("frameworkEvents");routes!=value.end()){
        check(routes->is_array()&&!routes->empty()&&routes->size()<=16,"invalid framework event selectors");
        std::set<behavior::FrameworkEventKey> unique;
        const auto declared=[&](const char* inventory,const char* field,const auto& id){
            const auto rows=manifest.find(inventory);
            return rows!=manifest.end()&&rows->is_array()&&std::any_of(rows->begin(),rows->end(),[&](const Json& row){
                return row.is_object()&&same(row,field,id);
            });
        };
        for(const auto& row:*routes){
            check(row.is_object(),"invalid framework event selector");
            const auto& type=text(row.at("type"),128);
            const auto id=[&](const char* key)->const std::string&{
                const auto& result=text(row.at(key),128);check(result.find('*')==result.npos,"framework event selector is not exact");return result;
            };
            using E=behavior::FrameworkEvent;
            switch(behavior::frameworkEvent(type)){
                case E::action: check(row.size()==2&&declared("tools","name",id("action")),"unknown action event subject");break;
                case E::animation: check(row.size()==3&&declared("deformation","instance",id("instance"))&&!id("clip").empty(),"unknown animation event subject");break;
                case E::property: check(row.size()==2&&declared("propertyClips","id",id("clip")),"unknown property event subject");break;
                case E::panel: check(row.size()==2&&declared("panels","id",id("panel")),"unknown panel event subject");break;
                case E::connection: check(row.size()==1,"connection events have no selector fields");break;
                case E::message: check(row.size()==1&&declared("inboundMessages","type",type.substr(8)),"undeclared inbound message event");break;
                case E::webMessage: {
                    const auto& page=id("page");
                    check(row.size()==2&&behavior::validWebPageId(page)&&declared("webSurfaces","id",page),
                          "unknown web message page");
                    break;
                }
                case E::inputPointer: case E::inputKey:
                    validateSurfaceInput(row, manifest, type == "input.key");
                    break;
                default: check(false,"unknown framework event type");break;
            }
            check(unique.insert(behavior::frameworkEventKey(type, row).value()).second,
                  "duplicate framework event selector");
            eventTypes.insert(type);
        }
    }
    check(eventTypes.size()<=16,"too many distinct release event types");
}

void validateSource(const std::string& bytes, const Json& manifest) {
    const auto data = decode(bytes);
    check(data.is_object() && data.size() == 5 && data.at("format") == "domiro.behavior.input/1", "invalid release behavior source input");
    check(hexDigest(data.at("releaseId")), "invalid release behavior source ID");
    const auto& scene = data.at("scene");
    check(scene.is_object() && scene.size() == 1, "invalid release behavior scene");
    const auto& models = scene.at("models");
    check(models.is_array() && models.size() <= 64, "invalid release behavior models");
    std::unordered_set<std::string> modelIds;
    for (const auto& model : models) {
        check(model.is_object() && model.size() == 2 && modelIds.insert(text(model.at("id"), 256)).second, "invalid or duplicate release behavior model");
        const auto& position = model.at("position");
        check(position.is_array() && position.size() == 3 && std::all_of(position.begin(), position.end(), [](const auto& n) {
            return n.is_number() && std::isfinite(n.template get<double>());
        }), "invalid release behavior model position");
    }
    const auto& bindings = data.at("behaviors");
    check(bindings.is_array() && !bindings.empty() && bindings.size() <= 64, "invalid release behavior source bindings");
    std::unordered_set<std::string> bound;
    size_t controllers=0;
    for (const auto& binding : bindings) {
        const bool controller=binding.contains("controller");
        check(binding.is_object() && binding.size() == 4u + binding.contains("capabilities") + controller,
              "invalid release behavior binding");
        if(controller){
            check(binding.at("controller")==true&&++controllers+models.size()<=64,"invalid release controller inventory");
        }
        if (binding.contains("capabilities")) validateCapabilities(binding.at("capabilities"), manifest);
        const auto& model = text(binding.at("model"), 256);
        check((controller?!modelIds.count(model):modelIds.count(model))&&bound.insert(model).second,
              "invalid or duplicate release behavior identity");
        text(binding.at("label"), 127);
        text(binding.at("source"), 128 * 1024);
        const auto& refs = binding.at("refs");
        check(refs.is_array() && refs.size() <= 64, "invalid release behavior references");
        check(!controller||refs.empty(),"a release controller cannot reference model handles");
        std::unordered_set<std::string> unique;
        for (const auto& ref : refs) {
            const auto& id = text(ref, 256);
            check(modelIds.count(id) && unique.insert(id).second, "invalid or duplicate release behavior reference");
        }
    }
    if(const auto rows=manifest.find("scriptProperties");rows!=manifest.end()){
        check(rows->is_array(),"invalid release script property inventory");
        for(const auto& grant:*rows)if(grant.at("runtime")=="js")
            check(bound.count(text(grant.at("program"),128))!=0,"script property grant references an unknown JS binding");
    }
    if(const auto events=manifest.find("events");events!=manifest.end()){
        check(events->is_array(),"invalid release public event inventory");
        for(const auto& event:*events){
            const auto& publisher=event.at("publisher");
            if(publisher.contains("program") && !publisher.contains("runtime"))
                check(bound.count(text(publisher.at("program"),128))!=0,"program publisher references an unknown JS binding");
        }
    }
    const auto& fixed = data.at("fixedStep");
    check(fixed.is_object() && fixed.size() == 2, "invalid release behavior fixed step");
    const auto& dt = fixed.at("dt");
    const auto& steps = fixed.at("steps");
    check(dt.is_number() && dt > 0 && dt <= 1 && steps.is_number_integer() && steps >= 1 && steps <= 120,
          "invalid release behavior fixed step bounds");
}
}

void validateInputComponents(const nlohmann::json& manifest) {
    std::set<std::string_view> postProcess;
    if (const auto cameras = manifest.find("cameras"); cameras != manifest.end()) {
        check(cameras->is_array() && cameras->size() <= 256, "invalid camera inventory");
        for (const auto& camera : *cameras) {
            const auto item = camera.find("postProcess");
            if (item == camera.end()) continue;
            const auto& id = text(*item, 96);
            check(behavior::validInputComponentId(id) && manifest.contains("canvasItems") && manifest.at("canvasItems") == true,
                  "camera postProcess requires a portable canvas item ID and packed canvas inventory");
            postProcess.insert(id);
        }
    }
    auto unboundPages = validateWebTargets(manifest, postProcess);
    const auto rows = manifest.find("inputComponents");
    std::set<std::string_view> ids;
    if (rows != manifest.end()) {
        check(rows->is_array() && !rows->empty() && rows->size() <= 64, "invalid input component inventory");
        for (const auto& row : *rows) {
            check(row.is_object() && row.contains("id") && row.contains("surface") && row.contains("rect") &&
                  row.size() == 3u + (row.contains("canvasItem") || row.contains("webSurface")), "invalid input component row");
            const auto& id = text(row.at("id"), 96);
            check(behavior::validInputComponentId(id) && ids.insert(id).second, "invalid or duplicate input component ID");
            const auto& surface = text(row.at("surface"), 128);
            componentOnlySurface(manifest, surface);
            const auto& rect = row.at("rect");
            check(rect.is_array() && rect.size() == 4, "invalid input component rectangle");
            for (std::size_t i = 0; i < rect.size(); ++i) {
                check(rect[i].is_number_integer(), "expected integer input component rectangle");
                const double v = rect[i].get<double>();
                check(v >= (i < 2 ? -65536 : 0) && v <= 65536, "input component rectangle is out of range");
            }
            if (row.contains("canvasItem")) {
                const auto canvas = manifest.find("canvasItems");
                check(canvas != manifest.end() && *canvas == true, "input component canvasItem requires a packed canvas inventory");
                const auto& target = text(row.at("canvasItem"), 96);
                check(behavior::validInputComponentId(target), "invalid canvas item ID");
                check(!postProcess.count(target), "camera postProcess cannot bind an input component");
            } else if (row.contains("webSurface")) {
                const auto& page = text(row.at("webSurface"), 96);
                check(unboundPages.erase(page) == 1, "expected a unique spatial web surface input binding");
                const auto display = manifest.find("display");
                check(display == manifest.end() || same(display->at("surfaces").front(), "id", surface),
                      "web surface input requires the primary surface");
                check(rect[2] > 0 && rect[3] > 0, "web surface input requires positive rectangle dimensions");
            }
        }
    }
    if (const auto grants = manifest.find("scriptProperties"); grants != manifest.end() && grants->is_array())
        for (const auto& grant : *grants) {
            const auto target = grant.find("target");
            if (target == grant.end() || !same(*target, "kind", "component.rect")) continue;
            check(target->size() == 2 && ids.count(text(target->at("id"), 128)) != 0,
                  "component.rect must target an existing input component");
        }
}


std::optional<std::string> read(const fs::path& manifest, std::string_view exactManifestBytes,
                                BehaviorComponent* component) {
    check(exactManifestBytes.size() <= manifestLimit, "release manifest exceeds size limit");
    const auto document = decode(exactManifestBytes);
    validatePublicInputNamespace(document);
    validateInputComponents(document);
    const auto* found = behaviorDescriptor(document);
    const auto* web = webComponentDigest(document, found);
    if (!found) return std::nullopt;
    check(manifest.filename() == "app.manifest.json", "release behavior requires app.manifest.json");
    const ReleaseSnapshot package(manifest, exactManifestBytes);
    auto source = file(package.root / sourceName, sourceLimit);
    check(found->at("sha256") == digest(source), "release behavior source digest mismatch");
    auto verified = verifiedComponent(package, found->at("componentSha256"), web != nullptr);
    validateSource(source, document);
    package.finish(exactManifestBytes);
    if (component) *component = std::move(verified);
    return source;
}

#ifdef _WIN32
struct WebEngineLease {
    const EngineCatalogue catalogue;
    const WebEnginePins pins;
    const Handle root;
    const fs::path rootPath;
    const Handle locales;
    std::array<std::optional<Handle>, webEngineFiles.size()> files;

    WebEngineLease(const fs::path& path, EngineCatalogue policy, WebEnginePins inventory)
        : catalogue(policy), pins(std::move(inventory)), root(pinDirectory(path)),
          rootPath((information(root.value, true, true), finalPath(root.value, "cannot resolve pinned web engine root"))),
          locales(pinDirectory(rootPath / L"locales")) {
        (void)information(locales.value, true, true);
        checkWebEngineNeighbors(rootPath);
        struct Algorithm {
            BCRYPT_ALG_HANDLE value{};
            ~Algorithm() { if (value) BCryptCloseAlgorithmProvider(value, 0); }
        } sha256;
        check(BCryptOpenAlgorithmProvider(&sha256.value, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0,
              "cannot open web engine SHA-256 provider");
        std::size_t i = 0;
        for (const auto& [name, pin] : pins) {
            const auto input = (rootPath / fs::u8path(name)).make_preferred();
            const auto& handle = files[i++].emplace(CreateFileW(input.c_str(), GENERIC_READ, FILE_SHARE_READ,
                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
            verifyWebEngineFile(sha256.value, handle, pin);
        }
    }
};
#else
struct WebEngineLease {
    const EngineCatalogue catalogue;
    const WebEnginePins pins;
    const fs::path rootPath;
    const Handle root, locales;
    std::array<std::optional<Handle>, webEngineFiles.size()> files;
    std::set<std::string> nativeModules;

    WebEngineLease(const fs::path& path, EngineCatalogue policy, WebEnginePins inventory, const Json& manifest)
        : catalogue(policy), pins(std::move(inventory)), rootPath(path),
          root(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)),
          locales(::openat(root.value, "locales", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {
        if (manifest.contains("nativeFrame")) {
            const auto& modules = manifest.at("nativeFrame").at("modules");
            check(modules.is_array() && modules.size() <= nativeFrameMaxModules, "invalid native frame inventory");
            for (std::size_t i = 0; i < modules.size(); ++i) {
                auto name = nativeFrameLibraryName(i);
                check(same(modules[i], "library", name), "invalid native frame sibling");
                nativeModules.insert(std::move(name));
            }
        }
        checkNeighbors();
        std::size_t index = 0;
        for (const auto& [name, pin] : pins) {
            const auto relative = fs::path(name);
            const auto& input = files[index++].emplace(::openat(relative.has_parent_path() ? locales.value : root.value,
                relative.filename().c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
            verifyRuntimeFile(input, pin.size, pin.sha256, -1, name);
        }
    }

    void checkNeighbors() const {
        const fs::path directory = "/proc/self/fd/" + std::to_string(root.value);
        const fs::path languages = "/proc/self/fd/" + std::to_string(locales.value);
        check(fs::equivalent(directory, rootPath) && fs::equivalent(languages, directory / "locales") &&
              !fs::is_symlink(fs::symlink_status(directory / "locales")), "web engine directory changed");
        for (const auto& child : fs::directory_iterator(directory)) {
            const auto name = child.path().filename().string();
            if (pins.count(name) || name == componentName || nativeModules.count(name)) continue;
            const auto leaf = foldAscii(name);
            check(leaf != "chrome-sandbox" && leaf != "chrome_sandbox" && leaf != "glibc-hwcaps" &&
                  leaf.find(".so.") == leaf.npos && (leaf.size() < 3 || leaf.compare(leaf.size() - 3, 3, ".so") != 0),
                  "undeclared app-local web engine library or sandbox helper");
        }
        std::size_t count = 0;
        for (const auto& entry : fs::directory_iterator(languages)) {
            check(pins.count("locales/" + entry.path().filename().string()), "undeclared web engine locale");
            ++count;
        }
        check(count == 2, "missing web engine locale");
    }
};

namespace {
// Keep CEF's path-based resources, child executable and $ORIGIN libraries
// together, never in the writable package. Static inspection does not stage.
class PrivateWebRuntime {
    std::string directory;
public:
    PrivateWebRuntime() {
        const auto home = profile();
        struct stat info{};
        check(::lstat(home.c_str(), &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == ::geteuid() &&
              !(info.st_mode & (S_IWGRP | S_IWOTH)), "unsafe user profile for web engine snapshot");
        directory = (home / ".domiro-cef-XXXXXX").string();
        check(::mkdtemp(directory.data()) != nullptr, "cannot create private web engine snapshot");
    }
    PrivateWebRuntime(const PrivateWebRuntime&) = delete;
    PrivateWebRuntime& operator=(const PrivateWebRuntime&) = delete;
    ~PrivateWebRuntime() {
        std::error_code ignored;
        fs::remove_all(directory, ignored);
    }

    fs::path stage(const BehaviorComponent& component) const {
        const auto& engine = *component.webEngine;
        check(component.path.parent_path() == engine.rootPath && component.maxBytes == webComponentLimit,
              "behavior component must be adjacent to its pinned web engine");
        engine.checkNeighbors();
        const fs::path root(directory);
        check(::mkdir((root / "locales").c_str(), 0700) == 0, "cannot stage web engine locales");
        constexpr int create = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC;
        const auto image = root / componentName;
        {
            const Handle output(::open(image.c_str(), create, 0400));
            const auto size = verifyComponent(component, openComponent(component), output.value);
            checkComponentCatalogue(component, true, size, engine.catalogue, &engine.pins);
        }
        std::size_t index = 0;
        for (const auto& [name, pin] : engine.pins) {
            const Handle output(::open((root / name).c_str(), create, name == "domiro_surface" ? 0500 : 0400));
            verifyRuntimeFile(*engine.files[index++], pin.size, pin.sha256, output.value, name);
        }
        return image;
    }
};
}
#endif

std::optional<WebPackage> readWebPackage(const fs::path& manifest, std::string_view exactManifestBytes,
                                         EngineCatalogue catalogue) {
    check(exactManifestBytes.size() <= manifestLimit, "web package manifest exceeds size limit");
    auto document = decode(exactManifestBytes);
    validateInputComponents(document);
    const auto* sha = webComponentDigest(document, behaviorDescriptor(document));
    if (!sha) return std::nullopt;
    check(manifest.filename() == "app.manifest.json" && same(document, "format", "domiro.app/1"),
          "invalid web package manifest");
    const auto inventory = webInventory(document.at("webSurfaces"));
    auto pins = webEnginePins(document.at("webEngineFiles"));
    const ReleaseSnapshot package(manifest, exactManifestBytes);
    std::map<std::string, std::string> files;
    collectWebAssets(package.root / "web", "web", inventory, files);
    check(files.size() == inventory.files.size(), "missing declared web assets");
    auto component = verifiedComponent(package, *sha, true, catalogue, &pins);
#ifdef _WIN32
    component.webEngine = std::make_shared<WebEngineLease>(package.root, catalogue, std::move(pins));
#else
    component.webEngine = std::make_shared<WebEngineLease>(package.root, catalogue, std::move(pins), document);
#endif
    package.finish(exactManifestBytes);
    return std::optional<WebPackage>(std::in_place, package.root, std::move(document), std::move(files), std::move(component));
}

struct LoadedBehaviorComponent::State {
#ifdef _WIN32
    const Handle root, image;
    const std::shared_ptr<const WebEngineLease> webEngine;
    Module module;
    explicit State(const BehaviorComponent& component)
        : root(pinDirectory(component.path.parent_path())), image(openComponent(component)),
          webEngine(component.webEngine) {
        (void)information(root.value, true, true);
        const auto size = verifyComponent(component, image);
        if (webEngine) {
            check(fs::path(finalPath(root.value, "cannot resolve behavior component directory")) == webEngine->rootPath,
                  "behavior component must be adjacent to its pinned web engine");
            checkComponentCatalogue(component, true, size, webEngine->catalogue, &webEngine->pins);
            checkWebEngineNeighbors(webEngine->rootPath);
        } else {
            checkComponentCatalogue(component, component.maxBytes == webComponentLimit, size);
        }
        const auto resolved = finalPath(image.value, "cannot resolve verified behavior component");
        if (webEngine)
            check(fs::path(resolved).parent_path() == webEngine->rootPath,
                  "behavior component resolved outside its pinned web engine");
        module.value = LoadLibraryExW(resolved.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        check(module.value != nullptr, "cannot load verified behavior component");
    }
#else
    std::optional<PrivateWebRuntime> runtime;
    std::optional<Handle> image;
    void* module = nullptr;
    explicit State(const BehaviorComponent& component) {
        fs::path path;
        if (component.webEngine) {
            path = runtime.emplace().stage(component);
        } else {
            const auto fd = image.emplace(::memfd_create(componentName, MFD_CLOEXEC | MFD_ALLOW_SEALING)).value;
            const auto size = verifyComponent(component, openComponent(component), fd);
            checkComponentCatalogue(component, component.maxBytes == webComponentLimit, size);
            check(::fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) == 0,
                  "cannot seal verified behavior component");
            path = "/proc/self/fd/" + std::to_string(fd);
        }
        module = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        check(module != nullptr, "cannot load verified behavior component");
    }
    ~State() { ::dlclose(module); }
#endif
};

LoadedBehaviorComponent::LoadedBehaviorComponent(const BehaviorComponent& component)
    : state_(std::make_unique<State>(component)) {}
LoadedBehaviorComponent::~LoadedBehaviorComponent() = default;
LoadedBehaviorComponent::Symbol LoadedBehaviorComponent::symbol(const char* name) const noexcept {
#ifdef _WIN32
    return reinterpret_cast<Symbol>(GetProcAddress(state_->module.value, name));
#else
    return reinterpret_cast<Symbol>(::dlsym(state_->module, name));
#endif
}

namespace {
constexpr std::size_t nativeFrameLimit = 64 * 1024 * 1024;
const std::string& frameId(const Json& value) {
    const auto& id = text(value, 128);
    check(std::none_of(id.begin(), id.end(), [](unsigned char c) { return c < 32 || c == 127; }),
          "invalid native frame model or alias");
    return id;
}

std::vector<std::string> frameActions(const Json& values, const Json& manifest) {
    check(values.is_array() && values.size() <= 64, "invalid native frame actions list");
    std::vector<std::string> actions;
    actions.reserve(values.size());
    const auto tools = manifest.find("tools");
    for (const auto& item : values) {
        check(item.is_string(), "invalid native frame action ID");
        const auto& name = item.get_ref<const std::string&>();
        check(!name.empty() && name.size() <= 128 &&
              std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127 || c == '*'; }),
              "invalid native frame action ID");
        check(std::find(actions.begin(), actions.end(), name) == actions.end(), "duplicate native frame action ID");
        check(tools != manifest.end() && tools->is_array() &&
              std::count_if(tools->begin(), tools->end(), [&](const Json& tool) {
                  return tool.is_object() && same(tool, "name", name);
              }) == 1, "native frame action ID must match exactly one declared tool");
        actions.push_back(name);
    }
    return actions;
}

std::unordered_set<std::string> nativePublishers(const Json& manifest) {
    std::unordered_set<std::string> programs;
    if (const auto events = manifest.find("events"); events != manifest.end()) {
        check(events->is_array(), "invalid release public event inventory");
        for (const auto& event : *events) {
            const auto found = event.find("publisher");
            if (found == event.end() || !found->contains("runtime")) continue;
            const auto& publisher = *found;
            check(publisher.is_object() && publisher.size() == 2 && publisher.contains("program") &&
                  same(publisher, "runtime", "native") && !event.contains("payload") && !event.contains("fields"),
                  "invalid release native program publisher");
            programs.insert(frameId(publisher.at("program")));
        }
    }
    return programs;
}
}

bool verifyNativeFrameImage(const NativeFrameBinding& binding, const fs::path& path,
                            const unsigned char* bytes, std::size_t size) {
    if (path != binding.library || !bytes || !size || size > nativeFrameLimit) return false;
    try {
        const std::string_view image(reinterpret_cast<const char*>(bytes), size);
        if (digest(image) != binding.sha256) return false;
        detail::auditNativeImage(image);
        return true;
    } catch (const std::exception&) { return false; }
}

std::vector<NativeFrameBinding> readNativeFrame(const fs::path& manifest, std::string_view exactManifestBytes) {
    check(exactManifestBytes.size() <= manifestLimit, "release manifest exceeds size limit");
    const auto document = decode(exactManifestBytes);
    validatePublicInputNamespace(document);
    validateInputComponents(document);
    const auto found = document.find("nativeFrame");
    auto publishers = nativePublishers(document);
    if (found == document.end()) {
        check(publishers.empty(), "native program publisher requires a native frame descriptor");
        return {};
    }
    check(same(document, "format", "domiro.app/1") && found->is_object() && found->size() == 2 &&
          same(*found, "format", "domiro.app.native-frame/1"), "invalid native frame descriptor");
    check(manifest.filename() == "app.manifest.json", "native frame requires app.manifest.json");
    const ReleaseSnapshot package(manifest, exactManifestBytes);
    const auto& modules = found->at("modules");
    check(modules.is_array() && !modules.empty() && modules.size() <= nativeFrameMaxModules, "invalid native frame module count");
    std::vector<NativeFrameBinding> result;
    const auto models = document.find("behaviorModels");
    std::unordered_set<std::string> modelIds;
    if (models != document.end()) {
        check(models->is_array() && models->size() <= 64, "invalid native frame model inventory");
        for (const auto& model : *models)
            check(modelIds.insert(text(model.at("id"), 256)).second, "duplicate native frame model inventory ID");
    }
    std::unordered_set<std::string> selves;
    std::size_t remaining = nativeFrameLimit;
    for (const auto& row : modules) {
        check(row.is_object() && row.size() == 4u + row.contains("actions") + row.contains("capabilities") + row.contains("controller"),
              "invalid native frame module binding");
        const auto& self = frameId(row.at("model"));
        const bool controller = row.contains("controller");
        if (controller) {
            check(row.at("controller").is_boolean() && row.at("controller").get<bool>() &&
                  self.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") == self.npos &&
                  models != document.end() && modelIds.count(self) == 0, "invalid native frame controller identity");
        } else if (models != document.end()) {
            check(modelIds.count(self) != 0, "unknown native frame model identity");
        }
        check(selves.insert(self).second, "duplicate native frame model or controller identity");
        const auto name = nativeFrameLibraryName(result.size());
        check(same(row, "library", name) && hexDigest(row.at("sha256")), "invalid native frame filename or digest");
        NativeFrameBinding binding{self, package.root / name, row.at("sha256").get<std::string>(), {}, {}};
        binding.controller = controller;
        if (const auto actions = row.find("actions"); actions != row.end())
            binding.actions = frameActions(*actions, document);
        if (const auto capabilities = row.find("capabilities"); capabilities != row.end()) {
            validateCapabilities(*capabilities, document, true);
            if (capabilities->contains("positions"))
                check(!controller && models != document.end(), "native read-only positions require a model binding");
            binding.capabilities = *capabilities;
        }
        binding.publishesEvents = publishers.erase(self) != 0;
        const auto& refs = row.at("refs");
        check(refs.is_array() && refs.size() <= 32, "invalid native frame reference count");
        check(!controller || refs.empty(), "native controller cannot hold model references");
        std::unordered_set<std::string> aliases, refModels;
        for (const auto& ref : refs) {
            check(ref.is_object() && ref.size() == 3, "invalid native frame reference");
            const auto& alias = frameId(ref.at("alias"));
            const auto& model = frameId(ref.at("model"));
            check(model != self && aliases.insert(alias).second && refModels.insert(model).second &&
                  (models == document.end() || modelIds.count(model) != 0) &&
                  ref.at("writable").is_boolean(), "invalid or duplicate native frame reference");
            binding.refs.push_back({alias, model, ref.at("writable").get<bool>()});
        }
        const auto image = file(binding.library, remaining);
        check(!image.empty() && digest(image) == binding.sha256, "native frame module digest mismatch");
        try {
            detail::auditNativeImage(image);
        } catch (const detail::UnsupportedArchitecture& error) {
            // The generated filename and bounded index avoid echoing manifest text.
            throw std::runtime_error("nativeFrame.modules[" + std::to_string(result.size()) + "] (" + name + "): " + error.what());
        }
        remaining -= image.size();
        result.push_back(std::move(binding));
    }
    check(publishers.empty(), "native program publisher references an unknown native frame model or controller");
    package.finish(exactManifestBytes);
    return result;
}
}

namespace domiro::package_verification {
namespace {
bool eventHex(std::string_view text, std::size_t size) {
    return text.size() == size && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
    });
}

bool eventRunId(std::string_view id) {
    return id.size() == 36 && eventHex(id.substr(0, 8), 8) &&
           eventHex(id.substr(9, 4), 4) && eventHex(id.substr(14, 4), 4) &&
           eventHex(id.substr(19, 4), 4) && eventHex(id.substr(24), 12) &&
           id[8] == '-' && id[13] == '-' && id[18] == '-' && id[23] == '-';
}

bool eventKey(std::string_view key) {
    const auto alnum = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !key.empty() && key.size() <= 128 && alnum(key.front()) &&
           std::all_of(key.begin(), key.end(), [&](char c) { return alnum(c) || c == '.' || c == '_' || c == '-'; });
}

constexpr std::size_t eventRecordLimit = 512;
#ifdef _WIN32
void checkPrivateAcl(HANDLE entry, PSID user, bool allowSystem) {
    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto status = GetSecurityInfo(entry, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                        &owner, nullptr, &acl, nullptr, &descriptor);
    const std::unique_ptr<void, decltype(&LocalFree)> memory(descriptor, &LocalFree);
    check(status == ERROR_SUCCESS && owner && EqualSid(owner, user) && acl && acl->AceCount && acl->AceCount <= 64,
          "unsafe current user trust ACL");
    bool userAccess = false;
    for (unsigned i = 0; i < acl->AceCount; ++i) {
        void* raw = nullptr;
        check(GetAce(acl, i, &raw), "invalid current user trust ACE");
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(raw);
        check(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && ace->Header.AceSize >= sizeof(ACCESS_ALLOWED_ACE),
              "unexpected current user trust ACE");
        auto* trustee = const_cast<DWORD*>(&ace->SidStart);
        if (EqualSid(user, trustee)) userAccess = true;
        else check(allowSystem && (IsWellKnownSid(trustee, WinLocalSystemSid) ||
                                  IsWellKnownSid(trustee, WinBuiltinAdministratorsSid)), "unsafe current user trust trustee");
    }
    check(userAccess, "current user trust ACL lacks owner access");
}

struct CurrentUserSid {
    alignas(TOKEN_USER) unsigned char bytes[1024]{};
    CurrentUserSid() {
        HANDLE raw = INVALID_HANDLE_VALUE;
        check(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw), "cannot open current user token");
        const Handle token(raw);
        DWORD required = 0;
        check(GetTokenInformation(token.value, TokenUser, bytes, sizeof(bytes), &required), "cannot resolve current user SID");
    }
    PSID get() const { return reinterpret_cast<const TOKEN_USER*>(bytes)->User.Sid; }
};

std::string eventRecord(std::string_view runId, std::string_view name) {
    const CurrentUserSid user;
    const auto sid = user.get();
    auto path = profile();
    auto open = [](const fs::path& path, DWORD access, DWORD share) {
        return CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    };
    const auto openDir = [&](const fs::path& dirname, bool requireAcl) {
        auto entry = std::make_unique<Handle>(open(dirname, requireAcl ? FILE_READ_ATTRIBUTES | READ_CONTROL : FILE_READ_ATTRIBUTES,
                                                  FILE_SHARE_READ | FILE_SHARE_WRITE));
        information(entry->value, true, true);
        if (requireAcl) checkPrivateAcl(entry->value, sid, true);
        return entry;
    };
    std::vector<std::unique_ptr<Handle>> pinned;
    auto ancestor = path.root_path();
    pinned.push_back(openDir(ancestor, false));
    for (const auto& component : path.relative_path()) {
        ancestor /= component;
        pinned.push_back(openDir(ancestor, false));
    }
    path /= ".domiro";
    pinned.push_back(openDir(path, true));
    path /= "event-read-v1";
    pinned.push_back(openDir(path, true));
    path /= runId;
    pinned.push_back(openDir(path, true));
    const Handle record(open(path / name, GENERIC_READ, FILE_SHARE_READ));
    const auto info = information(record.value, false, true);
    checkPrivateAcl(record.value, sid, false);
    check(info.nNumberOfLinks == 1 && info.nFileSizeHigh == 0 && info.nFileSizeLow <= eventRecordLimit, "unsafe event grant record");
    char bytes[eventRecordLimit + 1];
    DWORD read = 0;
    check(ReadFile(record.value, bytes, sizeof(bytes), &read, nullptr) && read == info.nFileSizeLow, "event grant record changed");
    return {bytes, read};
}
#else
std::string eventRecord(std::string_view runId, std::string_view name) {
    constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    const Handle root(::open(profile().c_str(), flags));
    const Handle base(::openat(root.value, ".domiro", flags));
    const Handle store(::openat(base.value, "event-read-v1", flags));
    const Handle run(::openat(store.value, std::string(runId).c_str(), flags));
    for (const int dir : {base.value, store.value, run.value}) {
        struct stat st{};
        check(::fstat(dir, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 0077),
              "unsafe event grant directory");
    }
    const Handle record(::openat(run.value, std::string(name).c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    struct stat st{};
    check(::fstat(record.value, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 0077) &&
          st.st_nlink == 1 && st.st_size >= 0 && std::uintmax_t(st.st_size) <= eventRecordLimit, "unsafe event grant record");
    char bytes[eventRecordLimit + 1];
    std::size_t read = 0;
    while (read < sizeof(bytes)) {
        const auto n = ::read(record.value, bytes + read, sizeof(bytes) - read);
        if (n < 0 && errno == EINTR) continue;
        check(n >= 0, "cannot read event grant record");
        if (!n) break;
        read += static_cast<std::size_t>(n);
    }
    check(read == static_cast<std::size_t>(st.st_size), "event grant record changed");
    return {bytes, read};
}
#endif

std::optional<event_grants::Scope> verifyEventGrant(std::string_view runId, std::string_view token) {
    if (!eventRunId(runId) || !eventHex(token, 64)) return std::nullopt;
    constexpr std::string_view format = "domiro.event.read/1";
    const auto doc = decode(eventRecord(runId, digest(token).substr(0, 32) + ".json"));
    if (!doc.is_object() || doc.size() != 5 ||
        doc.at("format").get_ref<const std::string&>() != format ||
        doc.at("runId").get_ref<const std::string&>() != runId) return std::nullopt;
    const auto& permission = doc.at("permission").get_ref<const std::string&>();
    const auto& session = doc.at("session").get_ref<const std::string&>();
    const auto& verifier = doc.at("verifier").get_ref<const std::string&>();
    if (!eventKey(permission) || !eventKey(session) || !eventHex(verifier, 64)) return std::nullopt;
    std::string payload(format);
    for (const auto& part : {token, runId, std::string_view(permission), std::string_view(session)}) {
        payload.push_back('\0');
        payload.append(part);
    }
    const auto expected = digest(payload);
    unsigned difference = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) difference |= static_cast<unsigned char>(expected[i] ^ verifier[i]);
    if (difference) return std::nullopt;
    return event_grants::Scope{permission, session};
}
}
}

std::optional<domiro::event_grants::Scope> domiro::event_grants::verify(std::string_view runId, std::string_view token) noexcept {
    try { return package_verification::verifyEventGrant(runId, token); } catch (...) { return std::nullopt; }
}

namespace domiro::package_verification {
std::optional<ShaderPackage> readShaderPackage(const fs::path& manifest, std::string_view exactManifestBytes) {
    check(exactManifestBytes.size() <= manifestLimit, "shader package manifest exceeds size limit");
    const auto document = decode(exactManifestBytes);
    check(manifest.is_absolute() && manifest.filename() == "app.manifest.json" &&
          same(document, "format", "domiro.app/1"), "invalid shader package manifest");
    const auto shaders = document.find("shaderPrograms");
    if (shaders == document.end()) return std::nullopt;
    check(same(document, "renderScene", "scene.render") &&
          shaders->is_object() && shaders->size() == (shaders->contains("textures") ? 3 : 2) &&
          shaders->contains("sceneSha256") &&
          hexDigest(shaders->at("sceneSha256")) && shaders->contains("programs"),
          "invalid shader package descriptor");
    const auto& names = shaders->at("programs");
    check(names.is_array() && !names.empty() && names.size() <= 16, "shader package requires 1 to 16 programs");
    const ReleaseSnapshot package(manifest, exactManifestBytes);
    const auto& root = package.root;
    ShaderPackage result;
    if(document.contains("cameras")) {
        for(const auto& camera:document.at("cameras"))
            if(camera.contains("postProcess"))
                result.cameraEffects.emplace(camera.at("id").get<std::string>(),camera.at("postProcess").get<std::string>());
        if(!result.cameraEffects.empty()){
            const auto& viewport=document.at("display").at("surfaces").at(0).at("viewport");
            for(const auto& view:document.at("viewports"))
                if(view.at("id")==viewport)result.primaryCamera=view.at("camera").get<std::string>();
            check(!result.primaryCamera.empty(),"no camera for the primary viewport");
        }
    }
    result.scene = file(root / "scene.render", 128 * 1024 * 1024);
    check(shaders->at("sceneSha256") == digest(result.scene), "shader scene SHA-256 mismatch");
    for (const auto& item : names) {
        check(item.is_string(), "invalid shader package program name");
        const auto& name = item.get_ref<const std::string&>();
        constexpr std::string_view prefix = "shader-", suffix = ".dsh";
        const std::string_view leaf(name);
        check(leaf.size() == prefix.size() + 64 + suffix.size() &&
              leaf.substr(0, prefix.size()) == prefix && leaf.substr(leaf.size() - suffix.size()) == suffix,
              "invalid shader package program name");
        const auto sha = leaf.substr(prefix.size(), 64);
        check(sha.find_first_not_of("0123456789abcdef") == std::string_view::npos &&
              !result.programs.count(name), "invalid or duplicate shader program digest");
        auto bytes = file(root / fs::u8path(name), 4 * 1024 * 1024);
        check(!bytes.empty() && digest(bytes) == sha, "shader program SHA-256 mismatch");
        result.programs.emplace(name, std::move(bytes));
    }
    if (const auto textures = shaders->find("textures"); textures != shaders->end()) {
        check(textures->is_array() && !textures->empty() && textures->size() <= 64,
              "shader package requires 1 to 64 declared textures");
        std::size_t remaining = 4096u * 4096u * 4u + 64u * 65536u;
        for (const auto& item : *textures) {
            check(item.is_string(), "invalid shader package texture name");
            const auto& name = item.get_ref<const std::string&>();
            const std::string_view leaf(name);
            constexpr std::string_view prefix = "texture-";
            check(leaf.size() == prefix.size() + 64 + 4 && leaf.substr(0, prefix.size()) == prefix &&
                  leaf.substr(prefix.size() + 64) == ".tga", "invalid shader package texture name");
            const auto sha = leaf.substr(prefix.size(), 64);
            check(sha.find_first_not_of("0123456789abcdef") == std::string_view::npos &&
                  !result.programs.count(name), "invalid or duplicate shader texture digest");
            auto bytes = file(root / fs::u8path(name), std::min<std::size_t>(remaining, 4096u * 4096u * 4u + 65536u));
            check(bytes.size() >= 18 && digest(bytes) == sha, "shader texture SHA-256 mismatch");
            remaining -= bytes.size();
            result.programs.emplace(name, std::move(bytes));
        }
    }
    package.finish(exactManifestBytes);
    return result;
}

std::optional<ShaderPackage> readShaderPackageFile(const fs::path& manifest) {
    check(manifest.is_absolute() && manifest.filename() == "app.manifest.json", "invalid shader package manifest path");
    return readShaderPackage(manifest, file(manifest, manifestLimit));
}
}
