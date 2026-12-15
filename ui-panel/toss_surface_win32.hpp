// SPDX-License-Identifier: MIT
#pragma once

#include "panel_transform.hpp"
#include <memory>
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <array>
#include <cstdint>
#include <stdexcept>

namespace domiro::panel {

// Optional GUI-thread timing observer; the panel library needs no Player dependency.
enum class TossPaintStage { Clear, DrawImage, Flush, Upload, Move, GpuTransform, Readback };
struct TossPaintSample {
    struct Phase { TossPaintStage stage; LONGLONG start, end; };
    LONGLONG start = 0, end = 0;
    bool embedded = false;
    std::array<Phase, 4> phases;
    std::size_t count = 0;
};
struct TossPaintObserver {
    void* context = nullptr;
    bool (*enabled)(void*) noexcept = nullptr;
    void (*observe)(void*, const TossPaintSample&) noexcept = nullptr;
};
inline thread_local TossPaintObserver tossPaintObserver{};

class TossPaintTiming {
public:
    explicit TossPaintTiming(bool embedded) noexcept {
        const auto& observer = tossPaintObserver;
        if (observer.enabled && observer.enabled(observer.context)) {
            observer_ = &observer;
            sample_.start = next_ = now();
            sample_.embedded = embedded;
        }
    }
    ~TossPaintTiming() {
        if (!observer_ || !sample_.count) return;
        sample_.end = next_;
        observer_->observe(observer_->context, sample_);
    }
    void mark(TossPaintStage stage) noexcept {
        if (!observer_) return;
        const auto end = now();
        sample_.phases[sample_.count++] = {stage, next_, end};
        next_ = end;
    }
private:
    static LONGLONG now() noexcept {
        LARGE_INTEGER time{};
        QueryPerformanceCounter(&time);
        return time.QuadPart;
    }
    const TossPaintObserver* observer_ = nullptr;
    TossPaintSample sample_;
    LONGLONG next_ = 0;
};

class TossDib {
public:
    TossDib(int w, int h) : width(w), height(h) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(nullptr);
        void* bits = nullptr;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dc && bitmap) previous = SelectObject(dc, bitmap);
        if (!previous || previous == HGDI_ERROR) { release(); throw std::runtime_error("cannot allocate toss bitmap"); }
        pixels = static_cast<std::uint32_t*>(bits);
    }
    ~TossDib() { release(); }
    TossDib(const TossDib&) = delete;
    TossDib& operator=(const TossDib&) = delete;
    const int width, height;
    HDC dc{};
    std::uint32_t* pixels{};
private:
    void release() noexcept {
        if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }
    HBITMAP bitmap{};
    HGDIOBJ previous{};
};

class TossPresentation {
public:
    static constexpr wchar_t class_name[] = L"Domiro.PanelTossPresentation";
    static constexpr int maximum_edge = 4096;

    TossPresentation(int width, int height)
        : source(width, height),
          src_image(width, height, width * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(source.pixels)) {
        if (src_image.GetLastStatus() != Gdiplus::Ok || attributes.SetWrapMode(Gdiplus::WrapModeTileFlipXY) != Gdiplus::Ok)
            throw std::runtime_error("cannot initialize popup toss compositor");
        if (width <= 0 || height <= 0 || width > maximum_edge || height > maximum_edge)
            throw std::invalid_argument("invalid popup transform snapshot extent");
    }
    ~TossPresentation() { if (layer) DestroyWindow(layer); }

    TossDib source;

    void prepare() {
        GdiFlush();
        const auto count = static_cast<std::size_t>(source.width) * source.height;
        for (std::size_t i = 0; i < count; ++i) source.pixels[i] |= 0xff000000u;
    }

    using Pointer = bool (*)(void*, HWND, UINT, WPARAM, LPARAM) noexcept;
    void input(Pointer callback, void* context, bool live) noexcept {
        pointer = callback;
        pointer_context = context;
        interactive = live;
        if (layer) {
            const auto style = GetWindowLongPtrW(layer, GWL_EXSTYLE);
            SetWindowLongPtrW(layer, GWL_EXSTYLE, live ? style & ~WS_EX_TRANSPARENT : style | WS_EX_TRANSPARENT);
        }
    }

    void source_changed() {
        prepare();
        rendered = {};
    }

