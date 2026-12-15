#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "win32_present.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

namespace domiro {
namespace {

constexpr wchar_t window_class[] = L"Domiro.RenderPreview";

[[noreturn]] void win32_error(const char* operation) {
    const auto error = GetLastError();
    throw std::runtime_error(std::string(operation) + " failed (Win32 error " + std::to_string(error) + ")");
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_NCHITTEST:
        // The layered window manager already excludes zero-alpha pixels.
        return HTCAPTION;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) {
            DestroyWindow(window);
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace

LayeredFrameUploader::LayeredFrameUploader(LayeredFrameUploader&& other) noexcept
    : dc_(std::exchange(other.dc_, nullptr)), bitmap_(std::exchange(other.bitmap_, nullptr)),
      stock_(std::exchange(other.stock_, nullptr)), pixels_(std::exchange(other.pixels_, nullptr)),
      width_(std::exchange(other.width_, 0)), height_(std::exchange(other.height_, 0)),
      window_(std::exchange(other.window_, nullptr)) {}

LayeredFrameUploader::~LayeredFrameUploader() {
    if (stock_) SelectObject(dc_, stock_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
}

bool LayeredFrameUploader::upload(HWND window, const Frame& frame, std::optional<RECT> damage) {
    submitted_={};
    // The native call can dispatch window messages synchronously. A reentrant
    // resize must not overwrite or deselect the outer upload's source.
    if (submitting_) {
        invalidate(); // Nested full submit breaks the retained native/DIB correspondence.
        LayeredFrameUploader nested;
        const bool sent=nested.upload(window, frame);
        submitted_=nested.submitted_area();
        return sent;
    }
    if (!window || !IsWindow(window) || !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED)) {
        throw std::runtime_error("frame upload requires an existing WS_EX_LAYERED window");
    }
    if (frame.width < 1 || frame.height < 1 || frame.width > max_extent || frame.height > max_extent ||
        static_cast<std::uint64_t>(frame.width) * frame.height > max_pixels ||
        frame.pixels.size() != static_cast<std::size_t>(frame.width) * frame.height) {
        throw std::runtime_error("invalid frame size for Win32 upload");
    }
    const bool retained = damage && window_ == window && width_ == frame.width && height_ == frame.height;
    const RECT extent{0, 0, frame.width, frame.height};
    RECT area = extent;
    if (retained && !IntersectRect(&area, &extent, &*damage)) return false;
    if (!dc_) {
        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) win32_error("CreateCompatibleDC");
    }
    if (frame.width != width_ || frame.height != height_) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = frame.width;
        info.bmiHeader.biHeight = -frame.height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr;
        const auto bitmap = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!bitmap) win32_error("CreateDIBSection");
        const auto previous = SelectObject(dc_, bitmap);
        if (!previous || previous == HGDI_ERROR) {
            const auto error = GetLastError();
            DeleteObject(bitmap);
            SetLastError(error);
            win32_error("SelectObject");
        }
        if (bitmap_) DeleteObject(bitmap_);
        else stock_ = previous;
        bitmap_ = bitmap;
        pixels_ = static_cast<unsigned char*>(pixels);
        width_ = frame.width;
        height_ = frame.height;
    }
    RECT changed{area.right, area.bottom, area.left, area.top};
    for (auto y = area.top; y < area.bottom; ++y) {
        const auto offset = static_cast<std::size_t>(y) * width_ + area.left;
        const auto* src = frame.pixels.data() + offset;
        auto* dst = pixels_ + offset * sizeof(Pixel);
        for (auto x = area.left; x < area.right; ++x, ++src, dst += sizeof(Pixel)) {
            const auto pixel = premultiply(*src);
            if (retained && std::memcmp(dst, &pixel, sizeof(pixel)) == 0) continue;
            std::memcpy(dst, &pixel, sizeof(pixel));
            if (retained) {
                changed.left = (std::min)(changed.left, x);
                changed.top = (std::min)(changed.top, y);
                changed.right = (std::max)(changed.right, x + 1);
                changed.bottom = y + 1;
            }
        }
    }
    if (retained && IsRectEmpty(&changed)) return false;
    SIZE size{frame.width, frame.height};
    POINT source{0, 0};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    window_ = window; // If reentered, the nested branch invalidates this cache.
    submitting_ = true;
    BOOL success = FALSE;
    if (retained && !EqualRect(&changed, &extent)) {
        UPDATELAYEREDWINDOWINFO info{};
        info.cbSize = sizeof(info);
        info.psize = &size;
        info.hdcSrc = dc_;
        info.pptSrc = &source;
        info.pblend = &blend;
        info.dwFlags = ULW_ALPHA | ULW_EX_NORESIZE;
        info.prcDirty = &changed;
        success = UpdateLayeredWindowIndirect(window, &info);
    }
    // Resizes and desktops/drivers rejecting a partial update can use the
    // same DIB: it already contains every unchanged premultiplied pixel.
    submitted_=success ? changed : extent;
    if (!success) success = UpdateLayeredWindow(window, nullptr, nullptr, &size, dc_, &source, 0, &blend, ULW_ALPHA);
    submitting_ = false;
    if (!success) {
        invalidate();
        win32_error("UpdateLayeredWindow");
    }
    return true;
}

void show_window(const Frame& frame) {
    if (std::none_of(frame.pixels.begin(), frame.pixels.end(), [](Pixel pixel) { return pixel.a != 0; })) {
        throw std::runtime_error("frame is fully transparent; use TGA output to inspect it");
    }
    SetProcessDPIAware();
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    wc.lpszClassName = window_class;
    if (!RegisterClassW(&wc)) win32_error("RegisterClassW");

    RECT work{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) win32_error("SPI_GETWORKAREA");
    const auto x = work.left + std::max(0L, (work.right - work.left - frame.width) / 2);
    const auto y = work.top + std::max(0L, (work.bottom - work.top - frame.height) / 2);
    const auto window = CreateWindowExW(WS_EX_LAYERED | WS_EX_APPWINDOW, window_class,
                                       L"Domiro Render Preview", WS_POPUP, x, y,
                                       frame.width, frame.height, nullptr, nullptr, instance, nullptr);
    if (!window) win32_error("CreateWindowExW");
    try {
        LayeredFrameUploader uploader;
        uploader.upload(window, frame);
        ShowWindow(window, SW_SHOW);
        MSG event{};
        BOOL result;
        while ((result = GetMessageW(&event, nullptr, 0, 0)) > 0) {
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
        if (result < 0) win32_error("GetMessageW");
    } catch (...) {
        if (IsWindow(window)) DestroyWindow(window);
        throw;
    }
}

} // namespace domiro
