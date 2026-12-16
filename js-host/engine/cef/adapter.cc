// SPDX-License-Identifier: MIT
#include "surface.h"
#include "assets.h"
#include "web_api.hpp"
#ifdef _WIN32
#include <objbase.h>
#define DOMIRO_EXPORT __declspec(dllexport)
#else
#include "surface_linux.h"
#define DOMIRO_EXPORT __attribute__((visibility("default")))
#endif
#include <cmath>
#include <climits>
#include <deque>
#include <filesystem>
#include <memory>

using namespace osr;
namespace {
#ifdef _WIN32
const wchar_t moduleAnchor = 0;
#endif
struct Snapshot {
  Mapping mapping;
  std::vector<asset_detail::Asset> assets;
  std::uint64_t id;
  unsigned bytes;
};

struct Session {
  std::wstring name;
  Mapping control;
#ifdef _WIN32
  std::wstring root, profile;
  HANDLE process{};
#else
  LinuxSession host;
#endif
  std::uint64_t nextView{1};
  std::size_t views{};
  std::vector<std::unique_ptr<Snapshot>> snapshots;
  std::deque<Command> pending;

#ifdef _WIN32
  bool prepare() {
    GUID id{};
    wchar_t token[48], image[MAX_PATH], temp[MAX_PATH];
    HMODULE dll{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, token, 48) ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           &moduleAnchor, &dll)) return false;
    const DWORD n = GetModuleFileNameW(dll, image, MAX_PATH);
    const DWORD t = GetTempPathW(MAX_PATH, temp);
    if (!n || n >= MAX_PATH || !t || t >= MAX_PATH) return false;
    const auto separator = std::wstring_view(image, n).find_last_of(L"\\/");
    if (separator == std::wstring_view::npos) return false;
    root.assign(image, separator + 1);
    // The stock bootstrap uses MAX_PATH to locate its client DLL.
    if (root.size() + sizeof(L"domiro_surface.exe") / sizeof(wchar_t) > MAX_PATH) return false;
    const auto work = std::wstring(temp, t) + L"domiro-cef-" + token;
    name = std::wstring(L"Local\\DomiroSurface-") + token;
    if (!control.create(name, sizeof(Control)) || !CreateDirectoryW(work.c_str(), nullptr)) return false;
    profile = work;
    auto& s = *control.data<Control>();
    s.version = protocol;
    s.owner = GetCurrentProcessId();
    return true;
  }
  bool launch() {
    const auto exe = root + L"domiro_surface.exe";
    auto command = L"\"" + exe + L"\" --domiro-id=" + name + L" --domiro-work=\"" + profile + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, root.c_str(), &startup, &info)) return false;
    CloseHandle(info.hThread);
    process = info.hProcess;
    return true;
  }
  bool alive() const { return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }
  ~Session() {
    if (process) {
      InterlockedExchange(&control.data<Control>()->stop, 1);
      auto done = WaitForSingleObject(process, 10000);
      if (done == WAIT_TIMEOUT && TerminateProcess(process, ERROR_TIMEOUT))
        done = WaitForSingleObject(process, 3000);
      CloseHandle(process);
      if (done != WAIT_OBJECT_0) return; // Do not remove files a stuck host may still own.
    }
    if (!profile.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(profile, ec);
    }
  }
#else
  bool prepare() { return host.prepare(name, control); }
  bool launch() { return host.launch(); }
  bool alive() { return host.alive(); }
  ~Session() { host.shutdown(control); }
#endif
  bool publish(const Command& command) {
    auto& s = *control.data<Control>();
    const LONG write = load(s.write);
    const LONG next = (write + 1) % commandSlots;
    if (next == load(s.read)) return false;
    s.commands[write] = command;
    store(s.write, next);
    return true;
  }
  void flush() {
    while (!pending.empty() && publish(pending.front())) pending.pop_front();
  }
  bool send(const Command& command) {
    flush();
    if (pending.empty() && publish(command)) return true;
    if (command.type == Command::Deliver && pending.size() >= 1024) return false;
    pending.push_back(command);
    return true;
  }
  const Snapshot* snapshot(const std::vector<asset_detail::Asset>& assets, std::size_t bytes) {
    // The ABI lends assets only for create(). Identical content shares the
    // read-only archive; unequal page directories keep their existing roots.
    for (const auto& candidate : snapshots) {
      if (candidate->bytes != bytes || candidate->assets.size() != assets.size()) continue;
      if (std::equal(assets.begin(), assets.end(), candidate->assets.begin(), [](const auto& a, const auto& b) {
            return a.path == b.path && a.size == b.size && (!a.size || !std::memcmp(a.data, b.data, a.size));
          })) return candidate.get();
    }
    auto archive = std::make_unique<Snapshot>();
    archive->id = snapshots.size() + 1;
    archive->bytes = static_cast<unsigned>(bytes);
    if (!archive->mapping.create(objectName(name, L'a', archive->id), bytes)) return nullptr;
    writeAssets(archive->mapping.data<unsigned char>(), assets);
    if (!archive->mapping.seal(bytes) ||
        !asset_detail::unpack(archive->mapping.data<const unsigned char>(), bytes, archive->assets)) return nullptr;
    snapshots.push_back(std::move(archive));
    return snapshots.back().get();
  }
};

