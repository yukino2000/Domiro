#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string_view>
#endif
#include <cstddef>
#include <cstdint>
#include <string>

namespace osr {
#ifdef __linux__
using LONG = std::int32_t;
static_assert(__atomic_always_lock_free(sizeof(LONG), nullptr));
#endif
constexpr LONG commandSlots = 256, eventSlots = 32;
constexpr unsigned maxPayload = 4096;
constexpr unsigned maxSide = 4096;
constexpr unsigned protocol = 0x44534F33;

struct Input {
  enum Type : unsigned { Focus, Pointer, Key, Ime } type;
  unsigned kind, key, flags, button, vk, repeat;
  int x, y, dx, dy, start, end;
#ifdef _WIN32
  wchar_t text[256];
#else
  char16_t text[256];
  unsigned native; // XKB hardware keycode.
#endif
};
struct ViewDescription {
  std::uint64_t archive;
  unsigned archiveBytes, width, height, network;
  char entry[1024];
  char identity[320];
};
struct Command {
  enum Type : unsigned { Open, Deliver } type;
  std::uint64_t view;
  union { ViewDescription description; Input input; };
};
// One producer (the ABI owner thread), one consumer (the CEF UI thread).
// All view inputs share the queue so focus transfers retain their order.
struct Control {
  unsigned version;
#ifdef _WIN32
  DWORD owner;
#else
  pid_t owner;
#endif
  volatile LONG stop, read, write;
  Command commands[commandSlots];
};
struct Packet { unsigned size; char json[maxPayload]; };
struct Shared {
  volatile LONG closed, cursor, fail, frame, guard;
  volatile LONG first, last;
  Packet events[eventSlots];
};
#ifdef _WIN32
inline void store(volatile LONG& field, LONG value) { InterlockedExchange(&field, value); }
inline void increment(volatile LONG& field) { InterlockedIncrement(&field); }
inline LONG load(volatile LONG& value) { return InterlockedCompareExchange(&value, 0, 0); }
inline bool enter(Shared& page) { return InterlockedCompareExchange(&page.guard, 1, 0) == 0; }
#else
inline void store(volatile LONG& field, LONG value) { __atomic_store_n(&field, value, __ATOMIC_RELEASE); }
inline void increment(volatile LONG& field) { __atomic_add_fetch(&field, 1, __ATOMIC_RELEASE); }
inline LONG load(volatile LONG& field) { return __atomic_load_n(&field, __ATOMIC_ACQUIRE); }
inline bool enter(Shared& page) {
  LONG unlocked = 0;
  return __atomic_compare_exchange_n(&page.guard, &unlocked, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
#endif
inline void leave(Shared& page) { store(page.guard, 0); }
inline std::size_t pixelBytes(unsigned w, unsigned h) { return std::size_t{4} * w * h; }
inline unsigned char* pixels(Shared* page) { return reinterpret_cast<unsigned char*>(page + 1); }
inline std::wstring objectName(const std::wstring& session, wchar_t type, std::uint64_t id) {
  return session + L'-' + type + std::to_wstring(id);
}

#ifdef __linux__
// Only names generated from the private mkdtemp directory cross the command
// line. Validate before narrowing: neither path accepts arbitrary UTF-8.
inline bool privateDirectory(const std::wstring& name) {
  struct stat st{};
  return ::lstat(std::string(name.begin(), name.end()).c_str(), &st) == 0 &&
         S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 0777) == 0700;
}
inline bool validProfile(const std::wstring& id, const std::wstring& work) {
  constexpr std::wstring_view prefix = L"/tmp/domiro-cef-";
  constexpr auto size = prefix.size() + 6;
  if (!id.starts_with(prefix) || id.size() != size + 8 || !id.ends_with(L"/control")) return false;
  for (const auto c : std::wstring_view(id).substr(prefix.size(), 6))
    if (!(c >= L'a' && c <= L'z') && !(c >= L'A' && c <= L'Z') && !(c >= L'0' && c <= L'9')) return false;
  const auto dir = id.substr(0, size);
  return work == dir + L"/profile" && privateDirectory(dir) && privateDirectory(work);
}
#endif

class Mapping {
 public:
  Mapping() = default;
  Mapping(const Mapping&) = delete;
  Mapping& operator=(const Mapping&) = delete;
  ~Mapping() { close(); }

  template<class T> T* data() const { return static_cast<T*>(address_); }
#ifdef _WIN32
  bool create(const std::wstring& name, std::size_t bytes) {
    if (!bytes || bytes > UINT32_MAX) return false;
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                  0, static_cast<DWORD>(bytes), name.c_str());
    if (!mapping_ || GetLastError() == ERROR_ALREADY_EXISTS) { close(); return false; }
    return map(FILE_MAP_WRITE, bytes);
  }
  bool open(const std::wstring& name, std::size_t bytes, bool writable) {
    const DWORD access = writable ? FILE_MAP_WRITE : FILE_MAP_READ;
    mapping_ = OpenFileMappingW(access, FALSE, name.c_str());
    return mapping_ && map(access, bytes);
  }
  // Keep the section handle, but drop producer write access after packing.
  bool seal(std::size_t bytes) {
    UnmapViewOfFile(address_);
    return map(FILE_MAP_READ, bytes);
  }
 private:
  bool map(DWORD access, std::size_t bytes) {
    address_ = MapViewOfFile(mapping_, access, 0, 0, bytes);
    if (!address_) { close(); return false; }
    return true;
  }
  void close() {
    if (address_) UnmapViewOfFile(address_);
    if (mapping_) CloseHandle(mapping_);
    address_ = nullptr;
    mapping_ = nullptr;
  }
  HANDLE mapping_{};
#else
  bool create(const std::wstring& name, std::size_t bytes) {
    return map(name, bytes, true, true);
  }
  bool open(const std::wstring& name, std::size_t bytes, bool writable) {
    return map(name, bytes, writable, false);
  }
  bool seal(std::size_t bytes) {
    return address_ && bytes == bytes_ && ::mprotect(address_, bytes_, PROT_READ) == 0;
  }
 private:
  bool map(const std::wstring& name, std::size_t bytes, bool writable, bool create) {
    if (!bytes || bytes > UINT32_MAX || name.empty() || name.front() != L'/') return false;
    std::string path(name.begin(), name.end());
    const auto slash = path.rfind('/');
    owned_ = path.substr(slash + 1);
    path.resize(slash);
    const int dir = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return false;
    struct stat st{};
    if (::fstat(dir, &st) || st.st_uid != ::geteuid() || (st.st_mode & 0777) != 0700) {
      ::close(dir);
      return false;
    }
    const int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | (writable ? O_RDWR : O_RDONLY) |
                      (create ? O_CREAT | O_EXCL : 0);
    const int fd = ::openat(dir, owned_.c_str(), flags, 0600);
    if (fd < 0) { ::close(dir); return false; }
    // A view can outlive stop(). Never unlink by a stale absolute path.
    if (create) directory_ = dir;
    else ::close(dir);
    // Reserve backing space up front. With sparse files an out-of-space
    // condition during a later pixel write could otherwise deliver SIGBUS.
    int error = 0;
    if (create) {
      do { error = ::posix_fallocate(fd, 0, static_cast<off_t>(bytes)); } while (error == EINTR);
    }
    void* ptr = MAP_FAILED;
    if (!error && ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
        st.st_uid == ::geteuid() && (st.st_mode & 0777) == 0600 && st.st_size == static_cast<off_t>(bytes))
      ptr = ::mmap(nullptr, bytes, PROT_READ | (writable ? PROT_WRITE : 0), MAP_SHARED, fd, 0);
    ::close(fd);
    if (ptr == MAP_FAILED) return false;
    address_ = ptr;
    bytes_ = bytes;
    return true;
  }
  void close() {
    if (address_) ::munmap(address_, bytes_);
    if (directory_ >= 0) {
      ::unlinkat(directory_, owned_.c_str(), 0);
      ::close(directory_);
    }
  }
  std::string owned_;
  int directory_{-1};
  std::size_t bytes_{};
#endif
  void* address_{};
};
} // namespace osr
