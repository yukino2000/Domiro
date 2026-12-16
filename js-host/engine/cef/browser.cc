// SPDX-License-Identifier: MIT
#include "surface.h"
#include "resources.h"
#include "../include/domiro_web.h"
#include "include/cef_app.h"
#include "include/cef_client.h"
#include "include/cef_request_context.h"
#if defined(_WIN32)
#include "loopback_win.h"
#include "include/cef_sandbox_win.h"
#else
#include "loopback_linux.h"
#include "include/base/cef_compiler_specific.h"
#include <filesystem>
#include <unistd.h>
#endif
#include "include/cef_task.h"
#include "include/cef_permission_handler.h"
#include "include/cef_v8.h"
#include <algorithm>
#include <iterator>
#include <unordered_map>
#include <utility>

using namespace osr;
namespace {
constexpr char bridgeEntry[] = "domiro.entry";
constexpr char bridgeMessage[] = "domiro.message";

// The entry URL is pinned at context creation. A same-document router can
// change path, query or fragment afterwards without changing the sender.
// Both arguments are Chromium-canonical URLs; include the authority delimiter.
constexpr bool sameViewOrigin(std::string_view url, std::string_view entry) {
  constexpr std::string_view scheme = "https://";
  if (!entry.starts_with(scheme)) return false;
  const auto slash = entry.find('/', scheme.size());
  return slash != std::string_view::npos && slash > scheme.size() &&
         url.starts_with(entry.substr(0, slash + 1));
}
static_assert(sameViewOrigin("https://view-1.domiro.invalid/settings?mode=light#appearance",
                             "https://view-1.domiro.invalid/index.html"));
static_assert(!sameViewOrigin("https://view-1.domiro.invalid.example/settings",
                              "https://view-1.domiro.invalid/index.html"));
static_assert(!sameViewOrigin("https://view-2.domiro.invalid/index.html",
                              "https://view-1.domiro.invalid/index.html"));

class Post final : public CefV8Handler {
 public:
  explicit Post(std::string url) : url_(std::move(url)) {}
  bool Execute(const CefString&, CefRefPtr<CefV8Value>, const CefV8ValueList& args,
               CefRefPtr<CefV8Value>& result, CefString& exception) override {
    const auto context = CefV8Context::GetCurrentContext();
    const auto frame = context ? context->GetFrame() : nullptr;
    if (args.size() != 1 || !args[0] || !args[0]->IsString()) {
      exception = "expected serialized page event";
      return true;
    }
    if (!frame || !frame->IsMain() || !sameViewOrigin(frame->GetURL().ToString(), url_)) {
      exception = "page event must come from the original main-frame origin";
      return true;
    }
    const auto text = args[0]->GetStringValue();
    if (text.empty() || text.size() > maxPayload || text.ToString().size() > maxPayload) {
      exception = "event size";
      return true;
    }
    auto packet = CefProcessMessage::Create(bridgeMessage);
    packet->GetArgumentList()->SetString(0, text);
    frame->SendProcessMessage(PID_BROWSER, packet);
    result = CefV8Value::CreateUndefined();
    return true;
  }
 private:
  const std::string url_;
  IMPLEMENT_REFCOUNTING(Post);
};

class Page final : public CefClient, public CefLifeSpanHandler, public CefRenderHandler,
                   public CefDisplayHandler, public CefRequestHandler, public CefContextMenuHandler,
                   public CefDialogHandler, public CefDownloadHandler, public CefPermissionHandler {
 public:
  Page(std::unique_ptr<Mapping> mapping, CefRefPtr<Resources> resources, unsigned w, unsigned h, std::string identity)
      : mapping_(std::move(mapping)), resources_(std::move(resources)), width_(static_cast<int>(w)),
        height_(static_cast<int>(h)), identity_(std::move(identity)) {}

  bool BeginOpen() {
    CefRequestContextSettings settings;
    pending_ = CefRequestContext::CreateContext(settings, resources_);
    if (pending_) return true;
    Fail();
    return false;
  }
  void AdvanceOpen() {
    if (!pending_ || !resources_->ready()) return;
    auto context = std::move(pending_);
    CefWindowInfo window;
    window.SetAsWindowless(CefWindowHandle{});
    CefBrowserSettings settings;
    settings.windowless_frame_rate = 60;
    settings.javascript_access_clipboard = STATE_DISABLED;
    settings.javascript_dom_paste = STATE_DISABLED;
    // CreateBrowserSync requires the request-context initialization callback
    // to have run, even when the new context uses no persistent cache.
    auto extra = CefDictionaryValue::Create();
    extra->SetString(bridgeEntry, resources_->url());
    if (!CefBrowserHost::CreateBrowserSync(window, this, resources_->url(), settings, extra, context)) Fail();
  }
  bool pending() const { return static_cast<bool>(pending_); }
  bool dead() const { return !pending_ && !browser_; }
  bool closed() const { return load(shared().closed) != 0; }
  bool failed() const { return load(shared().fail) != 0; }
  bool active() const { return browser_ && !closing_ && !closed() && !failed(); }
  void Close() {
    cancelPrompt();
    pending_ = nullptr;
    if (!browser_ || closing_) return;
    Focus(false);
    closing_ = true;
    // The close callback may clear browser_ before this invocation returns.
    auto host = browser_->GetHost();
    host->CloseBrowser(true);
  }
  void Focus(bool on) {
    if (!browser_ || closing_ || focused_ == on) return;
    focused_ = on;
    auto host = browser_->GetHost();
    if (!on) { pressed_ = 0; host->ImeCancelComposition(); }
    host->SetFocus(on);
  }
  void Deliver(const Input& in) {
    auto host = browser_->GetHost();
    if (in.type == Input::Ime) {
      if (!focused_) return;
      if (in.kind == DOMIRO_WEB_IME_CANCEL) host->ImeCancelComposition();
      const auto end = std::find(std::begin(in.text), std::end(in.text), 0);
      if (end == std::end(in.text)) return;
      const auto n = static_cast<int>(end - in.text); // UTF-16 code units on both platforms.
      if (in.kind == DOMIRO_WEB_IME_COMMIT) host->ImeCommitText(CefString(in.text, n), CefRange::InvalidRange(), 0);
      if (in.kind == DOMIRO_WEB_IME_UPDATE) {
        host->ImeSetComposition(CefString(in.text, n), {}, CefRange::InvalidRange(),
                                CefRange(std::clamp(in.start, 0, n), std::clamp(in.end, 0, n)));
      }
      return;
    }
    const unsigned mods = ((in.flags & DOMIRO_WEB_SHIFT) ? EVENTFLAG_SHIFT_DOWN : 0) |
                          ((in.flags & DOMIRO_WEB_CONTROL) ? EVENTFLAG_CONTROL_DOWN : 0) |
                          ((in.flags & DOMIRO_WEB_ALT) ? EVENTFLAG_ALT_DOWN : 0) |
                          ((in.flags & DOMIRO_WEB_META) ? EVENTFLAG_COMMAND_DOWN : 0);
    if (in.type == Input::Pointer) {
      CefMouseEvent event;
      event.x = in.x;
      event.y = in.y;
      event.modifiers = mods | pressed_;
      switch (in.kind) {
        case DOMIRO_WEB_POINTER_MOVE: case DOMIRO_WEB_POINTER_LEAVE:
          host->SendMouseMoveEvent(event, in.kind == DOMIRO_WEB_POINTER_LEAVE);
          return;
        case DOMIRO_WEB_POINTER_WHEEL:
          host->SendMouseWheelEvent(event, in.dx, in.dy);
          return;
        case DOMIRO_WEB_POINTER_DOWN: case DOMIRO_WEB_POINTER_UP: break;
        default: return;
      }
      unsigned flag;
      CefBrowserHost::MouseButtonType type;
      switch (in.button) {
        case DOMIRO_WEB_BUTTON_LEFT: flag = EVENTFLAG_LEFT_MOUSE_BUTTON; type = MBT_LEFT; break;
        case DOMIRO_WEB_BUTTON_MIDDLE: flag = EVENTFLAG_MIDDLE_MOUSE_BUTTON; type = MBT_MIDDLE; break;
        case DOMIRO_WEB_BUTTON_RIGHT: flag = EVENTFLAG_RIGHT_MOUSE_BUTTON; type = MBT_RIGHT; break;
        default: return;
      }
      const bool up = in.kind == DOMIRO_WEB_POINTER_UP;
      if (up) pressed_ &= ~flag; else pressed_ |= flag;
      event.modifiers = mods | pressed_;
      host->SendMouseClickEvent(event, type, up, 1);
      return;
    }
    if (in.type != Input::Key || !focused_) return;
    CefKeyEvent event;
    event.modifiers = mods;
    event.windows_key_code = static_cast<int>(in.vk);
#if defined(_WIN32)
    // Windows lParam layout (including extended scan and previous state bits).
    const UINT scan = MapVirtualKeyW(in.vk, MAPVK_VK_TO_VSC_EX);
    unsigned native = 1u | ((scan & 0xff) << 16);
    if (scan & 0xff00) native |= 1u << 24;
    if (in.repeat || !in.kind) native |= 1u << 30;
    if (!in.kind) native |= 1u << 31;
    event.native_key_code = static_cast<int>(native);
#else
    // Chromium expects the XKB hardware code here, not a keysym or VK.
    event.native_key_code = static_cast<int>(in.native);
    if (in.repeat) event.modifiers |= EVENTFLAG_IS_REPEAT;
    if (in.key <= 0xffff) event.character = event.unmodified_character = static_cast<char16_t>(in.key);
#endif
    event.type = in.kind ? KEYEVENT_RAWKEYDOWN : KEYEVENT_KEYUP;
    host->SendKeyEvent(event);
    if (in.kind && in.key && !(in.flags & (DOMIRO_WEB_CONTROL | DOMIRO_WEB_ALT | DOMIRO_WEB_META))) {
      if (in.key > 0xffff) {
        // A legacy CefKeyEvent carries only one code unit. Commit the pair together.
        host->ImeCommitText(CefString(in.text, 2), CefRange::InvalidRange(), 0);
        return;
      }
      event.type = KEYEVENT_CHAR;
      event.windows_key_code = static_cast<int>(in.key);
      event.character = event.unmodified_character = static_cast<char16_t>(in.key);
      host->SendKeyEvent(event);
    }
  }

  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
  CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
  CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
  CefRefPtr<CefDialogHandler> GetDialogHandler() override { return this; }
  CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
  CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }

