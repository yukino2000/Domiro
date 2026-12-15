// SPDX-License-Identifier: MIT
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include "presentation.hpp"
#include "live.hpp"
#include "win32_present.hpp"
#include "win32_input_region.hpp"
#include "win32.hpp"
#include "overlay_layers_win.hpp"
#include "windows_wallpaper.hpp"
#include "windows_frame_pacing.hpp"
#include "windows_render_worker.hpp"
#include "windows_desktop_coverage.hpp"
#include "web_damage.hpp"
#include "../ui-panel/toss_surface_win32.hpp"
#include "windows_surface_input.hpp"
#include <exception>
#include <mutex>
#include <thread>
#include <iostream>
#include <system_error>
#include <vector>
#ifdef DOMIRO_WIN_OCCLUSION_SMOKE
#include <fstream>
#endif

namespace domiro::player {
namespace {
using FrameScope = WindowsFrameTrace::FrameScope;
using FrameKind = WindowsFrameTrace::Kind;
using FrameSpan = WindowsFrameTrace::SpanScope;
using FrameStage = WindowsFrameTrace::Stage;

class TossTraceRegistration {
public:
    explicit TossTraceRegistration(WindowsFrameTrace& trace) : installed_(trace.profiling()) {
        if (installed_) panel::tossPaintObserver = {&trace, enabled, observe};
    }
    ~TossTraceRegistration() { if (installed_) panel::tossPaintObserver = {}; }
private:
    static bool enabled(void* context) noexcept {
        return static_cast<WindowsFrameTrace*>(context)->profiling();
    }
    static void observe(void* context, const panel::TossPaintSample& sample) noexcept {
        static constexpr FrameStage popupStages[]{
            FrameStage::TossClear, FrameStage::TossDrawImage, FrameStage::TossFlush,
            FrameStage::TossUpload, FrameStage::TossMove
        };
        static constexpr FrameStage embeddedStages[]{
            FrameStage::EmbeddedClear, FrameStage::EmbeddedDrawImage, FrameStage::EmbeddedFlush
        };
        auto& trace = *static_cast<WindowsFrameTrace*>(context);
        FrameScope frame(trace, FrameKind::Toss, sample.start);
        if (sample.embedded) trace.record(FrameStage::EmbeddedTransform, 0, sample.start, sample.end);
        for (std::size_t i = 0; i < sample.count; ++i) {
            const auto& item = sample.phases[i];
            const auto stage = static_cast<std::size_t>(item.stage);
            if (sample.embedded && item.stage == panel::TossPaintStage::GpuTransform)
                trace.record(FrameStage::EmbeddedGpuTransform, 0, item.start, item.end);
            else if (sample.embedded && item.stage == panel::TossPaintStage::Readback)
                trace.record(FrameStage::EmbeddedReadback, 0, item.start, item.end);
            else if (sample.embedded && stage < std::size(embeddedStages))
                trace.record(embeddedStages[stage], 0, item.start, item.end);
            else if (!sample.embedded && stage < std::size(popupStages))
                trace.record(popupStages[stage], -1, item.start, item.end);
        }
        frame.finish(sample.end);
    }
    const bool installed_;
};

constexpr UINT finish = WM_APP + 2, updatePanel = WM_APP + 3, frameWake = WM_APP + 4;
constexpr UINT repaintEmbedded = WM_APP + 5;
constexpr UINT renderReady = WM_APP + 6, renderRequests = WM_APP + 7;
constexpr UINT webReady = WM_APP + 8;
constexpr UINT_PTR revealTimer = 2, wallpaperTimer = 3;
constexpr UINT_PTR surfaceInputTimer = 5;
constexpr ULONGLONG recoveryMs = 5000;
constexpr auto sceneClass = L"Domiro.Player.Scene";
constexpr auto pumpClass = L"Domiro.Player.Run";

// Public DWM state does not attest to arbitrary applications' opacity.
// Only a known opaque peer painted by this renderer can prove coverage.
struct Dwm {
    HMODULE dll = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    decltype(&DwmGetWindowAttribute) get = dll ?
        reinterpret_cast<decltype(get)>(GetProcAddress(dll, "DwmGetWindowAttribute")) : nullptr;
    decltype(&DwmSetWindowAttribute) set = dll ?
        reinterpret_cast<decltype(set)>(GetProcAddress(dll, "DwmSetWindowAttribute")) : nullptr;
    ~Dwm() { if (dll) FreeLibrary(dll); }
};
const Dwm& dwm() { static const Dwm api; return api; }

bool enable_opaque_proof(HWND hwnd) {
    if (!dwm().set) return false;
    const BOOL disable_transitions = TRUE;
    const DWORD no_rounding = 1; // DWMWCP_DONOTROUND.
    constexpr DWORD corner_preference = 33; // DWMWA_WINDOW_CORNER_PREFERENCE (Windows 11).
    return SUCCEEDED(dwm().set(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable_transitions, sizeof(disable_transitions))) &&
           SUCCEEDED(dwm().set(hwnd, corner_preference, &no_rounding, sizeof(no_rounding)));
}

bool client_screen_rect(HWND hwnd, RECT& bounds) {
    if (!GetClientRect(hwnd, &bounds) || bounds.right <= 0 || bounds.bottom <= 0) return false;
    POINT a{0, 0}, b{bounds.right, bounds.bottom};
    if (!ClientToScreen(hwnd, &a) || !ClientToScreen(hwnd, &b)) return false;
    bounds = {a.x, a.y, b.x, b.y};
    return true;
}

bool includes(const RECT& cover, const RECT& target) {
    return cover.left <= target.left && cover.top <= target.top &&
           cover.right >= target.right && cover.bottom >= target.bottom;
}

bool above(HWND cover, HWND behind) {
    auto w = behind;
    for (unsigned i = 0; i < 1024; ++i) {
        w = GetWindow(w, GW_HWNDPREV);
        if (!w || w == behind) return false;
        if (w == cover) return true;
    }
    return false;
}

#ifdef DOMIRO_WIN_OCCLUSION_SMOKE
bool private_smoke_desktop() {
    wchar_t name[128]{};
    return GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, name, sizeof(name), nullptr) &&
           std::wstring_view(name).find(L"DomiroOcclusionSmoke-") == 0;
}
void smoke_draw(const std::string& id, const Frame& frame) {
    if (!private_smoke_desktop()) return;
    wchar_t path[4096]{};
    const auto size = GetEnvironmentVariableW(L"DOMIRO_OCCLUSION_SMOKE_LOG", path, 4096);
    if (size == 0 || size >= 4096) return;
    std::size_t pixels = 0, left = 0;
    for (int y = 0; y < frame.height; ++y)
        for (int x = 0; x < frame.width; ++x)
            if (frame.pixels[static_cast<std::size_t>(y) * frame.width + x].a) {
                ++pixels;
                if (x < frame.width / 2) ++left;
            }
    std::ofstream out(std::filesystem::path(path), std::ios::app);
    out << id << ' ' << pixels << ' ' << left << '\n';
}
#endif

constexpr auto inputClass = L"Domiro.Player.OverlayInput";
LRESULT CALLBACK input_proc(HWND, UINT, WPARAM, LPARAM);

struct RunWindows;
struct Window {
    const Surface& config;
    RunWindows& run;
    HWND hwnd = nullptr;
    HWND input = nullptr;
    RetainedEmbeddedLayer embedded;
    RECT visualBounds{};
    RECT embeddedInteractive{};
    std::optional<std::array<POINT,4>> embeddedQuad;
    OverlayAdmission admission;
    std::vector<std::uint32_t> maskOwners;
    Frame frame{};
    LayeredFrameUploader sceneUpload;
    Win32InputRegion hitRegion;
    const std::vector<std::uint8_t>* hitMask=nullptr; // Owned by admission.
    RECT historyRoi{};
    bool dirty = true;
    bool sizePending = false;
    bool provesOpacity = false, painted = false, occluded = false;
    HWND parent = nullptr;
    bool shown = true;
    ULONGLONG recoverBy = 0;
    bool mounted = false, temporalPending = false;
    int requestedWidth = 0, requestedHeight = 0;
    std::uint64_t epoch = 1, requested = 0, presented = 0;
    std::optional<Camera> presentedCamera;
    std::shared_ptr<const std::vector<Triangle>> presentedGeometry;
    std::uint64_t presentedRevision=0;
    std::shared_ptr<const CanvasRgbaFrame> presentedWeb;
    bool deferredWeb=false;
    std::unique_ptr<SurfaceInput> events;
};

bool hits_embedded(const Window& w, POINT point) {
    if (!PtInRect(&w.embeddedInteractive, point)) return false;
    if (!w.embeddedQuad) return true;
    bool positive = false, negative = false;
    const auto& quad = *w.embeddedQuad;
    for (std::size_t i = 0; i < quad.size(); ++i) {
        const auto a = quad[i], b = quad[(i + 1) % quad.size()];
        const auto side = (std::int64_t(b.x) - a.x) * (point.y - a.y) -
                          (std::int64_t(b.y) - a.y) * (point.x - a.x);
        positive |= side > 0;
        negative |= side < 0;
    }
    return positive != negative;
}

void create_surface(Window& w, WallpaperPlacement placement);

WallpaperPlacement find_wallpaper_placement() {
#ifdef DOMIRO_WIN_OCCLUSION_SMOKE
    if (private_smoke_desktop()) return {FindWindowW(L"Domiro.OcclusionSmoke.Parent", nullptr)};
#endif
    return wallpaper_placement();
}

bool has_wallpaper_parent(const Window& w) {
    return w.hwnd && w.parent && IsWindow(w.parent) && GetAncestor(w.hwnd, GA_PARENT) == w.parent;
}

bool place_wallpaper(const Window& w, HWND after) {
    if (!has_wallpaper_parent(w) || (after && GetAncestor(after, GA_PARENT) != w.parent)) return false;
    if (GetWindow(w.hwnd, GW_HWNDPREV) == after) return true;
    return SetWindowPos(w.hwnd, after ? after : HWND_TOP, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE;
}

void sync_input(Window& w, bool show) {
    if (!w.input) return;
    if (!show || !w.presented || IsIconic(w.hwnd)) {
        ShowWindow(w.input, SW_HIDE);
        return;
    }
    POINT point{};
    check(ClientToScreen(w.hwnd, &point) && SetWindowPos(w.input, nullptr, point.x, point.y, 0, 0,
          SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW), "cannot position overlay input surface");
}

struct RunWindows {
    Live& live;
    const Surface& config;
    std::vector<Window> windows;
    HWND pump = nullptr;
    std::mutex surfaceMutex;
    struct Mounted { SurfaceDescriptor descriptor; HWND hwnd, parent; };
    std::vector<std::optional<Mounted>> attached;
    struct HeldPointer {
        Window& surface;
        HWND hwnd;
        POINT last;
        std::optional<POINT> pending;
        double pixelOffset;
    };
    std::optional<HeldPointer> capture;
    bool gripFramePending = false;
    WindowsFramePacer framePacer;
    WindowsFrameTrace frameTrace;
    LONGLONG frameDeadline = 0;
    bool closing = false, initialized = false;
    bool waitingReveal = false;
    std::exception_ptr failure;
    std::unique_ptr<WindowsRenderWorker> renderer;
    WindowsRenderWorker::Requests requests;
    std::shared_ptr<const WindowsRenderScene> snapshot;
    // A single surface has ordered submissions. Keep a worker-owned base
    // and two recyclable immutable poses until another geometry writer acts.
    bool indexedFrames = false;
    bool shaderPose = false;
    std::shared_ptr<PlaybackScene::IndexedFrame> pose, sparePose;
    std::shared_ptr<const std::vector<Triangle>> pickGeometry;
    std::uint64_t pickPose=0, pickStatic=0;
    std::uint64_t sceneRevision=1;
    WebProjection projection;
    bool web_ready(const WindowsRenderScene& frame) {
        if (!frame.geometry) return true;
        return projection.ready(live,[&](const auto& receiver){
            return std::any_of(windows.begin(),windows.end(),[&](const auto& other){
                const auto* camera=live.currentCamera(other.config);
                if (!camera || !other.requestedWidth || !other.requestedHeight) return true;
                return projection.web_in_view(live,receiver,*frame.geometry,CameraView(*camera,{other.requestedWidth,other.requestedHeight}));
            });
        });
    }
    std::shared_ptr<const RenderDevice> renderDevice;
    std::uint64_t serial = 0;
    bool requestsPosted = false, presenting = false;
    ULONGLONG nextRegionSync=0;
    bool renderDeferred = false;
    bool embeddedQueued = false;
    bool embeddedPending = false;
    bool embeddedMounted = false;
    const bool vertexShaders, pointMeshes, maskedPicking;

    RunWindows(Live& live, const Surface& config) : live(live), config(config),
        framePacer(live.targetFps, frameWake), frameTrace(live.targetFps, framePacer.frequency()),
        vertexShaders(live.rich && !live.rich->scene.models.empty()),
        pointMeshes(live.rich && std::any_of(live.rich->scene.triangles.begin(),live.rich->scene.triangles.end(),
            [](const auto& row) { return row.point_count!=0; })),
        maskedPicking(live.scene.hasGrabs() && live.rich && (vertexShaders || pointMeshes ||
            std::any_of(live.rich->scene.materials.begin(), live.rich->scene.materials.end(),
                [](const auto& material) { return material.alpha_cutoff.has_value() ||
                    (material.vertex_color_as_albedo && material.blend) ||
                    (material.shader && (material.shader->code->uses_discard ||
                        material.shader->code->spatial_color.sample_coverage() ||
                        material.shader->code->spatial_wireframe ||
                        material.shader->code->spatial_fragment_depth ||
                        material.shader->code->occlusion_visual_only() ||
                        material.shader->code->spatial_depth_prepass_alpha ||
                        material.shader->code->stencil.op!=SpatialStencilOp::None)); }))) {
        windows.reserve(1 + config.secondary.size());
        windows.push_back({config, *this});
        for (const auto& surface : config.secondary) windows.push_back({surface, *this});
        attached.resize(windows.size());
    }
    ~RunWindows() {
        closing = true;
        live.applyMarker = {};
        live.releaseSceneCapture = {};
        live.mountEmbedded = {};
        stop_timer();
        renderer.reset(); // Destroy GPU resources on their owner before HWND teardown.
        stop_reveal_timer();
        live.popups.clear();
        if (capture) finish_capture(capture->hwnd, true);
        for (auto it = windows.rbegin(); it != windows.rend(); ++it) {
            if (it->events) it->events->proxy.reset();
            if (it->input) DestroyWindow(it->input);
            if (it->hwnd) DestroyWindow(it->hwnd);
        }
        if (pump) DestroyWindow(pump);
    }

    HWND primary() const { return windows.front().hwnd; }
    std::optional<SurfaceDescriptor> current_surface(std::size_t index) {
        const std::lock_guard lock(surfaceMutex);
        const auto& mounted = attached.at(index);
        if (!mounted || !IsWindow(mounted->hwnd) ||
            (mounted->parent && GetAncestor(mounted->hwnd, GA_PARENT) != mounted->parent)) return std::nullopt;
        return mounted->descriptor;
    }
    void publish_surface(Window& w, bool mounted) {
        w.mounted = mounted;
        w.sizePending = false;
        const std::lock_guard lock(surfaceMutex);
        auto& descriptor = attached.at(&w - windows.data());
        if (mounted) descriptor = Mounted{{w.config.id, w.config.layer == "regular" ? "window" : w.config.layer,
                                           w.frame.width, w.frame.height}, w.hwnd, w.parent};
        else descriptor.reset();
    }
    void publish_presented_size(Window& w) {
        if (!w.sizePending || w.recoverBy) return;
        w.sizePending = false;
        const std::lock_guard lock(surfaceMutex);
        auto& mounted = attached.at(&w - windows.data());
        if (mounted && mounted->hwnd == w.hwnd) {
            mounted->descriptor.width = w.frame.width;
            mounted->descriptor.height = w.frame.height;
        }
    }
    void detach_wallpaper(Window& w) {
        if (w.mounted) invalidate_request(w);
        w.dirty = true;
        w.occluded = false;
        if (closing || !initialized || w.recoverBy) return;
        w.recoverBy = GetTickCount64() + recoveryMs;
        publish_surface(w, false);
    }
    void recover_wallpapers() {
        const auto placement = find_wallpaper_placement();
        auto after = placement.icons;
        // Keep this Run's wallpapers in their original stacking order. Only
        // reposition if the icon host or actual sibling order has changed.
        for (auto it = windows.rbegin(); it != windows.rend(); ++it) {
            auto& w = *it;
            if (w.config.layer != "wallpaper") continue;
            if (has_wallpaper_parent(w) && placement.parent == w.parent &&
                (!placement.icons || place_wallpaper(w, after))) {
                after = w.hwnd;
                if (w.recoverBy) {
                    check(GetTickCount64() < w.recoverBy, "Explorer wallpaper plane lost; recovery timed out");
                    refresh(w, true);
                }
                continue;
            }
            // A child can be detached before its destroy message.
            detach_wallpaper(w);
            if (w.hwnd) check(DestroyWindow(w.hwnd), "cannot destroy detached wallpaper surface");
            check(GetTickCount64() < w.recoverBy, "Explorer wallpaper plane lost; recovery timed out");
            if (!placement.parent) continue;
            try {
                create_surface(w, {placement.parent, after});
                after = w.hwnd;
                refresh(w, true);
            } catch (...) {
                // Retry only a lost replacement; genuine renderer/creation failures surface.
                const auto current = find_wallpaper_placement();
                if (current.parent == placement.parent && current.icons == placement.icons) throw;
                return;
            }
        }
    }
    void close() {
        if (closing) return;
        closing = true;
        if (renderer) renderer->stop();
        stop_timer();
        stop_reveal_timer();
        if (pump) KillTimer(pump, wallpaperTimer);
        if (pump) KillTimer(pump, surfaceInputTimer);
        PostQuitMessage(0);
    }
    void fail() {
        if (!failure) failure = std::current_exception();
        close();
    }
    void stop_timer() {
        if (!framePacer.running()) return;
        framePacer.stop();
        if (frameTrace) frameTrace.stop(WindowsFramePacer::now());
    }
    void stop_reveal_timer() {
        if (waitingReveal) KillTimer(pump, revealTimer);
        waitingReveal = false;
    }
    void schedule_reveal() {
        if (closing) return;
        for (const auto& w : windows) {
            if (w.dirty && w.occluded && w.hwnd && IsWindowVisible(w.hwnd)) {
                if (!waitingReveal) waitingReveal = SetTimer(pump, revealTimer, 100, nullptr) != 0;
                return;
            }
        }
        stop_reveal_timer();
    }
    bool covered(const Window& wallpaper) const {
        if (!dwm().get || wallpaper.config.layer != "wallpaper") return false;
        const auto base = GetAncestor(wallpaper.hwnd, GA_ROOT);
        RECT target{};
        if (!base || base == wallpaper.hwnd || !IsWindowVisible(base) || IsIconic(base) ||
            !client_screen_rect(wallpaper.hwnd, target)) return false;
        for (const auto& cover : windows) {
            const auto hwnd = cover.hwnd;
            if (!cover.provesOpacity || !cover.painted || !hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) continue;
            const auto ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            if ((ex & (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP)) ||
                (style & (WS_CHILD | WS_CAPTION | WS_THICKFRAME))) continue;
            RECT region{};
            if (GetWindowRgnBox(hwnd, &region) != ERROR) continue; // A custom region is not certified.
            DWORD cloaked = 0;
            RECT client{}, frame{};
            if (!client_screen_rect(hwnd, client) || !includes(client, target) ||
                client.right - client.left != cover.frame.width || client.bottom - client.top != cover.frame.height ||
                FAILED(dwm().get(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || cloaked ||
                FAILED(dwm().get(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) ||
                !includes(frame, target) || !above(hwnd, base)) continue;
            return true;
        }
        return false;
    }
    bool temporal_pending(const Window& w) const {
        return !w.occluded && w.hwnd && w.temporalPending &&
               IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd);
    }
    bool frame_needed() const {
        return capture || gripFramePending || live.active() ||
               std::any_of(windows.begin(), windows.end(), [&](const Window& w) { return temporal_pending(w); });
    }
    void schedule() {
        if (closing || framePacer.running() || !frame_needed()) return;
        framePacer.start(pump);
        if (frameTrace) frameTrace.start(WindowsFramePacer::now(), framePacer.high_resolution());
    }
    void advance_frame() {
        if (!framePacer.running()) return;
        if (!frame_needed()) { stop_timer(); return; }
        const auto wake = WindowsFramePacer::now();
        if (wake < framePacer.deadline()) { framePacer.arm(); return; }
        const auto skippedBefore = framePacer.begin_frame(wake);
        frameDeadline = framePacer.deadline();
        FrameScope frame(frameTrace, FrameKind::Paced, wake, frameDeadline, skippedBefore);
        sample_capture();
        FrameSpan update(frameTrace, FrameStage::SceneUpdate);
        bool dirty = live.update();
        for (auto& w : windows)
            if (w.events && w.config.layer=="regular") w.events->layout();
        update.finish();
        const bool gripDirty=std::exchange(gripFramePending,false);
        if (dirty && live.cameraOnlyFrame) ++sceneRevision;
        if (gripDirty || (dirty && !live.cameraOnlyFrame)) refresh_scene(!gripDirty && live.webOnlyFrame);
        else for (auto& w : windows) {
            // Camera is part of the request, not the frozen scene. Keep geometry
            // and materials resident; don't starve unrelated temporal refinement.
            if (!(dirty && live.views.cameraChanged(w.config.viewport)) &&
                (w.requested || !temporal_pending(w))) continue;
            w.dirty = true;
            refresh(w);
        }
        const auto deadline = std::exchange(frameDeadline, 0);
        const bool more = !closing && frame_needed();
        const auto done = WindowsFramePacer::now();
        const auto skippedAfter = more ? framePacer.complete_frame(wake, done) : 0;
        if (frameTrace) frameTrace.tick(deadline, wake, done, skippedBefore, skippedAfter);
        if (more) framePacer.arm();
        else stop_timer();
        frame.finish(done, skippedAfter);
    }
    bool owns_embedded(const Window& w) const { return &w == &windows.front() && !live.embeddedPanels.empty(); }

    void mount_embedded(Window& w) {
        if (!owns_embedded(w) || embeddedMounted) return;
        const auto input = w.input;
        check(w.config.layer == "overlay" && w.config.transparent && input,
              "embedded panels require the primary transparent overlay");
        live.mountEmbedded = [this, input](const std::string& name, panel::AnchorRect rect,
                std::shared_ptr<const panel::Definition> def, panel::Emit emit) {
            return panel::mount_embedded_win32(input, rect, name, std::move(def), std::move(emit),
                                              [this] { queue_embedded(); });
        };
        live.mountEmbeddedPanels();
        embeddedMounted = true;
    }

    bool route_embedded(Window& w, UINT msg, WPARAM a, LPARAM b) {
        if (closing || !embeddedMounted || !owns_embedded(w)) return false;
        const auto found = live.popups.find(live.embeddedPanels.begin()->first);
        return found != live.popups.end() && panel::embedded_win32_pointer(*found->second, w.input, msg, a, b);
    }

    void queue_embedded() noexcept {
        embeddedPending = true;
        if (!closing && !embeddedQueued && PostMessageW(pump, repaintEmbedded, 0, 0)) embeddedQueued = true;
    }

    // The input host has a native region but no bitmap. Keep native controls
    // focusable there and put their snapshot in the sole visual upload.
    void update_input_region(Window& w) {
        FrameSpan upload(frameTrace, FrameStage::InputUpload, &w - windows.data());
        const auto area = layer_rect(w.admission.bounds());
        const auto* mask = !w.hitMask || IsRectEmpty(&area) ? nullptr :
            w.hitMask->data() + static_cast<std::size_t>(area.top) * w.frame.width + area.left;
        w.hitRegion.update(w.input, area, mask, w.frame.width,
                           w.embeddedQuad ? RECT{} : w.embeddedInteractive,
                           w.embeddedQuad ? &*w.embeddedQuad : nullptr);
    }

    void compose_embedded(Window& w, RECT& damage) {
        const auto surface = &w - windows.data();
        auto& layer = w.embedded;
        const bool resized = reset_layer_extent(layer.image, w.frame);
        FrameScope frame(frameTrace, FrameKind::PanelUpdate);
        if (resized || embeddedPending) {
            // Clear before native snapshot messages so a new invalidation is
            // not lost if it arrives during the snapshot.
            embeddedPending = false;
            panel::EmbeddedFrame pixels{};
            const auto& id = live.embeddedPanels.begin()->first;
            if (const auto p = live.popups.find(id); p != live.popups.end()) {
                FrameSpan snapshot(frameTrace, FrameStage::EmbeddedSnapshot, surface);
                pixels = panel::embedded_win32_frame(*p->second);
                const auto changed = layer.capture(pixels.pixels, pixels.bounds, pixels.stride);
                damage = layer_union(damage, changed);
            } else damage = layer_union(damage, layer.capture(nullptr, {}, 0));
            w.embeddedInteractive = pixels.interactive ? layer.bounds : RECT{};
            w.embeddedQuad = pixels.interactive ? pixels.input_quad : std::nullopt;
        }
        FrameSpan composite(frameTrace, FrameStage::EmbeddedComposite, surface);
        layer.compose(w.frame, damage);
    }

    void repaint_embedded(Window& w) {
        if (!embeddedPending || w.frame.pixels.empty()) return;
        RECT damage{};
        compose_embedded(w, damage);
        update_input_region(w);
        FrameSpan upload(frameTrace, FrameStage::VisualUpload, &w - windows.data());
        w.sceneUpload.upload(w.hwnd, w.embedded.image, damage);
    }

    // Geometry, owner IDs and final pixels belong to one worker submission.
    void present_layered(Window& w, const Camera* camera, const std::vector<Triangle>& geometry,
                         LONGLONG deadline, LONGLONG drawStart, LONGLONG drawEnd,
                         std::optional<RECT> colorBounds = {}, std::optional<RECT> patch = {}) {
        const auto surface = &w - windows.data();
        FrameSpan partition(frameTrace, FrameStage::InputPartition, surface);
        RECT alpha{};
        if (colorBounds) {
            const RECT extent{0, 0, w.frame.width, w.frame.height};
            IntersectRect(&alpha, &*colorBounds, &extent);
        } else alpha = scene_alpha_bounds(w.frame);
        if (patch) alpha=layer_union(w.visualBounds,alpha);
        auto visualDamage = patch ? *patch : layer_union(w.visualBounds, alpha);
        w.visualBounds = alpha;
        if (w.input) {
            const auto& grants = live.overlayPickRanges;
            if (!grants.empty()) {
                const overlay_detail::PixelBox box{static_cast<int>(alpha.left), static_cast<int>(alpha.top),
                    static_cast<int>(alpha.right) - 1, static_cast<int>(alpha.bottom) - 1};
                if (!w.maskOwners.empty())
                    w.hitMask = &w.admission.build_masked(w.frame, w.maskOwners, geometry.size(), grants, &box);
                else {
                    check(camera != nullptr, "overlay grants require a camera");
                    w.hitMask = &w.admission.build(w.frame, *camera, geometry, grants, &box);
                }
            }
        }
        partition.finish();
        const auto partitionEnd = frameTrace ? WindowsFramePacer::now() : drawEnd;
        if (owns_embedded(w)) compose_embedded(w, visualDamage);
        if (w.input) update_input_region(w);
        FrameSpan upload(frameTrace, FrameStage::VisualUpload, surface);
        const auto& visual = owns_embedded(w) ? w.embedded.image : w.frame;
        const bool submitted = w.sceneUpload.upload(w.hwnd, visual, visualDamage);
        upload.finish();
        if (frameTrace && submitted)
            frameTrace.submit(surface, WindowsFramePacer::now(), IsWindowVisible(w.hwnd),
                              deadline, drawStart, drawEnd, partitionEnd);
    }

    void invalidate_request(Window& w) {
        w.presentedWeb.reset();
        w.deferredWeb=false;
        ++w.epoch;
        w.requested = 0;
        w.temporalPending = false;
        const auto index = static_cast<std::size_t>(&w - windows.data());
        requests[index].reset();
        if (renderer) renderer->cancel_pending(index);
        w.dirty = true;
    }

    std::shared_ptr<const WindowsRenderScene> render_snapshot() {
        if (!snapshot) {
            auto next = std::make_shared<WindowsRenderScene>();
            const bool localModels = shaderPose && renderDevice && renderDevice->backend==RenderBackend::Vulkan;
            const bool retain = indexedFrames && !live.motion.translated() &&
                (live.scene.poseOnlyGeometry() || (localModels && live.scene.indexedModelGeometry()));
            if (!live.rich || live.scene.hasGrabs() || (live.web && !live.webFrames.empty())) {
                if (!retain || !pickGeometry || pickPose!=live.scene.poseRevision() ||
                    pickStatic!=live.scene.staticRevision()) {
                    pickGeometry=std::make_shared<const std::vector<Triangle>>(live.renderGeometry());
                    pickPose=live.scene.poseRevision();
                    pickStatic=live.scene.staticRevision();
                }
                next->geometry=pickGeometry;
            }
            if (live.rich) {
                if (indexedFrames && !retain) {
                    indexedFrames = false;
                    pose.reset();
                    sparePose.reset();
                }
                if (indexedFrames) {
                    if (!pose || pose->revision != live.scene.poseRevision()) {
                        pose.swap(sparePose);
                        // No other thread may acquire a new reference once
                        // the last pending/loaded snapshot has been released.
                        if (!pose || pose.use_count()!=1) pose = std::make_shared<PlaybackScene::IndexedFrame>();
                        live.scene.captureIndexedFrame(*pose,localModels);
                    }
                    next->indexed = pose;
                    if (live.scene.staticRevision()) {
                        next->models=live.rich->scene.models;
                        live.scene.copyShaderModels(next->models);
                    }
                } else {
                    live.syncRichGeometry();
                    next->triangles = live.rich->scene.triangles;
                    next->models = live.rich->scene.models;
                    next->modelVertices = live.rich->scene.model_vertices;
                    next->particleCollisionPose = live.rich->scene.particle_collision_pose;
                }
                next->materials = live.rich->scene.materials;
                if(live.properties.hasLightTargets())next->lightPose.emplace(live.rich->scene);
                next->canvasItems = live.canvasDraws();
                next->webFrames = live.webFrames;
                next->shaderHosts.emplace(live.rich->scene);
            }
            snapshot = std::move(next);
        }
        return snapshot;
    }

    void flush_requests() {
        WindowsRenderWorker::Requests batch;
        requestsPosted = false;
        requests.swap(batch);
        renderer->request(std::move(batch));
    }

    void local_web_request(const Window& w, WindowsFrameRequest& request) const {
        const auto& frame=*request.scene;
        if (!w.presentedWeb || w.presentedRevision!=sceneRevision || w.requested || presenting ||
            w.frame.width!=request.width || w.frame.height!=request.height ||
            !renderDevice || !w.config.transparent ||
            windows.size()!=1 || request.maskPick || !w.maskOwners.empty() || !request.camera ||
            !frame.geometry || !frame.canvasItems.empty() || !request.cameraPost.empty()) return;
        const CameraView view(*request.camera,{request.width,request.height});
        request.region=projection.damage(live,frame.webFrames,*frame.geometry,view,w.presentedWeb);
        if (request.region) request.patchBase=w.presented;
    }

    void refresh(Window& w, bool force = false) {
        if (!renderer || closing || !w.dirty || !w.hwnd || IsIconic(w.hwnd) ||
            (!force && !IsWindowVisible(w.hwnd))) return;
        if (w.config.layer == "wallpaper" && !has_wallpaper_parent(w)) {
            detach_wallpaper(w);
            return;
        }
        w.occluded = !(force && !IsWindowVisible(w.hwnd)) && covered(w);
        if (w.occluded) {
            schedule_reveal();
            if (waitingReveal) return;
            w.occluded = false; // No retry timer: never strand pending work.
        }
        RECT client{};
        if (!GetClientRect(w.hwnd, &client)) {
            if (w.config.layer == "wallpaper" && !has_wallpaper_parent(w)) {
                detach_wallpaper(w);
                return;
            }
            throw std::runtime_error("cannot read surface client extent");
        }
        live.views.setExtent(w.config.viewport,{client.right,client.bottom},GetDpiForWindow(w.hwnd)/96.0);
        if (client.right <= 0 || client.bottom <= 0) return;
        if (w.requestedWidth != client.right || w.requestedHeight != client.bottom) {
            invalidate_request(w);
            w.historyRoi = {};
        }
        w.requestedWidth = client.right;
        w.requestedHeight = client.bottom;
        const auto index = static_cast<std::size_t>(&w - windows.data());
        const auto* camera = live.currentCamera(w.config);
        check(!live.rich || camera, "render scene requires a camera");
        const auto& frame=render_snapshot();
        if (!web_ready(*frame)) return;
        w.deferredWeb=false;
        requests[index] = WindowsFrameRequest{index, ++serial, w.epoch, client.right, client.bottom,
            maskedPicking && (w.input || w.config.layer == "regular"),
            camera ? std::optional<Camera>(*camera) : std::nullopt, frameDeadline, frame};
        auto& request = *requests[index];
        request.cameraPost = live.cameraPostDraws(w.config);
        request.sceneRevision=sceneRevision;
        local_web_request(w,request);
        const auto project = [&]() -> RECT {
            // These passes may draw outside the CPU triangle bounds.
            if (vertexShaders || pointMeshes || (live.rich && (live.rich->scene.sky || live.rich->scene.fog ||
                                                 !live.rich->scene.particles.empty())))
                return {0, 0, request.width, request.height};
            if (!camera) return auto_frame_roi(request.width, request.height);
            if (live.rich) return projected_rich_scene_roi(request.scene->triangles, request.scene->materials,
                                                          *camera, request.width, request.height);
            return projected_scene_roi(*request.scene->geometry, *camera, request.width, request.height);
        };
        const auto project_with_history = [&] {
            const auto roi = project();
            if (!live.renderOptions.temporal_aa) return roi;
            // A queued or hidden frame can seed TAA even if it was never
            // adopted. Include its possible history footprint in later ROIs.
            return w.historyRoi = layer_union(w.historyRoi, roi);
        };
        // Only transparent, geometry-bounded frames can clear omitted pixels
        // to zero. Screen-space passes and live textures need the whole target.
        if (w.config.transparent && live.renderOptions.backend != RenderBackend::OpenGL &&
            request.scene->canvasItems.empty() && request.cameraPost.empty() &&
            request.scene->webFrames.empty() && (!live.rich || live.rich->canvas.quads.empty())) {
            const auto roi = project_with_history();
            const RECT extent{0, 0, request.width, request.height};
            if (!EqualRect(&roi, &extent))
                request.region = IsRectEmpty(&roi) ? RenderRect{0, 0, 1, 1} : desktop_rect(roi);
        }
        w.requested = serial;
        w.dirty = false;
        if (windows.size() == 1 && !requestsPosted) {
            flush_requests();
            return;
        }
        if (!requestsPosted) {
            requestsPosted = PostMessageW(pump, renderRequests, 0, 0) != 0;
            if (!requestsPosted) flush_requests();
        }
    }

    void present_packet(WindowsFramePacket packet) {
        auto& w = windows[packet.surface];
        check(packet.renderThread && packet.renderThread != GetCurrentThreadId(), "desktop render left its worker boundary");
        frameTrace.write_worker(packet.sample);
        if (packet.epoch != w.epoch || packet.serial <= w.presented || !w.hwnd || IsIconic(w.hwnd) ||
            (!w.shown && w.mounted && !w.recoverBy)) {
            if (w.requested == packet.serial) w.requested = 0;
            return;
        }
        if (w.config.layer == "wallpaper" && !has_wallpaper_parent(w)) {
            detach_wallpaper(w);
            return;
        }
        RECT extent{};
        if (!GetClientRect(w.hwnd, &extent) || extent.right != packet.width || extent.bottom != packet.height) {
            invalidate_request(w);
            refresh(w, !w.mounted || w.shown);
            return;
        }
        if (IsWindowVisible(w.hwnd) && covered(w)) {
            w.dirty = w.occluded = true;
            schedule_reveal();
            if (waitingReveal) {
                if (w.requested == packet.serial) w.requested = 0;
                return;
            }
            w.dirty = w.occluded = false;
        }
        const auto hwnd = w.hwnd;
        const auto* camera = packet.camera ? &*packet.camera : nullptr;
        static const std::vector<Triangle> noGeometry;
        FrameScope trace(frameTrace, FrameKind::Present, 0, 0, 0, packet.serial);
        FrameSpan present(frameTrace, FrameStage::GuiPresent, packet.surface);
        if (packet.patchBase && packet.patchBase!=w.presented) {
            // A newer full presentation invalidated this patch's baseline.
            w.presentedWeb.reset();
            w.dirty=true;
            refresh(w);
            return;
        }
        const bool cropped = packet.region.width > 0;
        const bool resized = w.frame.width != packet.width || w.frame.height != packet.height;
        std::optional<RECT> colorBounds;
        try {
            if (cropped) {
                const auto& r = packet.region;
                check(r.width == packet.color.width && r.height == packet.color.height &&
                      r.x >= 0 && r.y >= 0 && r.height > 0 &&
                      r.x + r.width <= packet.width && r.y + r.height <= packet.height,
                      "invalid bounded Vulkan color packet");
                if (resized) {
                    w.frame = {packet.width, packet.height,
                        std::vector<Pixel>(static_cast<std::size_t>(packet.width) * packet.height)};
                    w.visualBounds = {};
                }
                if (!packet.patchBase) {
                    const auto& old = w.visualBounds;
                    for (auto y = old.top; y < old.bottom; ++y)
                        std::fill_n(w.frame.pixels.data() + static_cast<std::size_t>(y) * packet.width + old.left,
                                    old.right - old.left, Pixel{});
                    w.maskOwners.clear();
                    if (!packet.maskOwners.empty()) w.maskOwners.resize(w.frame.pixels.size());
                }
                for (int y = 0; y < r.height; ++y) {
                    const auto row = static_cast<std::size_t>(y) * r.width;
                    const auto target = static_cast<std::size_t>(y + r.y) * packet.width + r.x;
                    std::copy_n(packet.color.pixels.data() + row, r.width, w.frame.pixels.data() + target);
                    if (!packet.maskOwners.empty())
                        std::copy_n(packet.maskOwners.data() + row, r.width, w.maskOwners.data() + target);
                }
                auto actual = scene_alpha_bounds(packet.color);
                if (!IsRectEmpty(&actual)) OffsetRect(&actual, r.x, r.y);
                colorBounds = actual;
            } else {
                w.frame = std::move(packet.color);
                w.maskOwners = std::move(packet.maskOwners);
            }
            if (w.input && resized)
                check(SetWindowPos(w.input, nullptr, 0, 0, packet.width, packet.height,
                                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE),
                      "cannot size overlay input region");
#ifdef DOMIRO_WIN_OCCLUSION_SMOKE
            smoke_draw(w.config.id, w.frame);
#endif
            if (w.config.transparent) {
                std::optional<RECT> patch;
                if (packet.patchBase) {
                    const auto& r=packet.region;
                    patch=RECT{r.x,r.y,r.x+r.width,r.y+r.height};
                }
                present_layered(w, camera, packet.geometry ? *packet.geometry : noGeometry,
                                packet.deadline, packet.drawStart, packet.drawEnd, colorBounds,patch);
                if (frameTrace) frameTrace.transfer(packet.serial,cropped ? packet.region.width : packet.width,
                        cropped ? packet.region.height : packet.height,w.sceneUpload.submitted_area());
            } else {
                if (w.shown && !IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                w.painted = false;
                InvalidateRect(hwnd, nullptr, FALSE);
                if (IsWindowVisible(hwnd)) {
                    UpdateWindow(hwnd);
                    check(w.painted || packet.epoch != w.epoch, "cannot paint scene frame");
                }
            }
        } catch (...) {
            if (w.config.layer != "wallpaper" || has_wallpaper_parent(w)) throw;
            detach_wallpaper(w);
            return;
        }
        w.sizePending |= resized;
        if (w.requested == packet.serial) w.requested = 0;
        // Native calls may reenter resize/show. If this is still the same
        // HWND its last drawn pixels are this packet, even when another
        // extent was queued while committing. Never publish to a recycled HWND.
        if (w.hwnd != hwnd || !w.hwnd || closing) return;
        w.presented = packet.serial;
        w.presentedRevision=packet.sceneRevision;
        w.presentedWeb=std::move(packet.spatialFrame);
        w.presentedCamera = std::move(packet.camera);
        w.presentedGeometry = std::move(packet.geometry);
        w.temporalPending = packet.temporalPending;
        if (hwnd == primary()) renderDevice = std::move(packet.device);
        if (w.shown && !IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        sync_input(w, IsWindowVisible(hwnd));
        if (!w.mounted) {
            w.recoverBy = 0;
            publish_surface(w, true);
        } else if (w.config.transparent || w.painted) {
            publish_presented_size(w);
        }
    }

    void drain_render() {
        if (presenting) { renderDeferred = true; return; }
        presenting = true;
        try {
            do {
                renderDeferred = false;
                auto ready = renderer->take();
                if (ready.failure) std::rethrow_exception(ready.failure);
                for (auto& packet : ready.frames) if (packet && !closing) present_packet(std::move(*packet));
            } while (renderDeferred && !closing);
        } catch (...) {
            presenting = false;
            throw;
        }
        presenting = false;
        for (auto& w:windows) if (w.deferredWeb && !w.requested && !closing) {
            w.deferredWeb=false;
            refresh(w);
        }
        if (embeddedPending) queue_embedded();
        schedule();
    }
    void refresh_scene(bool webOnly=false) {
        if (!webOnly) ++sceneRevision;
        snapshot.reset();
        for (auto& window : windows) {
            window.dirty = true;
            // Hold just the newest web state until the in-flight frame has
            // become the new baseline. Never queue two overlapping patches.
            if (webOnly && window.requested && window.presentedWeb &&
                window.presentedRevision==sceneRevision && windows.size()==1 &&
                !live.webLocality.empty() && renderDevice && window.config.transparent) {
                window.deferredWeb=true;
                continue;
            }
            refresh(window);
        }
    }
    void release_scene_capture() {
        if (!capture) return;
        const auto hwnd = capture->hwnd;
        capture.reset(); // ReleaseCapture sends WM_CAPTURECHANGED synchronously.
        if (GetCapture() == hwnd) ReleaseCapture();
    }
    void finish_capture(HWND hwnd, bool cancelled) {
        if (!capture || capture->hwnd != hwnd) return;
        release_scene_capture();
        gripFramePending |= live.endGrip(cancelled);
        schedule();
    }
    void surface_capture_lost(Window& w) {
        if (w.events) {
            w.events->cancel(w.config.layer=="regular" ? w.hwnd : w.events->proxy.hwnd());
            w.events->proxy.reset();
        }
        finish_capture(w.input ? w.input : w.hwnd, true);
    }
    void move_capture(POINT point) {
        auto& held = *capture;
        const auto& w = held.surface;
        if (point.x == held.last.x && point.y == held.last.y) return;
        held.last = point;
        live.pointerPresented(w.presentedCamera ? &*w.presentedCamera : nullptr,
                              w.frame.width, w.frame.height,
                              point.x + held.pixelOffset, point.y + held.pixelOffset, nullptr);
    }
    void sample_capture() {
        if (!capture) return;
        const auto hwnd = capture->hwnd;
        if (GetCapture() != hwnd) { finish_capture(hwnd, true); return; }
        if (capture->surface.input) {
            // A no-activate background HWND can miss moves and button-up
            // outside its native input region. Sample only for this granted
            // capture, not for hover or for an arbitrary desktop press.
            POINT point{};
            if (!GetCursorPos(&point) || !ScreenToClient(hwnd, &point)) {
                finish_capture(hwnd, true);
                return;
            }
            const int primary = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
            if (!(GetAsyncKeyState(primary) & 0x8000)) finish_capture(hwnd, false);
            else move_capture(point);
        } else if (const auto point = std::exchange(capture->pending, std::nullopt)) {
            move_capture(*point);
        }
    }
    bool pointer(Window& w, UINT msg, LPARAM coords) {
        const auto hwnd = w.input ? w.input : w.hwnd;
        const POINT point{GET_X_LPARAM(coords), GET_Y_LPARAM(coords)};
        if (msg != WM_LBUTTONDOWN) {
            if (!capture || capture->hwnd != hwnd) return false;
            if (GetCapture() != hwnd) { finish_capture(hwnd, true); return true; }
            if (msg == WM_LBUTTONUP) {
                move_capture(point);
                finish_capture(hwnd, false);
            } else if (!w.input) capture->pending = point;
            return true;
        }
        if (presenting || capture || !w.presented || w.config.layer == "wallpaper" || !live.scene.hasGrabs()) return false;
        if (w.input) {
            if (point.x < 0 || point.x >= w.frame.width || point.y < 0 || point.y >= w.frame.height) return false;
            const auto i = static_cast<std::size_t>(point.y) * w.frame.width + point.x;
            if (!w.hitMask || i >= w.hitMask->size() || !(*w.hitMask)[i]) return false;
        }
        std::optional<std::size_t> owner;
        const auto pixelOffset = w.maskOwners.empty() ? 0.0 : 0.5;
        if (pixelOffset && point.x >= 0 && point.x < w.frame.width && point.y >= 0 && point.y < w.frame.height) {
            const auto id = w.maskOwners[static_cast<std::size_t>(point.y) * w.frame.width + point.x];
            if (id) owner = id - 1;
        }
        const auto* camera = w.presentedCamera ? &*w.presentedCamera : nullptr;
        if (w.presentedGeometry && (!pixelOffset || owner) &&
            live.pointerPresented(camera, w.frame.width, w.frame.height, point.x + pixelOffset,
                                  point.y + pixelOffset, w.presentedGeometry.get(), owner)) {
            capture.emplace(HeldPointer{w, hwnd, point, std::nullopt, pixelOffset});
            SetCapture(hwnd);
            if (GetCapture() != hwnd) finish_capture(hwnd, true);
            else if (capture) live.gripPressed();
            schedule();
            return true;
        }
        if (w.config.layer == "regular" && w.config.movable && w.config.borderless) {
            POINT p{};
            if (GetCursorPos(&p)) SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(p.x, p.y));
            return true;
        }
        return false;
    }
    void marker(const Binding& act) {
        if (act.is_surface()) {
            for (auto& w : windows) if (w.config.id == act.surface) {
                w.shown = act.visible;
                if (!w.hwnd) return;
                if (act.visible) {
                    if (w.config.layer == "wallpaper" && w.recoverBy) return;
                    if (w.dirty || !w.presented) refresh(w, true);
                    else ShowWindow(w.hwnd, SW_SHOWNOACTIVATE);
                } else {
                    surface_capture_lost(w);
                    invalidate_request(w);
                    ShowWindow(w.hwnd, SW_HIDE);
                }
                schedule_reveal();
                schedule();
                return;
            }
        } else {
            live.activate(act);
            if (!act.camera.empty()) {
                for (auto& w : windows) if (w.config.viewport == act.viewport) {
                    invalidate_request(w);
                    refresh(w, w.shown);
                }
            }
            schedule();
        }
    }
};

LRESULT CALLBACK input_proc(HWND hwnd, UINT msg, WPARAM a, LPARAM b) {
    if (msg == WM_NCCREATE) {
        auto* w = static_cast<Window*>(reinterpret_cast<const CREATESTRUCTW*>(b)->lpCreateParams);
        w->input = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(w));
    }
    auto* w = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!w) return DefWindowProcW(hwnd, msg, a, b);
    try {
        switch (msg) {
        case WM_MOUSEACTIVATE: {
            const auto pos = GetMessagePos();
            POINT point{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)};
            if (ScreenToClient(hwnd, &point) && hits_embedded(*w, point)) return MA_ACTIVATE;
            return MA_NOACTIVATE;
        }
        case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
            if (!w->run.capture && w->run.route_embedded(*w, msg, a, b)) return 0;
            break;
        case WM_LBUTTONDOWN: case WM_MOUSEMOVE: case WM_LBUTTONUP:
            if (!w->run.capture && w->run.route_embedded(*w, msg, a, b)) return 0;
            if (msg == WM_LBUTTONDOWN && hits_embedded(*w, POINT{GET_X_LPARAM(b), GET_Y_LPARAM(b)})) return 0;
            if (!w->run.closing) w->run.pointer(*w, msg, b);
            return 0;
        case WM_CAPTURECHANGED: case WM_CANCELMODE:
            w->run.route_embedded(*w, msg, a, b);
            w->run.finish_capture(hwnd, true);
            return 0;
        case WM_CLOSE: return 0;
        case WM_NCDESTROY:
            w->hitRegion.invalidate();
            w->run.finish_capture(hwnd, true);
            w->input = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }
    } catch (...) { w->run.fail(); }
    return DefWindowProcW(hwnd, msg, a, b);
}

// Only the bounded desktop island has a focusable message target. The
// wallpaper child and transparent overlay retain their normal shell policy.
LRESULT CALLBACK region_proc(HWND hwnd, UINT msg, WPARAM a, LPARAM b) {
    if (msg==WM_NCCREATE)
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(
            reinterpret_cast<const CREATESTRUCTW*>(b)->lpCreateParams));
    auto* w=reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if (!w || w->run.closing) return DefWindowProcW(hwnd,msg,a,b);
    try {
        if (msg==WM_MOUSEACTIVATE) {
            const auto pos=GetMessagePos();
            return w->events->proxy.accepts({GET_X_LPARAM(pos),GET_Y_LPARAM(pos)}) ?
                MA_ACTIVATE : MA_NOACTIVATEANDEAT;
        }
        if(msg==WM_SETCURSOR && LOWORD(b)==HTCLIENT && w->events->setCursor(hwnd,w->hwnd))return TRUE;
        if(w->events->message(hwnd,w->hwnd,msg,a,b,true))
            return msg==WM_UNICHAR||msg==WM_XBUTTONDOWN||msg==WM_XBUTTONUP||msg==WM_XBUTTONDBLCLK ? 1 : 0;
        if (msg==WM_NCDESTROY) SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        if (msg==WM_ERASEBKGND || msg==WM_XBUTTONDOWN || msg==WM_XBUTTONUP || msg==WM_XBUTTONDBLCLK) return 1;
        if (msg==WM_CLOSE) return 0;
    } catch (...) { w->run.fail(); }
    return DefWindowProcW(hwnd,msg,a,b);
}

void sync_regions(RunWindows& run) {
    const auto now=GetTickCount64();
    if (now<run.nextRegionSync) return;
    run.nextRegionSync=now+16;
    for (auto& w : run.windows) {
        if (!w.events || w.config.layer=="regular") continue;
        if (!w.hwnd || !w.shown || !IsWindowVisible(w.hwnd) || IsIconic(w.hwnd)) {
            w.events->proxy.reset();
            continue;
        }
        w.events->sync(w.hwnd,w.config.layer=="wallpaper",region_proc,&w);
    }
}

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM a, LPARAM b) {
    if (msg == WM_NCCREATE) {
        auto* w = static_cast<Window*>(reinterpret_cast<const CREATESTRUCTW*>(b)->lpCreateParams);
        w->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(w));
    }
    auto* w = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!w) return DefWindowProcW(hwnd, msg, a, b);
    auto& run = w->run;
    try {
        if (w->events && w->config.layer=="regular" && !run.closing) {
            if(msg==WM_SETCURSOR && LOWORD(b)==HTCLIENT && w->events->setCursor(hwnd,hwnd))return TRUE;
            if(w->events->message(hwnd,hwnd,msg,a,b,!run.capture))
                return msg==WM_UNICHAR||msg==WM_XBUTTONDOWN||msg==WM_XBUTTONUP||msg==WM_XBUTTONDBLCLK ? 1 : 0;
            if (msg==WM_XBUTTONDOWN || msg==WM_XBUTTONUP || msg==WM_XBUTTONDBLCLK) return 1;
        }
        if (msg==WM_LBUTTONDBLCLK) msg=WM_LBUTTONDOWN;
        switch (msg) {
        case WM_NCHITTEST:
            if (w->config.layer == "regular" && w->config.borderless &&
                w->config.movable && !w->events && !run.live.scene.hasGrabs()) return HTCAPTION;
            break;
        case WM_MOUSEACTIVATE:
            if (w->config.layer != "regular") return MA_NOACTIVATE;
            break;
        case WM_LBUTTONDOWN: case WM_MOUSEMOVE: case WM_LBUTTONUP:
            if (w->config.layer == "regular" && !run.closing && run.pointer(*w, msg, b)) return 0;
            break;
        case WM_SHOWWINDOW:
            if (!a) run.surface_capture_lost(*w);
            sync_input(*w, a != 0);
            if (a && run.initialized && !run.closing) run.schedule();
            break;
        case WM_WINDOWPOSCHANGED:
            sync_input(*w, IsWindowVisible(hwnd));
            break;
        case WM_CANCELMODE: case WM_CAPTURECHANGED: case WM_KILLFOCUS:
            run.finish_capture(hwnd, true);
            break;
        case WM_ERASEBKGND: return 1;
        case WM_DPICHANGED:
            if (!w->config.monitor) {
                const auto& rect = *reinterpret_cast<const RECT*>(b);
                SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            {
                RECT client{};
                if (!IsIconic(hwnd) && GetClientRect(hwnd,&client))
                    run.live.views.setExtent(w->config.viewport,{client.right,client.bottom},LOWORD(a)/96.0);
            }
            return 0;

        case WM_SIZE:
            w->painted = false;
            if (a == SIZE_MINIMIZED) {
                run.live.views.setExtent(w->config.viewport,{0,0},1);
                run.invalidate_request(*w);
                run.surface_capture_lost(*w);
                sync_input(*w, false);
            } else if (run.initialized && !run.closing) {
                RECT client{};
                if (GetClientRect(hwnd, &client)) {
                    run.live.views.setExtent(w->config.viewport,{client.right,client.bottom},GetDpiForWindow(hwnd)/96.0);
                    if (w->requestedWidth != client.right || w->requestedHeight != client.bottom)
                        run.invalidate_request(*w);
                }
                run.refresh(*w, w->shown && !w->mounted);
                run.schedule();
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            auto dc = BeginPaint(hwnd, &ps);
            const auto& frame = w->frame;
            if (!w->config.transparent && !frame.pixels.empty()) {
                FrameScope profile(run.frameTrace, FrameKind::Paint);
                BITMAPINFO info{};
                info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth = frame.width;
                info.bmiHeader.biHeight = -frame.height;
                info.bmiHeader.biPlanes = 1;
                info.bmiHeader.biBitCount = 32;
                info.bmiHeader.biCompression = BI_RGB;
                FrameSpan upload(run.frameTrace, FrameStage::VisualUpload, w - run.windows.data());
                const auto lines = SetDIBitsToDevice(dc, 0, 0, frame.width, frame.height, 0, 0, 0, frame.height,
                                                    frame.pixels.data(), &info, DIB_RGB_COLORS);
                if (lines == frame.height) w->painted = true;
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE:
            if (hwnd == run.primary()) run.close();
            else {
                w->shown = false;
                run.surface_capture_lost(*w);
                ShowWindow(hwnd, SW_HIDE);
            }
            return 0;
        case WM_DESTROY:
            if (w->config.layer == "wallpaper") run.detach_wallpaper(*w);
            else if (hwnd == run.primary()) run.close();
            run.finish_capture(hwnd, true);
            return 0;
        case WM_NCDESTROY:
            w->sceneUpload.invalidate();
            run.invalidate_request(*w);
            w->visualBounds = {};
            w->frame = {};
            w->historyRoi = {};
            w->presented = 0;
            w->presentedCamera.reset();
            w->presentedGeometry.reset();
            w->hwnd = nullptr;
            w->parent = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }
    } catch (...) { run.fail(); }
    return DefWindowProcW(hwnd, msg, a, b);
}

// Wallpaper surfaces use an Explorer-owned background plane, never a topmost substitute.
void create_surface(Window& w, WallpaperPlacement placement) {
    const auto& cfg = w.config;
    const bool wallpaper = cfg.layer == "wallpaper";
    const auto parent = placement.parent;
    const auto instance = GetModuleHandleW(nullptr);
    check(!wallpaper || parent, "Explorer does not expose a usable wallpaper plane");
    DWORD style = wallpaper ? WS_CHILD : cfg.borderless ? WS_POPUP :
        WS_OVERLAPPEDWINDOW & ~(cfg.resizable ? 0u : (WS_THICKFRAME | WS_MAXIMIZEBOX));
    if (!cfg.transparent) style |= WS_CLIPCHILDREN;
    // On the raised desktop an ordinary redirected child can be composed
    // underneath a non-redirected wallpaper despite its sibling order.
    // Match Progman's surface policy; keep our single layered image.
    const bool raised = wallpaper && placement.icons &&
        (GetWindowLongPtrW(parent, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP);
    const DWORD ex = (cfg.transparent ? WS_EX_LAYERED : 0u) |
        (raised ? WS_EX_NOREDIRECTIONBITMAP : 0u) |
        (wallpaper ? WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_NOPARENTNOTIFY :
         cfg.layer == "overlay" ? WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT : WS_EX_APPWINDOW);
    const auto dpi = GetDpiForSystem();
    RECT rect{0, 0, MulDiv(cfg.width, dpi, 96), MulDiv(cfg.height, dpi, 96)};
    POINT origin{cfg.borderless ? 0 : CW_USEDEFAULT, cfg.borderless ? 0 : CW_USEDEFAULT};
    if (cfg.monitor) {
        MONITORINFO info{sizeof(info)};
        check(GetMonitorInfoW(MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY), &info) != 0, "monitor unavailable");
        rect = info.rcMonitor;
        origin = {rect.left, rect.top};
        if (wallpaper) check(ScreenToClient(parent, &origin) != 0, "wallpaper coordinates unavailable");
    } else check(AdjustWindowRectExForDpi(&rect, style, FALSE, ex, dpi), "surface extent unavailable");
    std::wstring title = L"Domiro";
    if (&w != &w.run.windows.front()) title += L" - " + std::wstring(cfg.id.begin(), cfg.id.end());
    w.parent = parent;
    auto hwnd = CreateWindowExW(ex, sceneClass, title.c_str(), style, origin.x, origin.y,
                                rect.right - rect.left, rect.bottom - rect.top, parent, nullptr, instance, &w);
    if (!hwnd) throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                      "cannot create native " + cfg.layer + " surface " + cfg.id);
    if (wallpaper) {
        check(place_wallpaper(w, placement.icons),
              "cannot order wallpaper surface within its desktop plane");
    }
    const bool embedded = w.run.owns_embedded(w);
    if (cfg.layer == "overlay" && (embedded || !w.run.live.overlayPickRanges.empty())) {
        check(CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP |
                              WS_EX_TOOLWINDOW | WS_EX_TOPMOST | (embedded ? 0u : WS_EX_NOACTIVATE),
                              inputClass, L"", WS_POPUP | (embedded ? WS_CLIPCHILDREN : 0u), origin.x, origin.y, rect.right - rect.left,
                              rect.bottom - rect.top, hwnd, nullptr, instance, &w) != nullptr,
              "cannot create overlay input surface");
    }
}

