#include "gpu_context.hpp"

#include <EGL/eglext.h>
#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace domiro {
namespace {
[[noreturn]] void fail(const char* message) {
    throw std::runtime_error(std::string("EGL: ") + message + " (EGL error " + std::to_string(eglGetError()) + ")");
}
bool has_environment(const char* key) {
    const auto* value = std::getenv(key);
    return value && *value;
}

// EGL initialization is per display, not per context. An offline render or
// device query must not terminate a display used by a live session.
struct DisplayLease { EGLDisplay display; std::size_t users; bool owned; };
std::mutex display_mutex;
std::vector<DisplayLease> displays;

bool acquire(EGLDisplay display) {
    if (display == EGL_NO_DISPLAY) return false;
    std::lock_guard<std::mutex> lock(display_mutex);
    for (auto& lease : displays) {
        if (lease.display == display) { ++lease.users; return true; }
    }
    const bool owned = eglGetCurrentDisplay() != display;
    if (owned && !eglInitialize(display, nullptr, nullptr)) return false;
    try { displays.push_back({display, 1, owned}); }
    catch (...) { if (owned) eglTerminate(display); throw; }
    return true;
}

void relinquish(EGLDisplay display) noexcept {
    std::lock_guard<std::mutex> lock(display_mutex);
    const auto it = std::find_if(displays.begin(), displays.end(), [=](auto l) { return l.display == display; });
    if (it != displays.end() && --it->users == 0) {
        if (it->owned && eglGetCurrentDisplay() != display) eglTerminate(display);
        displays.erase(it);
    }
}
} // namespace

GlContext::GlContext() {
    const auto prior_api = eglQueryAPI();
    try { initialize(); } catch (...) { eglBindAPI(prior_api); release(); throw; }
    eglBindAPI(prior_api);
}
GlContext::~GlContext() { release(); }

void GlContext::initialize() {
    const auto open_default = [&] {
        const auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (!acquire(display)) return false;
        display_ = display;
        backend_ = "EGL/default";
        return true;
    };
    const auto open_surfaceless = [&] {
        const auto display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
        if (!acquire(display)) return false;
        display_ = display;
        backend_ = "EGL/surfaceless";
        return true;
    };
    const bool prefer_default = has_environment("DISPLAY") || has_environment("WAYLAND_DISPLAY") ||
                                has_environment("EGL_PLATFORM");
    if (!(prefer_default ? (open_default() || open_surfaceless()) : (open_surfaceless() || open_default()))) {
        fail("no usable EGL display; checked native/default and surfaceless EGL");
    }
    if (!eglBindAPI(EGL_OPENGL_API)) fail("the EGL driver does not support desktop OpenGL");
    constexpr EGLint config_attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
        EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLConfig config{};
    EGLint count = 0;
    if (!eglChooseConfig(display_, config_attributes, &config, 1, &count) || !count) {
        fail("no OpenGL pbuffer configuration");
    }
    constexpr EGLint surface_attributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    surface_ = eglCreatePbufferSurface(display_, config, surface_attributes);
    if (surface_ == EGL_NO_SURFACE) fail("cannot create pbuffer");
    constexpr EGLint context_attributes[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    context_ = eglCreateContext(display_, config, EGL_NO_CONTEXT, context_attributes);
    if (context_ == EGL_NO_CONTEXT) fail("cannot create an OpenGL 3.3 core context");
}

void GlContext::release() noexcept {
    if (display_ == EGL_NO_DISPLAY) return;
    if (context_ != EGL_NO_CONTEXT) eglDestroyContext(display_, context_);
    if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
    relinquish(display_);
}

GlContext::Current::Current(const GlContext& target)
    : target_display_(target.display_), prior_display_(eglGetCurrentDisplay()), prior_draw_(eglGetCurrentSurface(EGL_DRAW)),
      prior_read_(eglGetCurrentSurface(EGL_READ)), prior_context_(eglGetCurrentContext()), prior_api_(eglQueryAPI()) {
    changed_ = prior_context_ != target.context_ || prior_api_ != EGL_OPENGL_API;
    if (!changed_) return;
    if (!eglBindAPI(EGL_OPENGL_API)) fail("cannot bind desktop OpenGL");
    if (!eglMakeCurrent(target_display_, target.surface_, target.surface_, target.context_)) {
        const auto error = eglGetError();
        eglBindAPI(prior_api_);
        throw std::runtime_error("EGL: cannot activate offscreen context (EGL error " + std::to_string(error) + ")");
    }
}
GlContext::Current::~Current() {
    if (!changed_) return;
    if (prior_context_ == EGL_NO_CONTEXT || prior_api_ != EGL_OPENGL_API) {
        eglMakeCurrent(target_display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    eglBindAPI(prior_api_);
    if (prior_context_ != EGL_NO_CONTEXT &&
        !eglMakeCurrent(prior_display_, prior_draw_, prior_read_, prior_context_) && prior_api_ == EGL_OPENGL_API) {
        eglMakeCurrent(target_display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
}
GlContext::Proc GlContext::address(const char* name) const { return eglGetProcAddress(name); }
const char* GlContext::backend() const noexcept { return backend_; }
} // namespace domiro