  bool OnShowPermissionPrompt(CefRefPtr<CefBrowser> browser, uint64_t id, const CefString& origin,
                              uint32_t permissions, CefRefPtr<CefPermissionPromptCallback> callback) override {
    // Never turn a loopback decision into a LAN, media or combined grant.
    if (permissions == CEF_PERMISSION_TYPE_LOOPBACK_NETWORK && active() && browser_->IsSame(browser) &&
        resources_->mayPrompt(origin.ToString()) && !promptCallback_) {
      if (!loopback_ && prompt_.begin(identity_)) {
        promptId_ = id;
        promptCallback_ = callback;
        return true;
      }
      if (loopback_.value_or(false)) {
        callback->Continue(CEF_PERMISSION_RESULT_ACCEPT);
        return true;
      }
    }
    callback->Continue(CEF_PERMISSION_RESULT_DENY);
    return true;
  }
  void OnDismissPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t id, cef_permission_request_result_t) override {
    if (promptCallback_ && promptId_ == id) {
      promptCallback_ = nullptr;
      prompt_.cancel();
    }
  }
  void PollPermission() {
    if (!promptCallback_) return;
    const auto choice = prompt_.result();
    if (!choice) return;
    loopback_ = *choice;
    auto callback = std::move(promptCallback_);
    callback->Continue(*choice ? CEF_PERMISSION_RESULT_ACCEPT : CEF_PERMISSION_RESULT_DENY);
  }

  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override { browser_ = browser; }
  void OnBeforeClose(CefRefPtr<CefBrowser>) override {
    cancelPrompt();
    if (!closing_ && !closed()) Fail();
    browser_ = nullptr;
  }
  bool OnBeforeBrowse(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame,
                      CefRefPtr<CefRequest> request, bool, bool) override {
    const auto url = request->GetURL().ToString();
    return !frame->IsMain() || url.substr(0, url.find('#')) != resources_->url();
  }
  bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString&, const CefString&,
                     CefLifeSpanHandler::WindowOpenDisposition, bool, const CefPopupFeatures&, CefWindowInfo&,
                     CefRefPtr<CefClient>&, CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) override {
    return true;
  }
  bool OnOpenURLFromTab(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString& target,
                        CefRequestHandler::WindowOpenDisposition disposition, bool) override {
    const auto url = target.ToString();
    return disposition != CEF_WOD_CURRENT_TAB || url.substr(0, url.find('#')) != resources_->url();
  }
  void OnRenderProcessTerminated(CefRefPtr<CefBrowser>, CefRequestHandler::TerminationStatus,
                                 int, const CefString&) override {
    if (!closing_ && !closed()) Fail();
  }
  void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams>,
                           CefRefPtr<CefMenuModel> model) override { model->Clear(); }
  bool OnFileDialog(CefRefPtr<CefBrowser>, CefDialogHandler::FileDialogMode, const CefString&, const CefString&,
                    const std::vector<CefString>&, const std::vector<CefString>&, const std::vector<CefString>&,
                    CefRefPtr<CefFileDialogCallback> callback) override {
    callback->Cancel();
    return true;
  }
  bool CanDownload(CefRefPtr<CefBrowser>, const CefString&, const CefString&) override { return false; }
  bool OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem>, const CefString&,
                        CefRefPtr<CefBeforeDownloadCallback>) override { return true; }
  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                CefProcessId sender, CefRefPtr<CefProcessMessage> packet) override {
    if (sender != PID_RENDERER || packet->GetName() != bridgeMessage) return false;
    if (!active() || !browser_->IsSame(browser) || !frame->IsMain() ||
        !sameViewOrigin(frame->GetURL().ToString(), resources_->url()))
      return true;
    const auto args = packet->GetArgumentList();
    if (!args || args->GetSize() != 1 || args->GetType(0) != VTYPE_STRING) return true;
    auto& s = shared();
    const LONG last = load(s.last), next = (last + 1) % eventSlots;
    if (next == load(s.first)) return true;
    const auto text = args->GetString(0).ToString();
    if (text.empty() || text.size() > maxPayload || text.front() != '{') return true;
    auto& slot = s.events[last];
    slot.size = static_cast<unsigned>(text.size());
    std::memcpy(slot.json, text.data(), slot.size);
    store(s.last, next);
    return true;
  }
  void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override { rect = ViewRect(); }
  bool GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& screen) override {
    screen.device_scale_factor = 1;
    screen.rect = screen.available_rect = ViewRect();
    return true;
  }
  bool OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t type, const CefCursorInfo&) override {
    store(shared().cursor, type == CT_HAND ? 1 : type == CT_IBEAM ? 2 : 0);
    return true;
  }
  void OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList& dirty,
               const void* source, int w, int h) override {
    if (!active() || type != PET_VIEW || w != width_ || h != height_ || dirty.empty()) return;
    auto& s = shared();
    if (!enter(s)) { lostPaint_ = true; browser->GetHost()->Invalidate(PET_VIEW); return; }
    const auto copy = [&](int x, int y, int right, int bottom) {
      if (x >= right || y >= bottom) return;
      for (; y < bottom; ++y) {
        const auto offset = 4 * (y * w + x);
        const auto* bgra = static_cast<const unsigned char*>(source) + offset;
        auto* rgba = pixels(&s) + offset;
        for (int i = x; i < right; ++i, rgba += 4, bgra += 4) {
          rgba[0] = bgra[2]; rgba[1] = bgra[1]; rgba[2] = bgra[0]; rgba[3] = bgra[3];
          const int a = bgra[3];
          if (a != 255 && a != 0) {
            for (int channel = 0; channel < 3; ++channel)
              rgba[channel] = static_cast<unsigned char>(std::min(255, (255 * rgba[channel] + a / 2) / a));
          }
        }
      }
    };
    if (lostPaint_ || !load(s.frame)) copy(0, 0, w, h);
    else for (const auto& rect : dirty)
      copy(std::max(0, rect.x), std::max(0, rect.y), std::min(w, rect.x + rect.width), std::min(h, rect.y + rect.height));
    lostPaint_ = false;
    increment(s.frame);
    leave(s);
  }
 private:
  void cancelPrompt() {
    if (!promptCallback_) return;
    prompt_.cancel();
    auto callback = std::move(promptCallback_);
    callback->Continue(CEF_PERMISSION_RESULT_DENY);
  }
  LoopbackPrompt prompt_;
  std::optional<bool> loopback_;
  uint64_t promptId_{};
  CefRefPtr<CefPermissionPromptCallback> promptCallback_;
  Shared& shared() const { return *mapping_->data<Shared>(); }
  CefRect ViewRect() const { return CefRect(0, 0, width_, height_); }
  void Fail() { store(shared().fail, 1); }
  const std::unique_ptr<Mapping> mapping_;
  const CefRefPtr<Resources> resources_;
  const int width_, height_;
  const std::string identity_;
  CefRefPtr<CefRequestContext> pending_;
  CefRefPtr<CefBrowser> browser_;
  bool closing_{}, focused_{}, lostPaint_{};
  unsigned pressed_{};
  IMPLEMENT_REFCOUNTING(Page);
};

