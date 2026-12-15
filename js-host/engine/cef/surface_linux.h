// SPDX-License-Identifier: MIT
#pragma once
#include "surface.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <iconv.h>
#include <linux/input-event-codes.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <vector>

namespace osr {
class LinuxSession {
 public:
  bool prepare(std::wstring& name, Mapping& control) {
    // Locate the authenticated snapshot by the loaded component, not the
    // player's executable, PATH, or the working directory of the caller.
    static const char moduleAnchor = 0;
    Dl_info module{};
    if (!::dladdr(&moduleAnchor, &module) || !module.dli_fname || module.dli_fname[0] != '/') return false;
    executable_ = (std::filesystem::path(module.dli_fname).parent_path() / "domiro_surface").native();
    struct stat st{};
    if (::lstat(executable_.c_str(), &st) || !S_ISREG(st.st_mode) || (st.st_mode & (S_ISUID | S_ISGID))) return false;
    if (::lstat("/tmp", &st) || !S_ISDIR(st.st_mode) || st.st_uid != 0 || !(st.st_mode & S_ISVTX)) return false;
    char work[] = "/tmp/domiro-cef-XXXXXX";
    if (!::mkdtemp(work)) return false;
    directory_ = work;
    const std::wstring dir(directory_.begin(), directory_.end());
    name = dir + L"/control";
    if (::mkdir((directory_ + "/profile").c_str(), 0700) || !validProfile(name, dir + L"/profile") ||
        !control.create(name, sizeof(Control))) return false;
    auto& s = *control.data<Control>();
    s.version = protocol;
    s.owner = ::getpid();
    return true;
  }
  bool launch() {
    auto id = "--domiro-id=" + directory_ + "/control";
    auto profile = "--domiro-work=" + directory_ + "/profile";
    char* args[]{executable_.data(), id.data(), profile.data(), nullptr};
    // Do not pass loader, module, sandbox or Chromium overrides to CEF.
    std::vector<std::string> env{"PATH=/usr/bin:/bin", "HOME=" + directory_, "TMPDIR=" + directory_};
    for (const auto key : {"LANG", "LANGUAGE", "LC_ALL", "LC_CTYPE", "DISPLAY", "WAYLAND_DISPLAY",
                           "XDG_RUNTIME_DIR", "XDG_SESSION_TYPE", "DBUS_SESSION_BUS_ADDRESS"}) {
      if (const auto* value = std::getenv(key); value && *value)
        env.emplace_back(std::string(key) + "=" + value);
    }
    if (const auto* auth = std::getenv("XAUTHORITY"); auth && *auth == '/')
      env.emplace_back(std::string("XAUTHORITY=") + auth);
    else if (const auto* home = std::getenv("HOME"); home && *home == '/')
      env.emplace_back(std::string("XAUTHORITY=") + home + "/.Xauthority");
    std::vector<char*> environment;
    environment.reserve(env.size() + 1);
    for (auto& entry : env) environment.push_back(entry.data());
    environment.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions)) return false;
    pid_t child{};
    const bool started = !::posix_spawn_file_actions_addchdir_np(&actions, directory_.c_str()) &&
                         !::posix_spawn_file_actions_addclosefrom_np(&actions, 3) &&
                         !::posix_spawn(&child, executable_.c_str(), &actions, nullptr, args, environment.data());
    ::posix_spawn_file_actions_destroy(&actions);
    if (started) process_ = child;
    return started;
  }
  bool alive() {
    if (!process_) return false;
    pid_t result;
    do { result = ::waitpid(process_, nullptr, WNOHANG); } while (result < 0 && errno == EINTR);
    if (result == process_ || (result < 0 && errno == ECHILD)) process_ = 0;
    return result == 0;
  }
  void shutdown(Mapping& control) {
    if (process_) {
      store(control.data<Control>()->stop, 1);
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (alive() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      if (process_) {
        if (::kill(process_, SIGKILL) && errno != ESRCH) return;
        pid_t result;
        do { result = ::waitpid(process_, nullptr, 0); } while (result < 0 && errno == EINTR);
        if (result < 0 && errno != ECHILD) return;
      }
    }
    if (!directory_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(directory_, ec);
    }
  }
 private:
  std::string directory_, executable_;
  pid_t process_{};
};

