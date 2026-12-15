#include "host.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <limits>
#include <stdexcept>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <system_error>
#include <time.h>
#include <unistd.h>

namespace domiro {
namespace {
class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {}
    ~Fd() { if (fd_ >= 0) ::close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
private:
    int fd_;
};

[[noreturn]] void fail(const char* context) {
    throw std::system_error(errno, std::generic_category(), context);
}

class BoundPath {
public:
    BoundPath(int directory, const std::string& name) : directory_(directory), name_(name) {}
    ~BoundPath() {
        struct stat current{};
        if (recorded_ && ::fstatat(directory_, name_.c_str(), &current, AT_SYMLINK_NOFOLLOW) == 0 &&
            current.st_dev == identity_.st_dev && current.st_ino == identity_.st_ino && S_ISSOCK(current.st_mode))
            ::unlinkat(directory_, name_.c_str(), 0);
    }
    void record() {
        if (::fstatat(directory_, name_.c_str(), &identity_, AT_SYMLINK_NOFOLLOW) < 0) fail("inspect socket");
        recorded_ = S_ISSOCK(identity_.st_mode);
        if (!recorded_ || identity_.st_uid != ::geteuid())
            throw std::runtime_error("socket is not owned by this account");
        if (::fchmodat(directory_, name_.c_str(), 0600, 0) < 0) fail("restrict socket permissions");
    }
private:
    int directory_;
    const std::string& name_;
    struct stat identity_{};
    bool recorded_ = false;
};

class UnixClient final : public Stream {
public:
    UnixClient(Host& host, int fd, Time now) : socket(fd), session(host, now) {}
    IoResult read(char* bytes, std::size_t size) override {
        return checked(::recv(socket.get(), bytes, size, 0));
    }
    IoResult write(const char* bytes, std::size_t size) override {
        return checked(::send(socket.get(), bytes, size, MSG_NOSIGNAL));
    }
    Fd socket;
    Session session;
private:
    static IoResult checked(ssize_t n) {
        if (n >= 0) return {static_cast<std::size_t>(n), n == 0};
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return {};
        return {0, true};
    }
};
}

std::optional<Host::ProcessResources> Host::sampleProcessResources() noexcept {
    timespec cpu{};
    if (::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) != 0 || cpu.tv_sec < 0 ||
        cpu.tv_nsec < 0 || cpu.tv_nsec >= 1000000000) return std::nullopt;
    const auto seconds = static_cast<std::uint64_t>(cpu.tv_sec);
    const auto millis = static_cast<std::uint64_t>(cpu.tv_nsec) / 1000000;
    if (seconds > (std::numeric_limits<std::uint64_t>::max() - millis) / 1000) return std::nullopt;