class App final : public CefApp, public CefBrowserProcessHandler, public CefRenderProcessHandler {
 public:
#if defined(_WIN32)
  ~App() override { if (owner_) CloseHandle(owner_); }
#endif
  bool Connect(std::wstring name) {
    name_ = std::move(name);
    if (name_.empty() || !control_.open(name_, sizeof(Control), true)) return false;
    const auto& s = *control_.data<Control>();
    if (s.version != protocol) return false;
#if defined(_WIN32)
    owner_ = OpenProcess(SYNCHRONIZE, FALSE, s.owner);
    return owner_ != nullptr;
#else
    owner_ = s.owner;
    return owner_ > 0 && owner_ == getppid();
#endif
  }
  CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
  CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override { return this; }
  void OnBeforeCommandLineProcessing(const CefString& type, CefRefPtr<CefCommandLine> command) override {
    if (!type.empty()) return;
    command->AppendSwitchWithValue("force-device-scale-factor", "1");
    command->AppendSwitch("disable-background-networking");
    command->AppendSwitch("disable-component-update");
    command->AppendSwitch("no-first-run");
#if defined(__linux__)
    command->AppendSwitchWithValue("gtk-version", "3");
#endif
  }
  void OnContextInitialized() override {
    // Defer even an empty shutdown until the CEF message loop is running.
    CefPostTask(TID_UI, new TickTask(this));
  }
  void OnBrowserCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDictionaryValue> extra) override {
    if (extra && extra->HasKey(bridgeEntry)) entries_.emplace(browser->GetIdentifier(), extra->GetString(bridgeEntry).ToString());
  }
  void OnBrowserDestroyed(CefRefPtr<CefBrowser> browser) override { entries_.erase(browser->GetIdentifier()); }
  void OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                        CefRefPtr<CefV8Context> context) override {
    if (!frame->IsMain()) return;
    const auto entry = entries_.find(browser->GetIdentifier());
    if (entry == entries_.end() || frame->GetURL().ToString() != entry->second) return;
    auto post = CefV8Value::CreateFunction("post", new Post(entry->second));
    if (!context->GetGlobal()->SetValue("__domiroPost", post, V8_PROPERTY_ATTRIBUTE_NONE)) return;
    CefRefPtr<CefV8Value> result;
    CefRefPtr<CefV8Exception> error;
    // Fixed bootstrap only. No IPC or ABI operation accepts page JavaScript.
    context->Eval(R"JS((post=>{delete window.__domiroPost;Object.defineProperty(window,'domiro',{value:Object.freeze({postMessage(value){post(JSON.stringify(value))}})})})(window.__domiroPost))JS",
                  "domiro:bridge", 1, result, error);
  }
 private:
  class TickTask final : public CefTask {
   public:
    explicit TickTask(App* app) : app_(app) {}
    void Execute() override { app_->Tick(); }
   private:
    CefRefPtr<App> app_;
    IMPLEMENT_REFCOUNTING(TickTask);
  };
  void Open(std::uint64_t id, const ViewDescription& desc) {
    if (!id || !desc.width || !desc.height || desc.width > maxSide || desc.height > maxSide || pages_.contains(id)) return;
    auto mapping = std::make_unique<Mapping>();
    if (!mapping->open(objectName(name_, L'v', id), sizeof(Shared) + pixelBytes(desc.width, desc.height), true))
      return; // The owner may already have destroyed the view before this command arrived.
    auto& s = *mapping->data<Shared>();
    if (load(s.closed)) return;
    const auto* end = static_cast<const char*>(std::memchr(desc.entry, 0, sizeof(desc.entry)));
    if (!end || !desc.archive ||
        (desc.network != DOMIRO_WEB_OFFLINE && desc.network != DOMIRO_WEB_BROWSER)) {
      store(s.fail, 1);
      return;
    }
    auto& saved = archives_[desc.archive];
    if (!saved) saved = Archive::Open(objectName(name_, L'a', desc.archive), desc.archiveBytes);
    auto resources = Resources::Open(saved, std::string(desc.entry, end), id, desc.network == DOMIRO_WEB_BROWSER);
    const auto* last = static_cast<const char*>(std::memchr(desc.identity, 0, sizeof(desc.identity)));
    if (!resources || !last || last == desc.identity) { store(s.fail, 1); return; }
    std::string label(desc.identity, last);
    label += " / ";
    label.append(desc.entry, end);
    for (auto& c : label) if (c < 32 || c > 126) c = '?';
    auto page = CefRefPtr<Page>(new Page(std::move(mapping), resources, desc.width, desc.height, std::move(label)));
    if (page->BeginOpen()) pages_.emplace(id, std::move(page));
  }
  bool Dispatch(const Command& command) {
    if (command.type == Command::Open) { Open(command.view, command.description); return true; }
    if (command.type != Command::Deliver) return true;
    const auto it = pages_.find(command.view);
    if (it == pages_.end()) return true;
    // Pause at a pending view rather than dropping input or reordering focus.
    if (it->second->pending() && !it->second->closed()) return false;
    if (!it->second->active()) return true;
    const auto& page = it->second;
    if (command.input.type != Input::Focus) { page->Deliver(command.input); return true; }
    if (command.input.kind) {
      if (focused_ && focused_ != page) focused_->Focus(false);
      focused_ = page;
      page->Focus(true);
    } else if (focused_ == page) {
      page->Focus(false);
      focused_ = nullptr;
    }
    return true;
  }
  void Tick() {
    auto& s = *control_.data<Control>();
#if defined(_WIN32)
    const bool stopping = load(s.stop) || WaitForSingleObject(owner_, 0) != WAIT_TIMEOUT;
#else
    // The adapter spawns us directly. Reparenting also detects an unclean exit.
    const bool stopping = load(s.stop) || getppid() != owner_;
#endif
    for (auto it = pages_.begin(); it != pages_.end();) {
      const auto& page = it->second;
      if (stopping || page->closed() || page->failed()) {
        if (focused_ == page) focused_ = nullptr;
        page->Close();
      } else {
        page->AdvanceOpen();
        page->PollPermission();
      }
      if (page->dead()) it = pages_.erase(it); else ++it;
    }
    if (stopping && pages_.empty()) { CefQuitMessageLoop(); return; }
    if (!stopping) {
      // Bound context creation and input work per slice so CEF can process
      // profile initialization, paint, and browser-close callbacks.
      for (int count = 0, opens = 0; count < 128 && opens < 4 && !load(s.stop); ++count) {
        const LONG read = load(s.read);
        if (read == load(s.write)) break;
        const auto& command = s.commands[read];
        if (command.type == Command::Open) ++opens;
        if (!Dispatch(command)) break;
        store(s.read, (read + 1) % commandSlots);
      }
    }
    CefPostDelayedTask(TID_UI, new TickTask(this), 8);
  }
  Mapping control_;
  std::wstring name_;