thread_local bool running{};
thread_local std::shared_ptr<Session> current;
} // namespace

struct DomiroWebView {
  Mapping mapping;
  std::weak_ptr<Session> session;
  std::uint64_t id{};
  unsigned width{}, height{};
  LONG serial{};
  ~DomiroWebView() {
    if (auto* shared = mapping.data<Shared>()) store(shared->closed, 1);
    if (const auto owner = session.lock(); owner && --owner->views == 0 && current == owner) current.reset();
  }
  int queue(const Input& input) {
    const auto owner = session.lock();
    if (!owner || !owner->alive() || load(mapping.data<Shared>()->fail)) return DOMIRO_WEB_ERROR;
    Command command{};
    command.type = Command::Deliver;
    command.view = id;
    command.input = input;
    return owner->send(command) ? 0 : DOMIRO_WEB_ERROR;
  }
};
using View = DomiroWebView;
namespace {
bool start() { if (running) return false; running = true; return true; }
bool stop() { if (!running) return false; running = false; current.reset(); return true; }

View* create(const DomiroWebFile* files, size_t count, const char* entry, uint32_t w, uint32_t h, float scale,
             uint32_t network, const char* identity) {
  if (!identity) return nullptr;
  const std::string_view label(identity);
  if (label.empty() || label.size() >= sizeof(ViewDescription::identity)) return nullptr;
  if (network != DOMIRO_WEB_OFFLINE && network != DOMIRO_WEB_BROWSER) return nullptr;
  if (!running || !w || !h || w > maxSide || h > maxSide || scale != 1 || !entry) return nullptr;
  const std::string_view path(entry);
  if (path.size() >= sizeof(ViewDescription::entry) || !asset_detail::canonicalPath(path)) return nullptr;
  std::vector<asset_detail::Asset> assets;
  const auto bytes = asset_detail::describe(files, count, assets);
  if (!bytes || bytes > UINT32_MAX || std::none_of(assets.begin(), assets.end(), [&](const auto& a) { return a.path == path; }))
    return nullptr;

  if (current && !current->alive()) {
#ifdef _WIN32
    return nullptr;
#else
    current.reset();
#endif
  }
  auto owner = current;
  if (!owner) {
    owner = std::make_shared<Session>();
    if (!owner->prepare()) return nullptr;
  }
  const auto* archive = owner->snapshot(assets, bytes);
  if (!archive) return nullptr;

  auto view = std::make_unique<View>();
  view->id = owner->nextView++;
  view->width = w;
  view->height = h;
  if (!view->mapping.create(objectName(owner->name, L'v', view->id), sizeof(Shared) + pixelBytes(w, h))) return nullptr;
  Command command{};
  command.type = Command::Open;
  command.view = view->id;
  command.description = {archive->id, archive->bytes, w, h, network, {}, {}};
  std::memcpy(command.description.identity, label.data(), label.size());
  std::memcpy(command.description.entry, path.data(), path.size());
  if (!owner->send(command) || (!current && !owner->launch())) return nullptr;
  current = owner;
  view->session = owner;
  ++owner->views;
  return view.release();
}

int pump(View* view) {
  const auto owner = view->session.lock();
  auto& s = *view->mapping.data<Shared>();
  if (!owner || !owner->alive() || load(s.fail)) return DOMIRO_WEB_ERROR;
  owner->flush();
  return load(s.frame) == view->serial ? DOMIRO_WEB_IDLE : DOMIRO_WEB_FRAME_READY;
}
int frame(View* view, DomiroWebFrame* out) {
  auto& s = *view->mapping.data<Shared>();
  if (!enter(s)) return DOMIRO_WEB_IDLE;
  const LONG serial = load(s.frame);
  if (serial == view->serial) { leave(s); return DOMIRO_WEB_IDLE; }
  view->serial = serial;
  *out = {pixels(&s), pixelBytes(view->width, view->height), view->width, view->height,
          4u * view->width, static_cast<uint32_t>(serial)};
  return DOMIRO_WEB_FRAME_READY;
}
bool validCoordinate(float n) { return std::isfinite(n) && static_cast<double>(n) >= INT_MIN && static_cast<double>(n) <= INT_MAX; }
int pointer(View* view, unsigned kind, float x, float y, unsigned button, unsigned mods, float dx, float dy) {
  if (!validCoordinate(x) || !validCoordinate(y) || !validCoordinate(dx) || !validCoordinate(dy)) return DOMIRO_WEB_ERROR;
  Input in{};
  in.type = Input::Pointer; in.kind = kind; in.flags = mods; in.button = button;
  in.x = static_cast<int>(x); in.y = static_cast<int>(y);
  in.dx = static_cast<int>(std::lround(dx)); in.dy = static_cast<int>(std::lround(dy));
  return view->queue(in);
}
int key(View* view, uint8_t down, const char* str, const char* code, unsigned flags, uint8_t repeat) {
  Input in{};
  in.type = Input::Key; in.kind = down; in.flags = flags; in.repeat = repeat;
#ifdef _WIN32
  const std::string_view c(code);
  if (c.starts_with("Key") && c.size() == 4) in.vk = c.back();
  else if (c.starts_with("Digit") && c.size() == 6) in.vk = c.back();
  else {
    static constexpr struct { const char* name; unsigned vk; } keys[] = {
      {"Enter", VK_RETURN}, {"NumpadEnter", VK_RETURN}, {"ShiftLeft", VK_SHIFT}, {"ShiftRight", VK_SHIFT},
      {"ControlLeft", VK_CONTROL}, {"ControlRight", VK_CONTROL}, {"AltLeft", VK_MENU}, {"AltRight", VK_MENU},
      {"Space", VK_SPACE}, {"Backspace", VK_BACK}, {"Delete", VK_DELETE}, {"Tab", VK_TAB}, {"Escape", VK_ESCAPE},
      {"ArrowLeft", VK_LEFT}, {"ArrowRight", VK_RIGHT}, {"ArrowUp", VK_UP}, {"ArrowDown", VK_DOWN},
      {"Home", VK_HOME}, {"End", VK_END}, {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT},
    };
    for (auto row : keys) if (c == row.name) { in.vk = row.vk; break; }
  }
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str, -1, in.text, 256) == 2) in.key = in.text[0];
  else if (in.vk == VK_RETURN || in.vk == VK_BACK || in.vk == VK_TAB) in.key = in.vk;
  if (!in.vk && in.key) {
    const auto vk = VkKeyScanW(static_cast<wchar_t>(in.key));
    if (vk != -1) in.vk = vk & 255;
  }