// Serving-thread and frame wakes target the message-only window, not a scene HWND.
LRESULT CALLBACK pump_proc(HWND hwnd, UINT msg, WPARAM a, LPARAM b) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(b);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* run = reinterpret_cast<RunWindows*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!run || run->closing) return DefWindowProcW(hwnd, msg, a, b);
    try {
        switch (msg) {
        case finish: run->close(); return 0;
        case frameWake: run->advance_frame(); return 0;
        case renderRequests: run->flush_requests(); return 0;
        case renderReady: run->drain_render(); return 0;
        case webReady:
            run->live.pollWeb();
            // The CSS response can arrive after WM_SETCURSOR, even with a
            // stationary mouse. Never set a cursor over a foreign HWND.
            if(run->live.web && run->live.web->takeCursorChange()){
                for(auto& w:run->windows)if(w.events){
                    const auto target=w.config.layer=="regular"?w.hwnd:w.events->proxy.hwnd();
                    if(w.events->setCursor(target,w.hwnd))break;
                }
            }
            run->schedule(); return 0;
        case updatePanel: {
            FrameScope frame(run->frameTrace, FrameKind::PanelUpdate);
            FrameSpan update(run->frameTrace, FrameStage::PanelUpdate);
            const bool dirty = run->live.drainUpdates();
            update.finish();
            if (dirty) run->refresh_scene();
            run->schedule();
            return 0;
        }
        case repaintEmbedded:
            run->embeddedQueued = false;
            if (run->presenting) { run->embeddedPending = true; return 0; }
            if (auto& w = run->windows.front(); run->owns_embedded(w) && w.input && run->embeddedMounted) {
                run->repaint_embedded(w);
            }
            return 0;
        case WM_TIMER:
            if (a == surfaceInputTimer) { sync_regions(*run); return 0; }
            if (a == wallpaperTimer) { run->recover_wallpapers(); run->schedule(); }
            if (a == revealTimer && run->waitingReveal) {
                for (auto& w : run->windows) if (w.dirty && w.occluded) run->refresh(w);
                run->schedule_reveal();
                run->schedule();
            }
            return 0;
        }
    } catch (...) { run->fail(); }
    return DefWindowProcW(hwnd, msg, a, b);
}
} // namespace

