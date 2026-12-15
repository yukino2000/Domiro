#include "host.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <stdexcept>
#include <system_error>

namespace domiro {
namespace {
class Handle {
public:
    explicit Handle(HANDLE handle = nullptr) : handle_(handle) {}
    ~Handle() { if (handle_ && handle_ != INVALID_HANDLE_VALUE) ::CloseHandle(handle_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return handle_; }
private:
    HANDLE handle_;
};

[[noreturn]] void fail(const char* context) {
    throw std::system_error(static_cast<int>(::GetLastError()), std::system_category(), context);
}

class PipeSecurity {
public:
    PipeSecurity() {
        HANDLE rawToken = nullptr;
        if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &rawToken)) fail("open account token");
        Handle token(rawToken);
        DWORD size = 0;
        if (!::GetTokenInformation(token.get(), TokenUser, user_.data(), static_cast<DWORD>(user_.size()), &size))
            fail("read account SID");
        const PSID sid = reinterpret_cast<const TOKEN_USER*>(user_.data())->User.Sid;
        auto* acl = reinterpret_cast<PACL>(acl_.data());
        if (!::InitializeAcl(acl, static_cast<DWORD>(acl_.size()), ACL_REVISION) ||
            !::AddAccessAllowedAce(acl, ACL_REVISION, FILE_ALL_ACCESS, sid) ||
            !::InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
            !::SetSecurityDescriptorOwner(&descriptor_, sid, FALSE) ||
            !::SetSecurityDescriptorDacl(&descriptor_, TRUE, acl, FALSE) ||
            !::SetSecurityDescriptorControl(&descriptor_, SE_DACL_PROTECTED, SE_DACL_PROTECTED))
            fail("create account-only pipe security descriptor");
    }
    SECURITY_ATTRIBUTES attributes() { return {sizeof(SECURITY_ATTRIBUTES), &descriptor_, FALSE}; }
private:
    alignas(TOKEN_USER) std::array<std::byte, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> user_{};
    alignas(ACL) std::array<std::byte, sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE> acl_{};
    SECURITY_DESCRIPTOR descriptor_{};
};

DWORD timeout(Time deadline) {
    const auto remaining = deadline - Clock::now();
    if (remaining <= Clock::duration::zero()) return 0;
    return static_cast<DWORD>(std::chrono::ceil<Ms>(remaining).count());
}

class PipeOperation {
public:
    explicit PipeOperation(HANDLE pipe) : pipe_(pipe), event_(::CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        if (!event_.get()) fail("create pipe I/O event");
    }
    ~PipeOperation() { cancel(); }
    HANDLE pendingEvent() const { return pending_ ? event_.get() : nullptr; }
    void cancel() {
        if (!pending_) return;
        ::CancelIoEx(pipe_, &op_);
        DWORD unused;
        ::GetOverlappedResult(pipe_, &op_, &unused, TRUE);
        pending_ = false;
    }
    template<class Start> IoResult step(Start start) {
        DWORD count = 0;
        if (pending_) {
            if (!::GetOverlappedResult(pipe_, &op_, &count, FALSE)) {
                if (::GetLastError() == ERROR_IO_INCOMPLETE) return {};
                pending_ = false;
                return {0, true};
            }
            pending_ = false;
            return {count, false};
        }
        if (!::ResetEvent(event_.get())) fail("reset pipe I/O event");
        op_ = {};
        op_.hEvent = event_.get();
        if (start(&op_, &count)) return {count, false};
        const auto code = ::GetLastError();
        if (code == ERROR_IO_PENDING) { pending_ = true; return {}; }
        if (code == ERROR_PIPE_CONNECTED) return {0, false};
        return {0, true};
    }
    bool pending() const { return pending_; }
private:
    HANDLE pipe_;
    Handle event_;
    OVERLAPPED op_{};
    bool pending_ = false;
};

class PipeClient final : public Stream {
public:
    PipeClient(Host& host, const std::filesystem::path& endpoint, SECURITY_ATTRIBUTES& security, bool first)
        : host_(host), pipe_(::CreateNamedPipeW(endpoint.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            static_cast<DWORD>(maxClients), 64 * 1024, 64 * 1024, 100, &security)),
          input_(pipe_.get()), output_(pipe_.get()) {
        if (pipe_.get() == INVALID_HANDLE_VALUE) fail("create private named pipe");
    }
    ~PipeClient() override { cancel(); } // Cancel before freeing the buffers owned by Session.
    Session::Step step(Time now) {
        if (!session) {
            auto result = input_.step([&](OVERLAPPED* op, DWORD*) { return ::ConnectNamedPipe(pipe_.get(), op); });
            if (input_.pending()) return Session::Step::pending;
            if (result.closed) { ::DisconnectNamedPipe(pipe_.get()); return Session::Step::again; }
            session.emplace(host_, now);
        }
        const auto result = session->step(*this, now);
        if (result == Session::Step::closed) {
            cancel();
            session.reset();
            ::DisconnectNamedPipe(pipe_.get());
            return Session::Step::again;
        }
        return result;
    }
    void collect(HANDLE*& at) const {
        if (auto handle = input_.pendingEvent()) {
            // A pending read can complete while a write is blocked. Its event
            // is serviced when the write drains, without spinning on the read.
            if (!session || !session->writing() || !output_.pending()) *at++ = handle;
        }
        if (auto handle = output_.pendingEvent()) *at++ = handle;
    }
    IoResult read(char* bytes, std::size_t size) override {
        auto result = input_.step([&](OVERLAPPED* op, DWORD* n) {
            return ::ReadFile(pipe_.get(), bytes, static_cast<DWORD>(size), n, op);
        });
        if (!input_.pending() && !result.count) result.closed = true;
        return result;
    }
    IoResult write(const char* bytes, std::size_t size) override {
        return output_.step([&](OVERLAPPED* op, DWORD* n) {
            return ::WriteFile(pipe_.get(), bytes, static_cast<DWORD>(size), n, op);
        });
    }
    std::optional<Session> session;
private:
    void cancel() { input_.cancel(); output_.cancel(); }
    Host& host_;
    Handle pipe_;
    PipeOperation input_, output_;
};
}

