// SPDX-License-Identifier: MIT
#include <gtk/gtk.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace domiro::player {
namespace {
namespace fs = std::filesystem;

class Fd {
public:
    explicit Fd(int value = -1) : value_(value) {}
    ~Fd() { if (value_ >= 0) ::close(value_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value_(std::exchange(other.value_, -1)) {}
    Fd& operator=(Fd&& other) noexcept { std::swap(value_, other.value_); return *this; }
    int get() const { return value_; }
    explicit operator bool() const { return value_ >= 0; }
private:
    int value_;
};

[[noreturn]] void file_error(const char* operation) {
    const auto error = errno;
    throw std::system_error(error, std::generic_category(), operation);
}

fs::path autostart_dir() {
    if (const auto* config = g_getenv("XDG_CONFIG_HOME"); config && fs::path(config).is_absolute())
        return fs::path(config) / "autostart";
    const char* home = g_get_home_dir();
    if (!home || !fs::path(home).is_absolute()) throw std::runtime_error("无法确定用户配置目录。");
    return fs::path(home) / ".config" / "autostart";
}

// Walk using descriptors, including the XDG configuration path itself. Do not
// follow links or create anything while presenting the initial read-only dialog.
Fd open_autostart(const fs::path& path, bool create) {
    constexpr auto flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    const auto relative = path.relative_path();
    if (std::any_of(relative.begin(), relative.end(), [](const auto& part) { return part == ".."; }))
        throw std::runtime_error("自动启动目录不得包含上级路径（..）。");
    Fd directory(::open("/", flags));
    if (!directory) file_error("无法打开配置目录的根路径");
    for (const auto& part : relative) {
        if (part.empty() || part == ".") continue;
        auto fd = ::openat(directory.get(), part.c_str(), flags);
        if (fd < 0 && errno == ENOENT) {
            if (!create) return Fd{};
            if (::mkdirat(directory.get(), part.c_str(), 0700) && errno != EEXIST)
                file_error("无法创建自动启动目录");
            fd = ::openat(directory.get(), part.c_str(), flags);
        }
        if (fd < 0) file_error("无法打开自动启动目录（不跟随链接）");
        directory = Fd(fd);
    }
    struct stat state{};
    if (::fstat(directory.get(), &state)) file_error("无法检查自动启动目录");
    if (state.st_uid != ::geteuid() || (state.st_mode & (S_IWGRP | S_IWOTH)))
        throw std::runtime_error("拒绝修改不属于当前用户或可被其他用户写入的自动启动目录。");
    return directory;
}

std::string quote_exec(const fs::path& path, bool executable) {
    const auto& bytes = path.native();
    if (!path.is_absolute() || !g_utf8_validate(bytes.data(), bytes.size(), nullptr) ||
        std::any_of(bytes.begin(), bytes.end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
        (executable && bytes.find('=') != std::string::npos))
        throw std::runtime_error("此路径无法安全写入桌面启动条目。");
    std::string out;
    out.reserve(bytes.size() + 2);
    out += '"';
    for (const char c : bytes) {
        if (c == '%') out += '%';
        if (c == '\\' || c == '"' || c == '$' || c == '`') out += '\\';
        out += c;
    }
    out += '"';
    return out;
}

std::string desktop_entry(const fs::path& player, const fs::path& manifest, const std::string& key,
                          const std::string& projectId) {
    const auto exec = quote_exec(player, true) + " --standalone " + quote_exec(manifest, false) + " --login-project " + key;
    const std::unique_ptr<GKeyFile, decltype(&g_key_file_unref)> entry(g_key_file_new(), g_key_file_unref);
    constexpr auto group = "Desktop Entry";
    const auto name = "Domiro — " + projectId;
    g_key_file_set_string(entry.get(), group, "Type", "Application");
    g_key_file_set_string(entry.get(), group, "Name", name.c_str());
    g_key_file_set_string(entry.get(), group, "Comment", "登录桌面后启动此独立应用");
    g_key_file_set_boolean(entry.get(), group, "Hidden", FALSE);
    g_key_file_set_boolean(entry.get(), group, "Terminal", FALSE);
    // KeyFile handles the outer string escape after the Exec argument escaping.
    g_key_file_set_string(entry.get(), group, "Exec", exec.c_str());
    gsize length = 0;
    const std::unique_ptr<gchar, decltype(&g_free)> data(g_key_file_to_data(entry.get(), &length, nullptr), g_free);
    return {data.get(), length};
}

enum class EntryState { Missing, Owned, Conflict };
struct Entry {
    EntryState state = EntryState::Missing;
    struct stat identity{};
};

bool own_regular(const struct stat& entry) {
    return S_ISREG(entry.st_mode) && entry.st_uid == ::geteuid() && entry.st_nlink == 1;
}

Entry inspect(int directory, const std::string& name, std::string_view expected) {
    if (directory < 0) return {};
    struct stat before{};
    if (::fstatat(directory, name.c_str(), &before, AT_SYMLINK_NOFOLLOW)) {
        if (errno == ENOENT) return {};
        file_error("无法检查自动启动条目");
    }
    if (!own_regular(before) || before.st_size != static_cast<off_t>(expected.size())) return {EntryState::Conflict};
    Fd file(::openat(directory, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file) {
        if (errno == ENOENT || errno == ELOOP) return {EntryState::Conflict};
        file_error("无法读取自动启动条目");
    }
    struct stat opened{};
    if (::fstat(file.get(), &opened)) file_error("无法检查已打开的自动启动条目");
    if (!own_regular(opened) || before.st_ino != opened.st_ino || before.st_dev != opened.st_dev)
        return {EntryState::Conflict};
    for (;;) {
        char bytes[1024];
        const auto count = ::read(file.get(), bytes, sizeof(bytes));
        if (count < 0) {
            if (errno == EINTR) continue;
            file_error("无法读取自动启动条目");
        }
        if (!count) return {expected.empty() ? EntryState::Owned : EntryState::Conflict, opened};
        if (!expected.starts_with(std::string_view(bytes, count))) return {EntryState::Conflict};
        expected.remove_prefix(count);
    }
}

[[noreturn]] void conflict() { throw std::runtime_error("同名条目已存在，但不属于此应用；未修改。 "); }

void enable(int directory, const std::string& name, std::string_view contents) {
    const std::unique_ptr<gchar, decltype(&g_free)> uuid(g_uuid_string_random(), g_free);
    const std::string temp = std::string(".domiro-autostart-") + uuid.get();
    Fd file(::openat(directory, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!file) file_error("无法创建临时启动条目");
    struct Cleanup {
        int directory; const char* path;
        ~Cleanup() { ::unlinkat(directory, path, 0); }
    } cleanup{directory, temp.c_str()};
    auto pending = contents;
    while (!pending.empty()) {
        const auto count = ::write(file.get(), pending.data(), pending.size());
        if (count <= 0) {
            if (count < 0 && errno == EINTR) continue;
            if (count == 0) errno = EIO;
            file_error("无法写入启动条目");
        }
        pending.remove_prefix(count);
    }
    if (::fsync(file.get())) file_error("无法保存启动条目");
    // Publish completed bytes atomically; linkat never replaces a destination.
    if (::linkat(directory, temp.c_str(), directory, name.c_str(), 0)) {
        if (errno != EEXIST) file_error("无法登记启动条目");
        if (inspect(directory, name, contents).state != EntryState::Owned) conflict();
    }
}

void set_enabled(const fs::path& path, const std::string& name, const std::string& contents, bool desired) {
    const auto directory = open_autostart(path, desired);
    const auto current = inspect(directory.get(), name, contents);
    if (current.state == EntryState::Conflict) conflict();
    if (desired && current.state == EntryState::Missing) enable(directory.get(), name, contents);
    if (!desired && current.state == EntryState::Owned) {
        struct stat now{};
        if (::fstatat(directory.get(), name.c_str(), &now, AT_SYMLINK_NOFOLLOW)) {
            if (errno == ENOENT) return;
            file_error("无法重新检查启动条目");
        }
        if (!own_regular(now) || now.st_dev != current.identity.st_dev || now.st_ino != current.identity.st_ino)
            conflict();
        if (::unlinkat(directory.get(), name.c_str(), 0) && errno != ENOENT) file_error("无法移除启动条目");
    }
}

std::string display_path(const fs::path& path) {
    const std::unique_ptr<gchar, decltype(&g_free)> name(g_filename_display_name(path.c_str()), g_free);
    return name.get();
}

void notice(GtkMessageType type, const char* title, const char* message) {
    auto* widget = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, type, GTK_BUTTONS_CLOSE, "%s", title);
    gtk_window_set_title(GTK_WINDOW(widget), "Domiro 登录启动");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(widget), "%s", message);
    gtk_dialog_run(GTK_DIALOG(widget));
    gtk_widget_destroy(widget);
}
} // namespace

void showLoginStartupSettings(const fs::path& player, const fs::path& manifest, const std::string& key,
                              const std::string& projectId) {
    if (!gtk_init_check(nullptr, nullptr)) throw std::runtime_error("GTK display unavailable for login startup settings");
    try {
        if (!key.starts_with("Domiro-") || key.size() != 39 ||
            !std::all_of(key.begin() + 7, key.end(), [](unsigned char c) { return g_ascii_isxdigit(c); }))
            throw std::invalid_argument("无效的应用启动标识。");
        const auto directory = autostart_dir();
        const auto name = key + ".desktop";
        const auto contents = desktop_entry(player, manifest, key, projectId);
        const auto fd = open_autostart(directory, false);
        const auto state = inspect(fd.get(), name, contents).state;
        const auto target = display_path(directory / name);
        if (state == EntryState::Conflict) {
            notice(GTK_MESSAGE_WARNING, "启动条目冲突", ("项目 " + projectId +
                " 的启动项已被占用，不会重复添加或覆盖。若已从另一份成品开启，请先在那里关闭。\n\n" + target).c_str());
            return;
        }
        const bool active = state == EntryState::Owned;
        auto* widget = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
            "%s", active ? "登录启动已开启" : "登录启动未开启");
        gtk_window_set_title(GTK_WINDOW(widget), "Domiro 登录启动");
        const auto details = std::string(active ? "关闭后，Domiro 不再为此应用登记登录启动。" :
            "开启后，桌面环境将在下次登录时尝试启动此独立应用。") +
            "\n只更改此项目的登录启动设置，不启动代理。\n\n项目 ID：" + projectId +
            "\n应用：" + display_path(manifest) + "\n启动条目：" + target;
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(widget), "%s", details.c_str());
        auto* dialog = GTK_DIALOG(widget);
        gtk_dialog_add_button(dialog, "取消", GTK_RESPONSE_CANCEL);
        gtk_dialog_add_button(dialog, active ? "确认关闭" : "确认开启", GTK_RESPONSE_ACCEPT);
        gtk_dialog_set_default_response(dialog, GTK_RESPONSE_CANCEL);
        const auto response = gtk_dialog_run(dialog);
        gtk_widget_destroy(widget);
        if (response != GTK_RESPONSE_ACCEPT) return;
        set_enabled(directory, name, contents, !active);
        notice(GTK_MESSAGE_INFO, active ? "已关闭此应用的登录启动" : "已开启此应用的登录启动", target.c_str());
    } catch (const std::exception& error) {
        const std::unique_ptr<gchar, decltype(&g_free)> message(g_utf8_make_valid(error.what(), -1), g_free);
        notice(GTK_MESSAGE_ERROR, "无法更改登录启动设置", message.get());
    }
}
} // namespace domiro::player