int present(const std::filesystem::path& manifest, const std::filesystem::path& endpoint,
            std::string uuid, const Surface& cfg, Live& live) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.lpfnWndProc = proc;
    if (!live.inputSurfaces.empty()) wc.style = CS_DBLCLKS;
    wc.lpszClassName = sceneClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    check(RegisterClassW(&wc) != 0, "register player surface failed");
    wc.lpszClassName = inputClass;
    wc.lpfnWndProc = input_proc;
    wc.style = CS_DBLCLKS;
    check(RegisterClassW(&wc) != 0, "register overlay input failed");
    wc.lpszClassName = pumpClass;
    wc.style = 0;
    wc.lpfnWndProc = pump_proc;
    wc.hCursor = nullptr;
    check(RegisterClassW(&wc) != 0, "register Run message window failed");

    RunWindows run(live, cfg);
    TossTraceRegistration tossTrace(run.frameTrace);
    check(run.windows.size() <= WindowsRenderWorker::maxSurfaces, "too many desktop surfaces");
    const auto pump = run.pump = CreateWindowExW(0, pumpClass, L"", 0, 0, 0, 0, 0,
                                                 HWND_MESSAGE, nullptr, instance, &run);
    check(pump != nullptr, "create Run message window failed");
    const bool hasWallpaper = std::any_of(run.windows.begin(), run.windows.end(), [](const auto& w) {
        return w.config.layer == "wallpaper";
    });
    const auto placement = hasWallpaper ? find_wallpaper_placement() : WallpaperPlacement{};
    check(!hasWallpaper || placement.parent, "Explorer does not expose a recognized wallpaper plane behind desktop icons");
    for (auto& w : run.windows)
        create_surface(w, w.config.layer == "wallpaper" ? placement : WallpaperPlacement{});
    run.mount_embedded(run.windows.front());
    live.applyMarker = [&run](const Binding& binding) { run.marker(binding); };
    live.releaseSceneCapture = [&run] { run.release_scene_capture(); };
    std::optional<RenderScene> assets;
    if (live.rich) {
        run.projection.index(live);
        // Texture pixels are never edited by Live; transfer ownership once.
        assets.emplace();
        // Vertex programs already require conservative full-frame bounds;
        // other paths may need CPU-expanded positions for damage or picks.
        run.indexedFrames = run.vertexShaders && run.windows.size()==1 &&
            live.scene.poseOnlyGeometry() && !live.motion.translated();
        if (run.indexedFrames) {
            live.syncRichGeometry();
            const auto& s=live.rich->scene;
            // An admitted vertex-only draw has no CPU consumer of animated
            // world corners. Wait for actual Vulkan admission before dropping them.
            run.shaderPose = !live.renderOptions.temporal_aa && !live.renderOptions.directional_shadows &&
                !has_camera_resident_textures(s) && s.particles.empty() && s.reflection_probes.empty() &&
                std::all_of(s.triangles.begin(),s.triangles.end(),[&](const auto& t){
                    const auto& m=s.materials.at(t.material);
                    return uses_shader_vertex(m) && !m.toon_outline && !m.toon_interior_ink &&
                        !t.casts_shadow && !t.receives_shadow &&
                        (t.model==no_scene_model || shader_scene_model(s,t).visible);
                });
            assets->triangles = live.rich->scene.triangles;
            assets->model_vertices = live.rich->scene.model_vertices;
            assets->models = live.rich->scene.models;
            assets->particle_collision_pose = live.rich->scene.particle_collision_pose;
        }
        assets->textures = std::move(live.rich->scene.textures);
        if (!live.webFrames.empty()) {
            // Spatial input resolves material texture indices on the UI thread;
            // only the worker needs the texture storage.
            auto& metadata = live.rich->scene.textures;
            metadata.resize(assets->textures.size());
            for (std::size_t i = 0; i < metadata.size(); ++i) {
                const auto& texture = assets->textures[i];
                metadata[i].width = texture.width;
                metadata[i].height = texture.height;
                metadata[i].web_id = texture.web_id;
            }
        }
        assets->camera_textures = std::move(live.rich->scene.camera_textures);
        assets->vertex_channels = std::move(live.rich->scene.vertex_channels);
        assets->skin_channels = std::move(live.rich->scene.skin_channels);
        assets->light = live.rich->scene.light;
        assets->additional_lights = live.rich->scene.additional_lights;
        assets->sky = live.rich->scene.sky;
        assets->ambient = live.rich->scene.ambient;
        assets->ambient_inherited = live.rich->scene.ambient_inherited;
        assets->fog = live.rich->scene.fog;
        assets->texture_blits = live.rich->scene.texture_blits;
        assets->particles = live.rich->scene.particles;
        assets->particle_collision_models = live.rich->scene.particle_collision_models;
        assets->shader_globals = live.rich->scene.shader_globals;
    }
    run.renderer = std::make_unique<WindowsRenderWorker>(pump, renderReady, live.renderOptions,
                                                        std::move(assets), run.frameTrace.profiling());
    auto dispatch = [&](MSG& msg) {
        for (const auto& item : live.popups) if (item.second->handle_message(msg)) return;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    };
    run.initialized = true;
    if (hasWallpaper)
        check(SetTimer(pump, wallpaperTimer, 250, nullptr) != 0, "cannot schedule wallpaper recovery");
    for (auto& w : run.windows) {
        if (hasWallpaper && w.config.layer == "regular" && w.config.monitor && !w.config.transparent)
            w.provesOpacity = enable_opaque_proof(w.hwnd);
        run.refresh(w, true);
    }
    // Register only after the first paints arrive, but pump native input,
    // paints and IME while the render owner warms up.
    MSG first{};
    while (!run.closing && std::any_of(run.windows.begin(), run.windows.end(),
                                      [](const auto& w) { return !w.mounted; })) {
        const int received = GetMessageW(&first, nullptr, 0, 0);
        check(received >= 0, "startup presentation message loop failed");
        if (!received) break;
        dispatch(first);
    }
    if (run.failure) std::rethrow_exception(run.failure);
    if (run.closing || first.message == WM_QUIT) return 0;
    if (!live.regularPanels.empty()) {
        live.anchorHost = {run.primary(), true};
        check(panel::anchor_unsupported(live.anchorHost).empty(), "primary cannot host regular child panels");
    }
    check(!!run.renderDevice, "scene did not report the active renderer");
    const auto& device = *run.renderDevice;
    HostOptions opts;
    opts.kind = "desktop";
    opts.renderer = RendererDescriptor{render_backend_name(device.backend), device.renderer,
                                       device.known_software, device.fallback_reason};
    std::cerr << "domiro-player: " << format_render_device(device) << '\n';
    for (std::size_t i = 0; i < run.windows.size(); ++i) {
        const auto descriptor = run.current_surface(i);
        check(descriptor.has_value(), "native surface lost during startup");
        opts.surfaces.push_back(*descriptor);
    }
    opts.currentSurface = [&run](std::size_t index) { return run.current_surface(index); };
    run.schedule();
    if (live.registration) opts.onReady = [&live] { live.registration->publish(); };
    live.observeBehaviorEvents(opts);
    live.observeClipRequests(opts,[pump]{PostMessageW(pump,updatePanel,0,0);});
    opts.onPresentation = [pump,&live](const std::string& tool, const std::string& marker, const std::string& execution, const Json& args) {
        if (live.projectUpdate(tool, marker, execution, args)) PostMessageW(pump, updatePanel, 0, 0);
    };
    opts.onStopped = [pump] { PostMessageW(pump, finish, 0, 0); };
    Host host(std::move(uuid), manifest, std::move(opts));
    live.host = &host;
    if(live.web)live.web->notify([pump]{PostMessageW(pump,webReady,0,0);});
    bool desktopInput=false;
    for (auto& w : run.windows) {
        if (!live.inputSurfaces.count(w.config.id)) continue;
        w.events=std::make_unique<SurfaceInput>(live,w.config,w.presentedCamera,w.presentedGeometry);
        if (w.config.layer=="regular") w.events->sync(w.hwnd,false,nullptr,nullptr);
        else desktopInput=true;
    }
    if (desktopInput) {
        sync_regions(run);
        check(SetTimer(pump,surfaceInputTimer,16,nullptr)!=0,"cannot schedule desktop input");
    }
    std::exception_ptr serverFailure;
    std::thread worker([&] {
        try { serve(host, endpoint); }
        catch (...) {
            serverFailure = std::current_exception();
            PostMessageW(pump, finish, 0, 0);
        }
    });
    int status = 0;
    try {
        MSG msg{};
        while ((status = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
            dispatch(msg);
            if (run.closing || (msg.message!=frameWake && msg.message!=renderReady)) continue;
            // Posted frame wakes outrank hardware input and low-priority
            // WM_TIMER. Under sustained load neither may get a turn. Drain
            // a bounded batch in native order, then service desktop hit regions.
            for (int i=0; i<32 && !run.closing; ++i) {
                MSG input{};
                if (!PeekMessageW(&input,nullptr,0,0,PM_REMOVE|PM_QS_INPUT)) break;
                if (input.message==WM_QUIT) { PostQuitMessage(static_cast<int>(input.wParam)); break; }
                dispatch(input);
            }
            if (desktopInput && !run.closing) sync_regions(run);
        }
    } catch (...) { run.fail(); }
    run.renderer->stop();
    live.host = nullptr;
    host.request_stop();
    if(live.web)live.web->notify({});
    worker.join();
    if (serverFailure) std::rethrow_exception(serverFailure);
    if (run.failure) std::rethrow_exception(run.failure);
    check(status >= 0, "desktop presentation message loop failed");
    return 0;
}
} // namespace domiro::player