#if defined(_WIN32)
  HANDLE owner_{};
#else
  pid_t owner_{};
#endif
  std::unordered_map<std::uint64_t, CefRefPtr<Page>> pages_; // Browser UI thread only.
  std::unordered_map<std::uint64_t, std::shared_ptr<const Archive>> archives_;
  CefRefPtr<Page> focused_;
  std::unordered_map<int, std::string> entries_; // Renderer main thread only.
  IMPLEMENT_REFCOUNTING(App);
};

int RunBrowser(const CefMainArgs& args, const CefRefPtr<App>& app, CefSettings& settings, void* sandbox) {
  settings.windowless_rendering_enabled = true;
  settings.command_line_args_disabled = true;
  if (!CefInitialize(args, settings, app, sandbox)) {
    const int code = CefGetExitCode();
    return code ? code : 13;
  }
  CefRunMessageLoop();
  CefShutdown();
  return 0;
}
} // namespace

#if defined(_WIN32)
// Stock Windows CEF 158 provides the sandbox broker in bootstrap.exe. The
// renamed bootstrap loads this same-stem DLL for the browser and each child.
CEF_BOOTSTRAP_EXPORT int RunWinMain(HINSTANCE instance, LPWSTR, int, void* sandbox, cef_version_info_t*) {
  wchar_t image[MAX_PATH];
  const DWORD n = GetModuleFileNameW(nullptr, image, MAX_PATH);
  if (!n || n >= MAX_PATH) return 11;
  const auto separator = std::wstring_view(image, n).find_last_of(L"\\/");
  if (separator == std::wstring_view::npos) return 11;
  const std::wstring root(image, separator + 1);
  // Resolve the delayed CEF import from the authenticated sibling payload,
  // never from PATH or the calling player's working directory.
  if (!LoadLibraryExW((root + L"libcef.dll").c_str(), nullptr,
                      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) return 11;
  CefMainArgs args(instance);
  CefRefPtr<App> app(new App);
  const int child = CefExecuteProcess(args, app, sandbox);
  if (child >= 0) return child;
  auto command = CefCommandLine::CreateCommandLine();
  command->InitFromString(GetCommandLineW());
  const auto profile = command->GetSwitchValue("domiro-work").ToWString();
  if (!sandbox || profile.empty() || !app->Connect(command->GetSwitchValue("domiro-id").ToWString())) return 12;

  CefSettings settings;
  CefString(&settings.resources_dir_path) = root;
  CefString(&settings.locales_dir_path) = root + L"locales";
  CefString(&settings.root_cache_path) = profile;
  CefString(&settings.log_file) = profile + L"\\cef.log";
  return RunBrowser(args, app, settings, sandbox);
}
#else
// Chromium can change the stack canary in zygote children during CefExecuteProcess.
NO_STACK_PROTECTOR int main(int argc, char** argv) {
  CefMainArgs args(argc, argv);
  CefRefPtr<App> app(new App);
  const int child = CefExecuteProcess(args, app, nullptr);
  if (child >= 0) return child;

  auto command = CefCommandLine::CreateCommandLine();
  command->InitFromArgv(argc, argv);
  auto id = command->GetSwitchValue("domiro-id").ToWString();
  const auto profile = command->GetSwitchValue("domiro-work").ToWString();
  if (!validProfile(id, profile) || !app->Connect(std::move(id))) return 12;

  std::error_code ec;
  const auto image = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (ec || !image.is_absolute()) return 11;
  const auto root = image.parent_path();
  CefSettings settings;
  CefString(&settings.browser_subprocess_path) = image.native();
  CefString(&settings.resources_dir_path) = root.native();
  CefString(&settings.locales_dir_path) = (root / "locales").native();
  // Only installation state lives here; each request context stays in memory.
  CefString(&settings.root_cache_path) = profile;
  CefString(&settings.log_file) = profile + L"/cef.log";
  // The broker argument is Windows-only; Linux uses Chromium's namespace sandbox.
  return RunBrowser(args, app, settings, nullptr);
}
#endif
