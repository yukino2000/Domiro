#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

namespace {
struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
};

constexpr DWORD max_path_chars = 32768;

bool is_file(const std::wstring& file) {
    const auto attrs = GetFileAttributesW(file.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

bool slash(wchar_t c) { return c == L'\\' || c == L'/'; }

bool fully_qualified(std::wstring_view dir) {
    return (dir.size() >= 3 && dir[1] == L':' && slash(dir[2]) &&
            ((dir[0] >= L'A' && dir[0] <= L'Z') || (dir[0] >= L'a' && dir[0] <= L'z'))) ||
           (dir.size() >= 3 && slash(dir[0]) && slash(dir[1]) && !slash(dir[2]));
}

std::wstring environment_path() {
    const auto size = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (!size) return {};
    std::wstring value(size, L'\0');
    const auto length = GetEnvironmentVariableW(L"PATH", value.data(), size);
    if (!length || length >= size) return {};
    value.resize(length);
    return value;
}

// Inverse of the Windows CRT command-line parser (including empty arguments,
// literal quotes and a run of backslashes at the end of an argument).
void append_arg(std::wstring& line, std::wstring_view arg) {
    if (!line.empty()) line += L' ';
    line += L'"';
    size_t backslashes = 0;
    for (const auto c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else {
            line.append(c == L'"' ? 2 * backslashes + 1 : backslashes, L'\\');
            line += c;
            backslashes = 0;
        }
    }
    line.append(2 * backslashes, L'\\');
    line += L'"';
}

bool open_stdio(Handle& handle, DWORD stream, bool quiet) {
    const HANDLE source = quiet ? nullptr : GetStdHandle(stream);
    if (source && source != INVALID_HANDLE_VALUE) {
        return DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &handle.value,
                               0, TRUE, DUPLICATE_SAME_ACCESS) != FALSE;
    }
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    handle.value = CreateFileW(L"NUL", stream == STD_INPUT_HANDLE ? GENERIC_READ : GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    return handle.value != INVALID_HANDLE_VALUE;
}

bool launch(const std::wstring& exe, std::wstring& command, DWORD& code, bool probe = false) {
    Handle in, out, err;
    if (!open_stdio(in, STD_INPUT_HANDLE, probe) || !open_stdio(out, STD_OUTPUT_HANDLE, probe) ||
        !open_stdio(err, STD_ERROR_HANDLE, probe)) return false;
    HANDLE handles[]{in.value, out.value, err.value};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    if (!size) return false;
    std::vector<unsigned char> storage(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) return false;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = in.value;
    startup.StartupInfo.hStdOutput = out.value;
    startup.StartupInfo.hStdError = err.value;
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION child{};
    const auto started = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                   handles, sizeof(handles), nullptr, nullptr) &&
        CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                       EXTENDED_STARTUPINFO_PRESENT | (probe ? CREATE_NO_WINDOW : 0),
                       nullptr, nullptr, &startup.StartupInfo, &child);
    const DWORD start_error = started ? ERROR_SUCCESS : GetLastError();
    DeleteProcThreadAttributeList(attributes);
    if (!started) {
        SetLastError(start_error);
        return false;
    }
    CloseHandle(child.hThread);
    const auto waited = WaitForSingleObject(child.hProcess, probe ? 5000 : INFINITE);
    if (waited == WAIT_TIMEOUT) TerminateProcess(child.hProcess, 1);
    const auto ok = waited == WAIT_OBJECT_0 && GetExitCodeProcess(child.hProcess, &code);
    const DWORD wait_error = ok ? ERROR_SUCCESS : waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    CloseHandle(child.hProcess);
    SetLastError(wait_error);
    return ok;
}

bool supported_node(const std::wstring& exe) {
    std::wstring cmd;
    append_arg(cmd, exe);
    append_arg(cmd, L"-e");
    append_arg(cmd, L"var p=process.versions.node.split('.');process.exit(+p[0]>22||+p[0]===22&&+p[1]>=16?0:1)");
    DWORD code = 0;
    return launch(exe, cmd, code, true) && code == 0;
}

std::wstring find_runtime(bool& bun) {
    const auto path = environment_path();
    std::wstring first_bun;
    size_t start = 0;
    bool quoted = false;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i < path.size() && path[i] == L'"') quoted = !quoted;
        if (i < path.size() && (quoted || path[i] != L';')) continue;
        auto dir = std::wstring_view(path).substr(start, i - start);
        start = i + 1;
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') {
            dir.remove_prefix(1);
            dir.remove_suffix(1);
        }
        if (!fully_qualified(dir) || dir.find(L'"') != dir.npos) continue;
        std::wstring exe(dir);
        if (!slash(exe.back())) exe += L'\\';
        const auto prefix = exe.size();
        exe += L"node.exe";
        if (is_file(exe) && supported_node(exe)) return exe;
        if (first_bun.empty()) {
            exe.resize(prefix);
            exe += L"bun.exe";
            if (is_file(exe)) first_bun = std::move(exe);
        }
    }
    bun = !first_bun.empty();
    return first_bun;
}

BOOL WINAPI handle_ctrl(DWORD event) {
    // The child shares our console and receives Ctrl+C/Ctrl+Break itself.
    return event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT;
}
}

int wmain(int argc, wchar_t* argv[]) {
    std::wstring self(max_path_chars, L'\0');
    const auto length = GetModuleFileNameW(nullptr, self.data(), max_path_chars);
    if (!length || length >= max_path_chars) {
        std::fputs("domiro: cannot determine launcher path\n", stderr);
        return 1;
    }
    self.resize(length);
    const auto cli = self.substr(0, self.find_last_of(L"\\/") + 1) + L"domiro_cli.mjs";
    if (!is_file(cli)) {
        std::fputs("domiro: domiro_cli.mjs is missing next to the launcher\n", stderr);
        return 1;
    }
    std::wstring system(max_path_chars, L'\0');
    const auto system_length = GetSystemDirectoryW(system.data(), max_path_chars);
    if (!system_length || system_length >= max_path_chars ||
        !SetEnvironmentVariableW(L"DOMIRO_SYSTEM_DIRECTORY", system.c_str()) ||
        !SetEnvironmentVariableW(L"DOMIRO_LAUNCHER_PATH", self.c_str()) ||
        !SetConsoleCtrlHandler(handle_ctrl, TRUE)) {
        std::fprintf(stderr, "domiro: cannot initialize launcher (Win32 error %lu)\n", GetLastError());
        return 1;
    }
    bool bun = false;
    const auto runtime = find_runtime(bun);
    if (runtime.empty()) {
        std::fputs("domiro: install Node.js 22.16 or newer, or Bun, and add its absolute directory to PATH\n", stderr);
        return 1;
    }
    std::wstring cmd;
    append_arg(cmd, runtime);
    if (bun) append_arg(cmd, L"--no-env-file");
    append_arg(cmd, cli);
    for (int i = 1; i < argc; ++i) append_arg(cmd, argv[i]);
    DWORD code = 0;
    if (!launch(runtime, cmd, code)) {
        std::fprintf(stderr, "domiro: cannot run CLI (Win32 error %lu)\n", GetLastError());
        return 1;
    }
    ExitProcess(code);
}
