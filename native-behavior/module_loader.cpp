#include "module_internal.hpp"

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace domiro::native_frame {
namespace {
constexpr std::size_t max_image_bytes = 64 * 1024 * 1024;

#if defined(_WIN32)
void win_fail(const char* operation) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
}

struct File {
    explicit File(HANDLE value) : handle(value) {}
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    File(File&& other) noexcept : handle(std::exchange(other.handle, INVALID_HANDLE_VALUE)) {}
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    HANDLE handle;
};

File open_pinned(const std::filesystem::path& path, bool directory) {
    const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0);
    File file(CreateFileW(path.c_str(), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ,
                         directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ,
                         nullptr, OPEN_EXISTING, flags, nullptr));
    if (file.handle == INVALID_HANDLE_VALUE) win_fail("pin native frame image path");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.handle, &info)) win_fail("inspect native frame image path");
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory) {
        throw std::runtime_error("native frame image path is not a regular non-reparse path");
    }
    return file;
}

DomiroFrameQueryFn open_image(detail::LoadedModule& module, const std::filesystem::path& path,
                              const VerifyImage& verify) {
    const auto root = path.root_name().native();
    if (root.size() != 2 || root[1] != L':') throw std::runtime_error("native frame image must be on a local drive path");
    std::vector<File> directories;
    auto directory = path.root_path();
    directories.push_back(open_pinned(directory, true));
    for (const auto& component : path.relative_path().parent_path()) {
        directory /= component;
        directories.push_back(open_pinned(directory, true));
    }
    const auto file = open_pinned(path, false);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.handle, &size)) win_fail("measure native frame image");
    if (size.QuadPart <= 0 || static_cast<unsigned long long>(size.QuadPart) > max_image_bytes) {
        throw std::runtime_error("native frame image size is out of range");
    }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    if (!ReadFile(file.handle, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) {
        win_fail("read native frame image");
    }
    if (read != bytes.size() || !verify(path, bytes.data(), bytes.size())) {
        throw std::runtime_error("native frame image verification rejected");
    }
    const auto library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) win_fail("load verified native frame image");
    module.library = library;
    const auto symbol = GetProcAddress(library, DOMIRO_FRAME_ENTRY);
    DomiroFrameQueryFn query = nullptr;
    static_assert(sizeof(query) == sizeof(symbol));
    std::memcpy(&query, &symbol, sizeof(query));
    return query;
}
#elif defined(__linux__)
DomiroFrameQueryFn open_image(detail::LoadedModule& module, const std::filesystem::path& path,
                              const VerifyImage& verify) {
    struct Input {
        int fd;
        ~Input() { if (fd >= 0) ::close(fd); }
    } file{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (file.fd < 0) throw std::system_error(errno, std::generic_category(), "open native frame image");
    struct stat file_info {};
    if (::fstat(file.fd, &file_info) < 0) {
        throw std::system_error(errno, std::generic_category(), "inspect native frame image");
    }
    if (!S_ISREG(file_info.st_mode) || file_info.st_size <= 0 ||
        static_cast<unsigned long long>(file_info.st_size) > max_image_bytes) {
        throw std::runtime_error("native frame image type or size is out of range");
    }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(file_info.st_size));
    for (std::size_t offset = 0; offset < bytes.size();) {
        const auto count = ::read(file.fd, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw std::system_error(count == 0 ? EIO : errno, std::generic_category(), "read native frame image");
        offset += static_cast<std::size_t>(count);
    }
    unsigned char extra;
    ssize_t count;
    do { count = ::read(file.fd, &extra, 1); } while (count < 0 && errno == EINTR);
    if (count != 0 || !verify(path, bytes.data(), bytes.size())) {
        throw std::runtime_error("native frame image verification rejected");
    }
    module.image = static_cast<int>(::syscall(SYS_memfd_create, "domiro-native-frame", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    if (module.image < 0) throw std::system_error(errno, std::generic_category(), "create native frame image");
    for (std::size_t offset = 0; offset < bytes.size();) {
        const auto count = ::write(module.image, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw std::system_error(count == 0 ? EIO : errno, std::generic_category(), "write native frame image");
        offset += static_cast<std::size_t>(count);
    }
    if (::fcntl(module.image, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) < 0) {
        throw std::system_error(errno, std::generic_category(), "seal native frame image");
    }
    const auto pinned = "/proc/self/fd/" + std::to_string(module.image);
    module.library = ::dlopen(pinned.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!module.library) throw std::runtime_error(std::string("load verified native frame image: ") + ::dlerror());
    return reinterpret_cast<DomiroFrameQueryFn>(::dlsym(module.library, DOMIRO_FRAME_ENTRY));
}
#endif
} // namespace

namespace detail {
LoadedModule::~LoadedModule() {
#if defined(_WIN32)
    if (library) FreeLibrary(static_cast<HMODULE>(library));
#elif defined(__linux__)
    if (library) ::dlclose(library);
    if (image >= 0) ::close(image);
#endif
}
} // namespace detail

Module load_module(const std::filesystem::path& path, const VerifyImage& verify) {
    if (!verify) throw std::runtime_error("native frame module requires path and image verification");
    if (!path.is_absolute() || path != std::filesystem::canonical(path) || !std::filesystem::is_regular_file(path)) {
        throw std::runtime_error("native frame module requires an absolute canonical regular file path");
    }
#if defined(_WIN32) || defined(__linux__)
    auto module = std::make_shared<detail::LoadedModule>();
    const auto query = open_image(*module, path, verify);
    if (!query) throw std::runtime_error("native frame module entry point is missing");
    const DomiroFrameModuleApi* api = nullptr;
    auto requested = DOMIRO_FRAME_ABI_VERSION;
    try {
        api = query(requested);
        if (!api) {
            requested = DOMIRO_FRAME_PROPERTY_ABI_VERSION;
            api = query(requested);
        }
        if (!api) {
            requested = DOMIRO_FRAME_LEGACY_ABI_VERSION;
            api = query(requested);
        }
    }
    catch (...) { throw std::runtime_error("native frame query crossed the C ABI with an exception"); }
    if (!api || api->abi_version != requested || api->struct_size != sizeof(DomiroFrameModuleApi) ||
        !api->create || !api->fixed_update || !api->destroy) {
        throw std::runtime_error("native frame module ABI is incompatible");
    }
    module->api = *api;
    return module;
#else
    throw std::runtime_error("native frame module loading is unsupported on this platform");
#endif
}
} // namespace domiro::native_frame
