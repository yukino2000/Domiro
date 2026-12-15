#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <EGL/egl.h>
#endif
#include <GL/gl.h>

namespace domiro {

class GlContext {
public:
    GlContext();
    ~GlContext();
    GlContext(const GlContext&) = delete;
    GlContext& operator=(const GlContext&) = delete;

    using Proc = void (*)();
    Proc address(const char* name) const;
    const char* backend() const noexcept;

    class Current {
    public:
        explicit Current(const GlContext& target);
        ~Current();
        Current(const Current&) = delete;
        Current& operator=(const Current&) = delete;

    private:
#ifdef _WIN32
        HDC prior_dc_;
        HGLRC prior_context_;
#else
        EGLDisplay target_display_, prior_display_;
        EGLSurface prior_draw_, prior_read_;
        EGLContext prior_context_;
        EGLenum prior_api_;
#endif
        bool changed_ = false;
    };

private:
    void initialize();
    void release() noexcept;

#ifdef _WIN32
    HWND window_ = nullptr;
    HDC dc_ = nullptr;
    HGLRC context_ = nullptr;
#else
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
    const char* backend_ = "EGL";
#endif
};

} // namespace domiro