std::optional<Host::ProcessResources> Host::sampleProcessResources() noexcept {
    const auto process = ::GetCurrentProcess();
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!::GetProcessTimes(process, &created, &exited, &kernel, &user)) return std::nullopt;
    PROCESS_MEMORY_COUNTERS memory{};
    memory.cb = sizeof(memory);
    if (!::GetProcessMemoryInfo(process, &memory, memory.cb)) return std::nullopt;
    const auto ticks = [](const FILETIME& time) {
        return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    constexpr auto perMs = 10000U; // FILETIME is in 100 ns units.
    const auto k = ticks(kernel), u = ticks(user);
    const auto cpuMs = k / perMs + u / perMs + (k % perMs + u % perMs) / perMs;
    return ProcessResources{cpuMs, static_cast<std::uint64_t>(memory.WorkingSetSize)};
}

Host::StopSignal::StopSignal(bool autoReset)
    : native(reinterpret_cast<std::intptr_t>(::CreateEventW(nullptr, !autoReset, FALSE, nullptr))) {
    if (!native) fail("create run signal");
}

Host::StopSignal::~StopSignal() { ::CloseHandle(reinterpret_cast<HANDLE>(native)); }

void Host::StopSignal::signal() noexcept { ::SetEvent(reinterpret_cast<HANDLE>(native)); }

int serveTransport(Host& host, const std::filesystem::path& endpoint) {
    constexpr std::wstring_view prefix = L"\\\\.\\pipe\\";
    const std::wstring_view name(endpoint.native());
    if (name.size() <= prefix.size() || name.size() - prefix.size() > 128 ||
        name.substr(0, prefix.size()) != prefix ||
        !std::all_of(name.begin() + prefix.size(), name.end(), [](wchar_t c) {
            return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                   (c >= L'0' && c <= L'9') || c == L'-' || c == L'_' || c == L'.';
        })) throw std::invalid_argument("invalid local named pipe name");
    PipeSecurity security;
    auto attributes = security.attributes();
    std::vector<std::unique_ptr<PipeClient>> clients;
    for (std::size_t i = 0; i < maxClients; ++i)
        clients.push_back(std::make_unique<PipeClient>(host, endpoint, attributes, i == 0));
    host.ready();
    std::optional<Time> shutdown;
    bool requested = false;
    for (;;) {
        const auto now = Clock::now();
        if (!requested && !shutdown && !host.stopRequested()) host.pump(now);
        if (!shutdown && (requested || host.stopRequested())) {
            host.stopActions();
            host.closeLocalPublication();
            shutdown = now + Ms{750};
            for (auto& client : clients) if (client->session) client->session->beginShutdown();
        }
        if (shutdown && (now >= *shutdown || std::none_of(clients.begin(), clients.end(),
                [](const auto& client) { return client->session.has_value(); }))) break;
        auto wake = shutdown ? shutdown : host.nextWake();
        bool again = false;
        HANDLE handles[2 + 2 * maxClients];
        HANDLE* last = handles;
        *last++ = reinterpret_cast<HANDLE>(host.presentationWake_.native);
        if (!shutdown) *last++ = reinterpret_cast<HANDLE>(host.stopSignal_.native);
        for (auto& client : clients) {
            if (shutdown && !client->session) continue;
            const auto result = client->step(now);
            if (!shutdown && (result == Session::Step::stop ||
                    (client->session && client->session->stopping()))) {
                requested = true;
                again = true;
                break;
            }
            if (client->session) {
                const auto due = client->session->nextWake();
                if (due && (!wake || *due < *wake)) wake = due;
            }
            again |= result == Session::Step::again;
            client->collect(last);
        }
        if (again) continue;
        const auto waited = ::WaitForMultipleObjects(static_cast<DWORD>(last - handles), handles,
            FALSE, wake ? timeout(*wake) : INFINITE);
        if (waited == WAIT_FAILED) fail("wait for Run pipe sessions");
    }
    return 0;
}
}
