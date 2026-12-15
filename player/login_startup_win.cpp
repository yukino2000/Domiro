// SPDX-License-Identifier: MIT
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace domiro::player {
namespace {

using Microsoft::WRL::ComPtr;
using Path = std::filesystem::path;
constexpr wchar_t title[] = L"Domiro 桌宠 · 登录启动";
constexpr wchar_t description[] = L"Domiro 独立桌宠（当前用户登录启动）";
constexpr DWORD maxShortcutBytes = 1024 * 1024;

struct Error { const wchar_t* text; };
void require(bool ok, const wchar_t* text) { if (!ok) throw Error{text}; }

struct Apartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};
struct Handle {
    const HANDLE value;
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle() { if (*this) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};
struct ComFree { void operator()(void* p) const noexcept { CoTaskMemFree(p); } };

bool validKey(const std::string& key) {
    return key.size() == 39 && key.compare(0, 7, "Domiro-") == 0 &&
        std::all_of(key.begin() + 7, key.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
}

struct Shortcut {
    const Path& player;
    const Path& manifest;
    Path path;
    std::wstring arguments;
    Shortcut(const Path& directory, const Path& exe, const Path& app, const std::string& key)
        : player(exe), manifest(app) {
        require(validKey(key) && directory.is_absolute() && exe.is_absolute() && app.is_absolute() &&
                exe.parent_path() == app.parent_path() && app.filename() == L"app.manifest.json" &&
                app.native().find(L'"') == std::wstring::npos,
            L"启动目录、桌宠路径或快捷方式标识无效。");
        path = directory / (std::wstring(key.begin(), key.end()) + L".lnk");
        arguments = L"--standalone \"" + app.native() + L"\" --login-project " + std::wstring(key.begin(), key.end());
    }
};

ComPtr<IShellLinkW> shellLink() {
    ComPtr<IShellLinkW> link;
    require(SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))),
        L"无法使用 Windows 快捷方式服务。");
    return link;
}
ComPtr<IStream> memoryStream() {
    ComPtr<IStream> stream;
    require(SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)), L"无法处理快捷方式数据。");
    return stream;
}
struct StreamBytes {
    HGLOBAL memory = nullptr;
    void* data = nullptr;
    explicit StreamBytes(IStream& stream) {
        require(SUCCEEDED(GetHGlobalFromStream(&stream, &memory)), L"无法访问快捷方式数据。");
        data = GlobalLock(memory);
        require(data != nullptr, L"无法访问快捷方式数据。");
    }
    ~StreamBytes() { GlobalUnlock(memory); }
    StreamBytes(const StreamBytes&) = delete;
    StreamBytes& operator=(const StreamBytes&) = delete;
};

// Compare the raw path and original argument string; never Resolve a foreign
// shortcut. The PIDL must identify the same executable, with no advertised or
// environment-backed alternate target.
bool matches(IShellLinkW& link, const Shortcut& expected) {
    constexpr std::size_t capacity = 32768;
    std::vector<wchar_t> buffer(capacity);
    int show = 0;
    const auto text = [&] {
        return std::wstring_view(buffer.data(), std::find(buffer.begin(), buffer.end(), L'\0') - buffer.begin());
    };
    const auto samePath = [&](const std::wstring& requested) {
        const auto separator = [](wchar_t c) { return c == L'/' || c == L'\\'; };
        const auto actual = text();
        return std::equal(actual.begin(), actual.end(), requested.begin(), requested.end(),
            [&](wchar_t a, wchar_t b) { return a == b || (separator(a) && separator(b)); });
    };
    if (link.GetPath(buffer.data(), int(buffer.size()), nullptr, SLGP_RAWPATH) != S_OK ||
        !samePath(expected.player.native()) ||
        link.GetArguments(buffer.data(), int(buffer.size())) != S_OK || expected.arguments != text() ||
        link.GetWorkingDirectory(buffer.data(), int(buffer.size())) != S_OK ||
        !samePath(expected.player.parent_path().native()) ||
        link.GetShowCmd(&show) != S_OK || show != SW_SHOWNORMAL) return false;
    ComPtr<IShellLinkDataList> list;
    DWORD flags = 0;
    if (FAILED(link.QueryInterface(IID_PPV_ARGS(&list))) || FAILED(list->GetFlags(&flags)) ||
        (flags & (SLDF_HAS_DARWINID | SLDF_HAS_EXP_SZ | SLDF_RUNAS_USER))) return false;
    PIDLIST_ABSOLUTE raw = nullptr;
    const auto result = link.GetIDList(&raw);
    const std::unique_ptr<void, ComFree> item(raw);
    return result == S_OK && raw && SHGetPathFromIDListEx(raw, buffer.data(), DWORD(buffer.size()), GPFIDL_DEFAULT) &&
        samePath(expected.player.native());
}