// The ABI is UTF-8; CEF selection offsets and text are UTF-16 code units.
// Reject invalid or oversized input rather than sending part of a composition.
inline bool inputText(Input& in, const char* text) {
  if (!text) return false;
  if (!*text) return true;
  auto converter = ::iconv_open("UTF-16LE", "UTF-8");
  if (converter == reinterpret_cast<iconv_t>(-1)) return false;
  char* src = const_cast<char*>(text);
  char* dst = reinterpret_cast<char*>(in.text);
  auto bytes = std::strlen(text);
  auto room = sizeof(in.text) - sizeof(in.text[0]);
  const bool valid = ::iconv(converter, &src, &bytes, &dst, &room) == 0 && bytes == 0;
  ::iconv_close(converter);
  return valid;
}

inline bool linuxKey(Input& in, const char* text, const char* physical) {
  if (!text || !physical) return false;
  // Chromium consumes both a Windows virtual key and the XKB hardware
  // keycode (evdev + 8). Do not infer the position from a translated glyph.
  static constexpr struct { std::string_view name; unsigned vk, evdev; } keys[] = {
    {"KeyA", 'A', KEY_A}, {"KeyB", 'B', KEY_B}, {"KeyC", 'C', KEY_C}, {"KeyD", 'D', KEY_D},
    {"KeyE", 'E', KEY_E}, {"KeyF", 'F', KEY_F}, {"KeyG", 'G', KEY_G}, {"KeyH", 'H', KEY_H},
    {"KeyI", 'I', KEY_I}, {"KeyJ", 'J', KEY_J}, {"KeyK", 'K', KEY_K}, {"KeyL", 'L', KEY_L},
    {"KeyM", 'M', KEY_M}, {"KeyN", 'N', KEY_N}, {"KeyO", 'O', KEY_O}, {"KeyP", 'P', KEY_P},
    {"KeyQ", 'Q', KEY_Q}, {"KeyR", 'R', KEY_R}, {"KeyS", 'S', KEY_S}, {"KeyT", 'T', KEY_T},
    {"KeyU", 'U', KEY_U}, {"KeyV", 'V', KEY_V}, {"KeyW", 'W', KEY_W}, {"KeyX", 'X', KEY_X},
    {"KeyY", 'Y', KEY_Y}, {"KeyZ", 'Z', KEY_Z},
    {"Digit0", '0', KEY_0}, {"Digit1", '1', KEY_1}, {"Digit2", '2', KEY_2}, {"Digit3", '3', KEY_3},
    {"Digit4", '4', KEY_4}, {"Digit5", '5', KEY_5}, {"Digit6", '6', KEY_6}, {"Digit7", '7', KEY_7},
    {"Digit8", '8', KEY_8}, {"Digit9", '9', KEY_9},
    {"Enter", 13, KEY_ENTER}, {"NumpadEnter", 13, KEY_KPENTER}, {"Tab", 9, KEY_TAB},
    {"ShiftLeft", 16, KEY_LEFTSHIFT}, {"ShiftRight", 16, KEY_RIGHTSHIFT},
    {"ControlLeft", 17, KEY_LEFTCTRL}, {"ControlRight", 17, KEY_RIGHTCTRL},
    {"AltLeft", 18, KEY_LEFTALT}, {"AltRight", 18, KEY_RIGHTALT},
    {"MetaLeft", 91, KEY_LEFTMETA}, {"MetaRight", 92, KEY_RIGHTMETA},
    {"Space", 32, KEY_SPACE}, {"Backspace", 8, KEY_BACKSPACE}, {"Escape", 27, KEY_ESC},
    {"PageUp", 33, KEY_PAGEUP}, {"PageDown", 34, KEY_PAGEDOWN}, {"End", 35, KEY_END},
    {"Home", 36, KEY_HOME}, {"ArrowLeft", 37, KEY_LEFT}, {"ArrowUp", 38, KEY_UP},
    {"ArrowRight", 39, KEY_RIGHT}, {"ArrowDown", 40, KEY_DOWN},
    {"Insert", 45, KEY_INSERT}, {"Delete", 46, KEY_DELETE}, {"ContextMenu", 93, KEY_COMPOSE},
    {"CapsLock", 20, KEY_CAPSLOCK}, {"NumLock", 144, KEY_NUMLOCK}, {"ScrollLock", 145, KEY_SCROLLLOCK},
    {"Semicolon", 186, KEY_SEMICOLON}, {"Equal", 187, KEY_EQUAL}, {"Comma", 188, KEY_COMMA},
    {"Minus", 189, KEY_MINUS}, {"Period", 190, KEY_DOT}, {"Slash", 191, KEY_SLASH},
    {"Backquote", 192, KEY_GRAVE}, {"BracketLeft", 219, KEY_LEFTBRACE}, {"Backslash", 220, KEY_BACKSLASH},
    {"BracketRight", 221, KEY_RIGHTBRACE}, {"Quote", 222, KEY_APOSTROPHE}, {"IntlBackslash", 226, KEY_102ND},
    {"Numpad0", 96, KEY_KP0}, {"Numpad1", 97, KEY_KP1}, {"Numpad2", 98, KEY_KP2},
    {"Numpad3", 99, KEY_KP3}, {"Numpad4", 100, KEY_KP4}, {"Numpad5", 101, KEY_KP5},
    {"Numpad6", 102, KEY_KP6}, {"Numpad7", 103, KEY_KP7}, {"Numpad8", 104, KEY_KP8},
    {"Numpad9", 105, KEY_KP9}, {"NumpadMultiply", 106, KEY_KPASTERISK}, {"NumpadAdd", 107, KEY_KPPLUS},
    {"NumpadSubtract", 109, KEY_KPMINUS}, {"NumpadDecimal", 110, KEY_KPDOT}, {"NumpadDivide", 111, KEY_KPSLASH},
    {"Pause", 19, KEY_PAUSE}, {"PrintScreen", 44, KEY_SYSRQ},
    {"F1", 112, KEY_F1}, {"F2", 113, KEY_F2}, {"F3", 114, KEY_F3}, {"F4", 115, KEY_F4},
    {"F5", 116, KEY_F5}, {"F6", 117, KEY_F6}, {"F7", 118, KEY_F7}, {"F8", 119, KEY_F8},
    {"F9", 120, KEY_F9}, {"F10", 121, KEY_F10}, {"F11", 122, KEY_F11}, {"F12", 123, KEY_F12},
    {"F13", 124, KEY_F13}, {"F14", 125, KEY_F14}, {"F15", 126, KEY_F15}, {"F16", 127, KEY_F16},
    {"F17", 128, KEY_F17}, {"F18", 129, KEY_F18}, {"F19", 130, KEY_F19}, {"F20", 131, KEY_F20},
    {"F21", 132, KEY_F21}, {"F22", 133, KEY_F22}, {"F23", 134, KEY_F23}, {"F24", 135, KEY_F24},
  };
  const std::string_view code(physical);
  for (const auto& row : keys) {
    if (code != row.name) continue;
    in.vk = row.vk;
    in.native = row.evdev + 8;
    break;
  }
  if (static_cast<unsigned char>(*text) < 0x80) {
    if (*text && !text[1]) in.key = static_cast<unsigned char>(*text);
  } else {
    if (!inputText(in, text)) return false;
    if (!in.text[1]) in.key = in.text[0];
    else if (in.text[0] >= 0xd800 && in.text[0] <= 0xdbff && !in.text[2])
      in.key = 0x10000 + ((in.text[0] - 0xd800) << 10) + (in.text[1] - 0xdc00);
  }
  if (!in.key && (in.vk == 13 || in.vk == 8 || in.vk == 9)) in.key = in.vk;
  if (!in.vk && in.key >= 'a' && in.key <= 'z') in.vk = in.key - 'a' + 'A';
  else if (!in.vk && ((in.key >= 'A' && in.key <= 'Z') || (in.key >= '0' && in.key <= '9'))) in.vk = in.key;
  return true;
}
} // namespace osr