    const auto pageBytes = ::sysconf(_SC_PAGESIZE);
    if (pageBytes <= 0) return std::nullopt;
    const Fd file(::open("/proc/self/statm", O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
    if (file.get() < 0) return std::nullopt;
    char data[256];
    ssize_t length;
    do { length = ::read(file.get(), data, sizeof(data)); } while (length < 0 && errno == EINTR);
    if (length <= 0) return std::nullopt;
    const std::string_view statm(data, static_cast<std::size_t>(length));
    // First column is virtual size; the second is current resident pages.
    const auto firstSpace = statm.find(' ');
    if (firstSpace == statm.npos) return std::nullopt;
    const auto start = statm.find_first_not_of(' ', firstSpace);
    if (start == statm.npos) return std::nullopt;
    const auto end = statm.find(' ', start);
    if (end == statm.npos) return std::nullopt;
    std::uint64_t pages = 0;
    const auto parsed = std::from_chars(data + start, data + end, pages);
    const auto bytes = static_cast<std::uint64_t>(pageBytes);
    if (parsed.ec != std::errc{} || parsed.ptr != data + end ||
        pages > std::numeric_limits<std::uint64_t>::max() / bytes) return std::nullopt;
    return ProcessResources{seconds * 1000 + millis, pages * bytes};
}

Host::StopSignal::StopSignal(bool) : native(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {
    if (native < 0) fail("create run signal");
}

Host::StopSignal::~StopSignal() { ::close(static_cast<int>(native)); }

void Host::StopSignal::signal() noexcept {
    const std::uint64_t one = 1;
    while (::write(static_cast<int>(native), &one, sizeof(one)) < 0 && errno == EINTR) {}
}

int serveTransport(Host& host, const std::filesystem::path& endpoint) {
    sockaddr_un address{};
    const auto leaf = endpoint.filename().native();
    if (!endpoint.is_absolute() || endpoint.native().size() >= sizeof(address.sun_path) ||
        leaf.empty() || leaf == "." || leaf == "..") throw std::invalid_argument("invalid Unix socket path");
    Fd directory(::open(endpoint.parent_path().c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW));
    if (directory.get() < 0) fail("open endpoint directory");
    struct stat directoryInfo{};
    if (::fstat(directory.get(), &directoryInfo) < 0) fail("inspect endpoint directory");
    const auto owner = ::geteuid();
    if (directoryInfo.st_uid != owner || (directoryInfo.st_mode & 0777) != 0700)
        throw std::runtime_error("endpoint directory must belong to the current account and have mode 0700");
    // Bind through the checked parent without changing process-wide cwd or umask.
    const auto bindPath = "/proc/self/fd/" + std::to_string(directory.get()) + "/" + leaf;
    if (bindPath.size() >= sizeof(address.sun_path)) throw std::invalid_argument("Unix socket filename is too long");
    Fd listener(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (listener.get() < 0) fail("create Unix socket");
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, bindPath.c_str(), bindPath.size() + 1);
    BoundPath bound(directory.get(), leaf);
    if (::bind(listener.get(), reinterpret_cast<sockaddr*>(&address),
               static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + bindPath.size() + 1)) < 0)
        fail("bind Unix socket");
    bound.record();
    if (::listen(listener.get(), 16) < 0) fail("listen on Unix socket");
    host.ready();
    const int stopFd = static_cast<int>(host.stopSignal_.native);
    const int wakeFd = static_cast<int>(host.presentationWake_.native);
    std::vector<std::unique_ptr<UnixClient>> clients;
    std::optional<Time> shutdown;
    bool requested = false;
    for (;;) {
        const auto now = Clock::now();
        if (!requested && !shutdown && !host.stopRequested()) host.pump(now);
        if (!shutdown && (requested || host.stopRequested())) {
            host.stopActions();
            host.closeLocalPublication();
            shutdown = now + Ms{750};
            for (auto& client : clients) client->session.beginShutdown();
        }
        if (shutdown && (now >= *shutdown || clients.empty())) break;
        auto wake = shutdown ? shutdown : host.nextWake();
        bool again = false;
        std::array<pollfd, maxClients + 3> pollers{{
            {shutdown ? -1 : stopFd, POLLIN, 0}, {wakeFd, POLLIN, 0}, {-1, POLLIN, 0}
        }};
        std::size_t count = 3;
        for (auto it = clients.begin(); it != clients.end();) {
            auto* client = it->get();
            const auto result = client->session.step(*client, now);
            if (!shutdown && (result == Session::Step::stop || client->session.stopping())) {
                requested = true;
                break;
            }
            if (result == Session::Step::closed) { it = clients.erase(it); continue; }
            const auto due = client->session.nextWake();
            if (due && (!wake || *due < *wake)) wake = due;
            const auto flags = static_cast<short>(client->session.writing() ? POLLOUT : POLLIN);
            pollers[count++] = {client->socket.get(), flags, 0};
            again |= result == Session::Step::again;
            ++it;
        }
        if (requested && !shutdown) continue;
        if (!shutdown && clients.size() < maxClients) pollers[2].fd = listener.get();
        const auto remaining = wake ? std::chrono::ceil<Ms>(*wake - Clock::now()).count() : 0;
        const int wait = again ? 0 : !wake ? -1 : static_cast<int>(std::clamp<std::int64_t>(remaining, 0, INT32_MAX));
        if (::poll(pollers.data(), count, wait) < 0) {
            if (errno == EINTR) continue;
            fail("wait for Run Unix socket sessions");
        }
        if (pollers[0].revents) continue;
        if (pollers[1].revents) {
            std::uint64_t value;
            const auto n = ::read(wakeFd, &value, sizeof(value));
            if (n < 0 && errno != EAGAIN && errno != EINTR) fail("read run work signal");
        }
        if (!(pollers[2].revents & POLLIN)) continue;
        const int fd = ::accept4(listener.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            fail("accept Unix client");
        }
        auto client = std::make_unique<UnixClient>(host, fd, Clock::now());
        struct ucred peer{};
        socklen_t size = sizeof(peer);
        if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 &&
            size == sizeof(peer) && peer.uid == owner) clients.push_back(std::move(client));
    }
    return 0;
}
}