enum class State { absent, owned, conflict };
State inspect(const Handle& file, const Shortcut& expected) {
    if (!file) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) return State::absent;
        throw Error{L"无法检查登录启动快捷方式。"};
    }
    BY_HANDLE_FILE_INFORMATION info{};
    require(GetFileInformationByHandle(file.value, &info) != FALSE, L"无法检查登录启动快捷方式。");
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) || info.nNumberOfLinks != 1 ||
        info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > maxShortcutBytes) return State::conflict;
    auto stream = memoryStream();
    ULARGE_INTEGER size{};
    size.LowPart = info.nFileSizeLow;
    require(SUCCEEDED(stream->SetSize(size)), L"无法读取登录启动快捷方式。");
    {
        const StreamBytes bytes(*stream.Get());
        DWORD read = 0;
        require(ReadFile(file.value, bytes.data, size.LowPart, &read, nullptr) && read == size.LowPart,
            L"无法读取登录启动快捷方式。");
    }
    auto link = shellLink();
    ComPtr<IPersistStream> persistence;
    require(SUCCEEDED(link.As(&persistence)), L"无法使用 Windows 快捷方式服务。");
    return SUCCEEDED(persistence->Load(stream.Get())) && matches(*link.Get(), expected) ? State::owned : State::conflict;
}

HANDLE openEntry(const Path& path, bool removal = false) {
    return CreateFileW(path.c_str(), GENERIC_READ | (removal ? DELETE : 0), FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}

void removeOpened(const Handle& file) {
    FILE_DISPOSITION_INFO disposition{TRUE};
    require(SetFileInformationByHandle(file.value, FileDispositionInfo, &disposition, sizeof(disposition)) != FALSE,
        L"无法移除登录启动快捷方式。");
}

// A failed creation must not leave a partial or accidentally runnable entry
// in Startup. Write in a unique subdirectory, then publish by handle without
// replacing any destination (including one that appeared after confirmation).
struct Staging {
    Path directory;
    explicit Staging(const Path& parent) {
        GUID guid{};
        wchar_t name[40]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, name, 40) > 0,
            L"无法创建快捷方式临时目录。");
        directory = parent / (std::wstring(L"Domiro-") + name + L".tmp");
        require(CreateDirectoryW(directory.c_str(), nullptr) != FALSE, L"无法创建快捷方式临时目录。");
    }
    ~Staging() { RemoveDirectoryW(directory.c_str()); }
};