#else
  if (!linuxKey(in, str, code)) return DOMIRO_WEB_ERROR;
#endif
  return view->queue(in);
}
int ime(View* view, unsigned kind, const char* text, int a, int b) {
  Input in{};
  in.type = Input::Ime; in.kind = kind; in.start = a; in.end = b;
#ifdef _WIN32
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, in.text, 256)) return DOMIRO_WEB_ERROR;
#else
  if (!inputText(in, text)) return DOMIRO_WEB_ERROR;
#endif
  return view->queue(in);
}
int message(View* view, uint8_t* dst, size_t cap) {
  auto& s = *view->mapping.data<Shared>();
  const LONG first = load(s.first);
  if (first == load(s.last)) return 0;
  const auto& slot = s.events[first];
  const auto n = slot.size;
  if (n > maxPayload || n > cap) return DOMIRO_WEB_ERROR;
  std::memcpy(dst, slot.json, n);
  store(s.first, (first + 1) % eventSlots);
  return static_cast<int>(n);
}
} // namespace

extern "C" DOMIRO_EXPORT const DomiroWebApi* domiro_web_v3() {
  static const DomiroWebApi abi{start, stop, create, [](View* v) { delete v; }, pump,
    [](View* v, unsigned w, unsigned h, float scale) { return v->width == w && v->height == h && scale == 1 ? 0 : -1; },
    [](View* v, uint8_t f) { Input input{}; input.type = Input::Focus; input.kind = f; return v->queue(input); },
    pointer, key, ime, [](View* v) { return int(load(v->mapping.data<Shared>()->cursor)); },
    frame, [](View* v) { leave(*v->mapping.data<Shared>()); }, message};
  return &abi;
}
