// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <optional>
#include <string>

namespace osr {
// Keep the modal system dialog off the shared CEF thread. A page waiting for
// consent must not stall painting or input on the other pages of the Run.
class LoopbackPrompt {
 public:
  LoopbackPrompt() = default;
  LoopbackPrompt(const LoopbackPrompt&) = delete;
  LoopbackPrompt& operator=(const LoopbackPrompt&) = delete;
  ~LoopbackPrompt() { cancel(); }

  bool begin(const std::string& identity) {
    if (thread_) return false;
    text_.assign(identity.begin(), identity.end());
    thread_ = CreateThread(nullptr, 0, show, this, 0, &id_);
    return thread_ != nullptr;
  }
  std::optional<bool> result() {
    if (!thread_) return false;
    if (WaitForSingleObject(thread_, 0) == WAIT_TIMEOUT) return std::nullopt;
    DWORD code = 0;
    const bool allowed = GetExitCodeThread(thread_, &code) && code == IDOK;
    CloseHandle(thread_);
    thread_ = nullptr;
    return allowed;
  }
  void cancel() {
    if (!thread_) return;
    // The page may close even before MessageBox has created its HWND.
    while (WaitForSingleObject(thread_, 10) == WAIT_TIMEOUT)
      EnumThreadWindows(id_, dismiss, 0);
    CloseHandle(thread_);
    thread_ = nullptr;
  }

 private:
  static BOOL CALLBACK dismiss(HWND window, LPARAM) {
    PostMessageW(window, WM_CLOSE, 0, 0);
    return TRUE;
  }
  static DWORD WINAPI show(void* data) {
    const bool zh = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
    const auto& identity = static_cast<LoopbackPrompt*>(data)->text_;
    const auto message = identity + (zh ?
        L"\n\n允许此页面连接本机服务吗？\n仅在本次页面打开期间有效，涵盖 localhost 的所有端口，不包括局域网其他设备。\n\n仅在信任此应用时选择“确定”。" :
        L"\n\nAllow this page to connect to services on this computer?\nThis covers all localhost ports while this page is open, not other devices on your network.\n\nChoose OK only if you trust this application.");
    return MessageBoxW(nullptr, message.c_str(), zh ? L"Domiro — 本机访问权限" : L"Domiro — Local access",
                       MB_OKCANCEL | MB_DEFBUTTON2 | MB_ICONWARNING);
  }
  std::wstring text_;
  HANDLE thread_{};
  DWORD id_{};
};
} // namespace osr
