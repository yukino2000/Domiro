#include "gpu_context.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace domiro {
namespace {
constexpr wchar_t window_class[] = L"Domiro.OpenGL.Offscreen";

[[noreturn]] void fail(const char* message) {
    const auto error = GetLastError();
    throw std::runtime_error(std::string("WGL: ") + message + " (Win32 error " + std::to_string(error) + ")");
}
} // namespace

GlContext::GlContext() {
    const auto prior_dc = wglGetCurrentDC();
    const auto prior_context = wglGetCurrentContext();
    const auto restore = [&] {
        if (wglGetCurrentContext() != prior_context && !wglMakeCurrent(prior_dc, prior_context)) {
            wglMakeCurrent(nullptr, nullptr);
        }
    };
    try { initialize(); } catch (...) { restore(); release(); throw; }
    restore();
}
GlContext::~GlContext() { release(); }

void GlContext::initialize() {
    static const auto instance = GetModuleHandleW(nullptr);
    static const auto atom = [&] {
        WNDCLASSW wc{};
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = instance;
        wc.lpszClassName = window_class;
        const auto value = RegisterClassW(&wc);
        if (!value) fail("cannot register hidden drawable class");
        return value;
    }();
    window_ = CreateWindowExW(0, MAKEINTRESOURCEW(atom), L"", WS_POPUP, 0, 0, 1, 1,
                              nullptr, nullptr, instance, nullptr);
    if (!window_) fail("cannot create hidden drawable");
    dc_ = GetDC(window_);
    if (!dc_) fail("cannot open drawable device context");
    PIXELFORMATDESCRIPTOR requested{};
    requested.nSize = sizeof(requested);
    requested.nVersion = 1;
    requested.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    requested.iPixelType = PFD_TYPE_RGBA;
    requested.cColorBits = 24;
    requested.iLayerType = PFD_MAIN_PLANE;
    const int format = ChoosePixelFormat(dc_, &requested);
    PIXELFORMATDESCRIPTOR selected{};
    if (!format || !DescribePixelFormat(dc_, format, sizeof(selected), &selected) ||
        !SetPixelFormat(dc_, format, &selected)) fail("cannot set an OpenGL pixel format");
    context_ = wglCreateContext(dc_);
    if (!context_ || !wglMakeCurrent(dc_, context_)) fail("cannot create bootstrap context");
    using CreateCore = HGLRC (WINAPI*)(HDC, HGLRC, const int*);
    const auto create = reinterpret_cast<CreateCore>(address("wglCreateContextAttribsARB"));
    if (!create) {
        const auto renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        throw std::runtime_error(std::string("WGL: OpenGL 3.3 core is unavailable; bootstrap renderer: ") +
                                 (renderer ? renderer : "unknown"));
    }
    constexpr int attributes[]{0x2091, 3, 0x2092, 3, 0x9126, 1, 0}; // ARB context major/minor, core profile
    const auto core = create(dc_, nullptr, attributes);
    if (!core) fail("cannot create OpenGL 3.3 core context");
    if (!wglMakeCurrent(dc_, core)) {
        const auto error = GetLastError();
        wglDeleteContext(core);
        SetLastError(error);
        fail("cannot make core context current");
    }
    wglDeleteContext(context_);
    context_ = core;
}

void GlContext::release() noexcept {
    if (context_) wglDeleteContext(context_);
    if (dc_) ReleaseDC(window_, dc_);
    if (window_) DestroyWindow(window_);
}

GlContext::Current::Current(const GlContext& target)
    : prior_dc_(wglGetCurrentDC()), prior_context_(wglGetCurrentContext()) {
    changed_ = prior_context_ != target.context_;
    if (changed_ && !wglMakeCurrent(target.dc_, target.context_)) fail("cannot activate offscreen context");
}
GlContext::Current::~Current() {
    if (changed_ && !wglMakeCurrent(prior_dc_, prior_context_)) wglMakeCurrent(nullptr, nullptr);
}

GlContext::Proc GlContext::address(const char* name) const {
    const auto proc = wglGetProcAddress(name);
    const auto code = reinterpret_cast<std::intptr_t>(proc);
    return (code == 0 || code == 1 || code == 2 || code == 3 || code == -1)
        ? nullptr : reinterpret_cast<Proc>(proc);
}
const char* GlContext::backend() const noexcept { return "WGL"; }
} // namespace domiro