    void launch(const TransformFrame& frame) {
        prepare();
        WNDCLASSW wc{};
        wc.style = CS_DBLCLKS;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = class_name;
        wc.lpfnWndProc = procedure;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("cannot register popup transform presentation class");
        layer = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
            class_name, L"", WS_POPUP, frame.x, frame.y, frame.width, frame.height, nullptr, nullptr, wc.hInstance, this);
        if (!layer || !paint(frame)) throw std::runtime_error("cannot show popup transform presentation");
    }

    void show() noexcept { ShowWindow(layer, SW_SHOWNOACTIVATE); }


    bool paint(const TransformFrame& frame) {
        if (frame.width > maximum_edge || frame.height > maximum_edge) return false;
        if (!raster || frame.width > raster->backing.width || frame.height > raster->backing.height) {
            auto grow = [](int requested, int current) { return std::min(maximum_edge, std::max(requested, current + current / 2)); };
            raster = std::make_unique<Raster>(grow(frame.width, raster ? raster->backing.width : source.width),
                                              grow(frame.height, raster ? raster->backing.height : source.height));
            rendered = {};
        }
        auto& backing = raster->backing;
        auto& graphics = raster->graphics;
        TossPaintTiming timing(!layer);
        if (rendered.cx == frame.width && rendered.cy == frame.height &&
            scale_x == frame.scale_x && scale_y == frame.scale_y && radians == frame.radians) {
            const bool moved = SetWindowPos(layer, nullptr, frame.x, frame.y, 0, 0,
                SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER) != FALSE;
            timing.mark(TossPaintStage::Move);
            return moved;
        }
        for (int row = 0; row < frame.height; ++row)
            std::fill_n(backing.pixels + static_cast<std::size_t>(row) * backing.width, frame.width, 0u);
        const double co = std::cos(frame.radians), si = std::sin(frame.radians);
        auto transform = [&](double x, double y) {
            x *= frame.scale_x;
            y *= frame.scale_y;
            return Gdiplus::PointF(static_cast<float>(x * co - y * si + frame.width / 2.0),
                                   static_cast<float>(x * si + y * co + frame.height / 2.0));
        };
        const double x = source.width / 2.0, y = source.height / 2.0;
        const Gdiplus::PointF corners[]{transform(-x, -y), transform(x, -y), transform(-x, y)};
        timing.mark(TossPaintStage::Clear);
        const auto result = graphics.DrawImage(&src_image, corners, 3, 0, 0, static_cast<float>(source.width),
                                               static_cast<float>(source.height), Gdiplus::UnitPixel, &attributes);
        timing.mark(TossPaintStage::DrawImage);
        if (result != Gdiplus::Ok) return false;
        graphics.Flush(Gdiplus::FlushIntentionSync);
        timing.mark(TossPaintStage::Flush);
        POINT dest{frame.x, frame.y}, origin{};
        SIZE size{frame.width, frame.height};
        BLENDFUNCTION alpha{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        const bool uploaded = !layer || UpdateLayeredWindow(layer, nullptr, &dest, &size, backing.dc, &origin,
                                                            0, &alpha, ULW_ALPHA) != FALSE;
        if (layer) timing.mark(TossPaintStage::Upload);
        if (!uploaded) return false;
        rendered = size;
        scale_x = frame.scale_x;
        scale_y = frame.scale_y;
        radians = frame.radians;
        return true;
    }


private:

    // Initialized before the GDI+ image members; destroyed after them.
    class GdiPlusSession {
    public:
        GdiPlusSession() {
            Gdiplus::GdiplusStartupInput input;
            if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok)
                throw std::runtime_error("cannot start popup toss compositor");
        }
        ~GdiPlusSession() { Gdiplus::GdiplusShutdown(token); }
    private:
        ULONG_PTR token{};
    } gdiplus;
    struct Raster {
        TossDib backing;
        Gdiplus::Bitmap image;
        Gdiplus::Graphics graphics;
        Raster(int width, int height)
            : backing(width, height), image(width, height, width * 4, PixelFormat32bppPARGB,
                reinterpret_cast<BYTE*>(backing.pixels)), graphics(&image) {
            if (image.GetLastStatus() != Gdiplus::Ok || graphics.GetLastStatus() != Gdiplus::Ok)
                throw std::runtime_error("cannot initialize popup transform backing");
            graphics.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
            graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        }
    };
    Gdiplus::Bitmap src_image;
    std::unique_ptr<Raster> raster;
    Gdiplus::ImageAttributes attributes;
    HWND layer{};
    SIZE rendered{};
    double scale_x = 0, scale_y = 0, radians = 0;
    Pointer pointer{};
    void* pointer_context{};
    bool interactive = false;

    static LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM w, LPARAM l) noexcept {
        if (msg == WM_NCCREATE) {
            const auto create = reinterpret_cast<const CREATESTRUCTW*>(l);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* state = reinterpret_cast<TossPresentation*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCHITTEST) return state && state->interactive ? HTCLIENT : HTTRANSPARENT;
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (state && state->pointer && state->pointer(state->pointer_context, hwnd, msg, w, l)) return 0;
        if (msg == WM_PRINTCLIENT || msg == WM_PRINT) {
            const auto self = reinterpret_cast<const TossPresentation*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (self && self->raster && w) BitBlt(reinterpret_cast<HDC>(w), 0, 0, self->rendered.cx, self->rendered.cy,
                                                  self->raster->backing.dc, 0, 0, SRCCOPY);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, w, l);
    }
};

} // namespace domiro::panel