void publish(const Shortcut& expected) {
    const std::wstring working = expected.player.parent_path().native();
    auto link = shellLink();
    require(SUCCEEDED(link->SetPath(expected.player.c_str())) && SUCCEEDED(link->SetArguments(expected.arguments.c_str())) &&
        SUCCEEDED(link->SetWorkingDirectory(working.c_str())) && SUCCEEDED(link->SetDescription(description)) &&
        SUCCEEDED(link->SetShowCmd(SW_SHOWNORMAL)), L"无法创建桌宠快捷方式。");
    ComPtr<IPersistStream> persistence;
    auto stream = memoryStream();
    require(SUCCEEDED(link.As(&persistence)) && SUCCEEDED(persistence->Save(stream.Get(), TRUE)),
        L"无法保存桌宠快捷方式数据。");
    STATSTG stat{};
    require(SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)) && stat.cbSize.QuadPart > 0 &&
        stat.cbSize.QuadPart <= maxShortcutBytes && SUCCEEDED(stream->Seek({}, STREAM_SEEK_SET, nullptr)),
        L"快捷方式数据格式无效。");
    // Confirm the serialized form (not just the transient COM object).
    auto saved = shellLink();
    require(SUCCEEDED(saved.As(&persistence)) && SUCCEEDED(persistence->Load(stream.Get())) && matches(*saved.Get(), expected),
        L"快捷方式未能保存准确的桌宠路径。");
    const auto size = stat.cbSize.LowPart;
    const StreamBytes bytes(*stream.Get());

    const auto folder = expected.path.parent_path();
    Staging staging(folder);
    const auto path = staging.directory / L"entry.lnk";
    const Handle file(CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    require(bool(file), L"无法写入登录启动快捷方式。");
    bool renamed = false;
    try {
        DWORD written = 0;
        require(WriteFile(file.value, bytes.data, size, &written, nullptr) && written == size && FlushFileBuffers(file.value),
            L"无法写入登录启动快捷方式。");
        const auto& target = expected.path.native();
        const auto length = target.size() * sizeof(wchar_t);
        // FILE_RENAME_INFO has pointer alignment and an inlined name tail.
        const auto recordSize = sizeof(FILE_RENAME_INFO) + length;
        std::vector<std::max_align_t> storage((recordSize + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
        auto& rename = *::new (storage.data()) FILE_RENAME_INFO{};
        rename.FileNameLength = DWORD(length);
        std::memcpy(rename.FileName, target.data(), length);
        renamed = SetFileInformationByHandle(file.value, FileRenameInfo, &rename, DWORD(recordSize)) != FALSE;
        if (!renamed) {
            const auto code = GetLastError();
            if (code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS) {
                // Another instance may already have installed the exact same item.
                const Handle current(openEntry(expected.path));
                if (inspect(current, expected) != State::owned) throw Error{L"同名项目已存在，未覆盖。"};
            } else throw Error{L"无法添加登录启动快捷方式，未覆盖任何现有项目。"};
        }
    } catch (...) {
        FILE_DISPOSITION_INFO disposition{TRUE};
        SetFileInformationByHandle(file.value, FileDispositionInfo, &disposition, sizeof(disposition));
        throw;
    }
    if (!renamed) removeOpened(file);
}

void setStartup(const Shortcut& expected, bool enabled) {
    {
        const Handle file(openEntry(expected.path, !enabled));
        const auto state = inspect(file, expected);
        if (state == State::conflict) throw Error{L"同名文件不属于此桌宠，未作任何更改。"};
        if (!enabled) {
            if (state == State::owned) removeOpened(file);
            return;
        }
        if (state == State::owned) return;
    }
    publish(expected);
}

// Only the private harness can supply another directory by including this
// translation unit. Production always resolves the current user's Startup.
void showStartupInFolder(const Path& directory, const Path& player, const Path& manifest,
                         const std::string& key, const std::string& projectId) {
    const Shortcut expected(directory, player, manifest, key);
    const Handle folder(CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    require(bool(folder) && GetFileInformationByHandle(folder.value, &info) &&
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT),
        L"无法安全打开当前用户的登录启动文件夹。");
    State state;
    {
        const Handle file(openEntry(expected.path));
        state = inspect(file, expected);
    }
    std::wstring id(projectId.size(), L'\0');
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, projectId.data(), int(projectId.size()),
                                          id.data(), int(id.size()));
    require(count > 0, L"项目 ID 无效。");
    id.resize(count);
    const auto details = L"\r\n\r\n项目 ID：" + id + L"\r\n\r\n桌宠清单：\r\n" + manifest.native() + L"\r\n\r\n程序：\r\n" + player.native() +
        L"\r\n\r\n快捷方式：\r\n" + expected.path.native();
    if (state == State::conflict) {
        MessageBoxW(nullptr, (L"此项目的启动项已被占用，不会重复添加或覆盖。若已从另一份成品开启，请先在那里关闭。" + details).c_str(),
            title, MB_OK | MB_ICONWARNING);
        return;
    }
    const bool enable = state == State::absent;
    const auto question = (enable
        ? L"状态：已关闭（未安装登录启动快捷方式）。\r\n\r\n是否为当前 Windows 用户启用？下次登录时会尝试启动此独立桌宠。"
        : L"状态：已开启（已安装登录启动快捷方式）。\r\n\r\n是否移除此桌宠的登录启动快捷方式？这不会关闭正在运行的桌宠。") + details +
        L"\r\n\r\n只更改此项目的登录启动设置。Windows 仍可禁用登录启动。\r\n选择“确定”应用；默认是“取消”。";
    if (MessageBoxW(nullptr, question.c_str(), title, MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) != IDOK) return;
    setStartup(expected, enable);
    MessageBoxW(nullptr, (std::wstring(enable ? L"已添加登录启动快捷方式。" : L"已移除登录启动快捷方式。") + details).c_str(),
        title, MB_OK | MB_ICONINFORMATION);
}

} // namespace

void showLoginStartupSettings(const std::filesystem::path& player, const std::filesystem::path& manifest,
                              const std::string& key, const std::string& projectId) {
    try {
        const Apartment apartment;
        require(SUCCEEDED(apartment.result) || apartment.result == RPC_E_CHANGED_MODE, L"无法初始化 Windows 快捷方式服务。");
        PWSTR raw = nullptr;
        const auto result = SHGetKnownFolderPath(FOLDERID_Startup, 0, nullptr, &raw);
        const std::unique_ptr<wchar_t, ComFree> directory(raw);
        require(SUCCEEDED(result) && raw, L"找不到当前用户的登录启动文件夹。");
        showStartupInFolder(raw, player, manifest, key, projectId);
    } catch (const Error& e) {
        MessageBoxW(nullptr, e.text, title, MB_OK | MB_ICONERROR);
    } catch (const std::exception&) {
        MessageBoxW(nullptr, L"无法完成登录启动设置。", title, MB_OK | MB_ICONERROR);
    }
}

} // namespace domiro::player
