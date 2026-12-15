#pragma once

#include "render.hpp"
#include <optional>
#include <windows.h>

namespace domiro {

// Per-surface upload storage for an existing WS_EX_LAYERED window on its GUI
// thread. The input is straight-alpha; the reusable DIB uses premultiplied BGRA.
// Leaves window origin, visibility and lifetime to the caller.
class LayeredFrameUploader {
public:
    LayeredFrameUploader() = default;
    LayeredFrameUploader(LayeredFrameUploader&& other) noexcept;
    ~LayeredFrameUploader();
    // Damage is a conservative, half-open, surface-local rect, including both
    // new pixels and erasures. nullopt supplies a complete frame. Returns true
    // if a native submission was needed. New HWNDs/extents always upload fully.
    bool upload(HWND window, const Frame& frame, std::optional<RECT> damage = std::nullopt);
    RECT submitted_area() const noexcept { return submitted_; }
    void invalidate() noexcept { window_ = nullptr; }

private:
    RECT submitted_{};
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ stock_ = nullptr;
    unsigned char* pixels_ = nullptr;
    int width_ = 0, height_ = 0;
    HWND window_ = nullptr;
    bool submitting_ = false;
};

} // namespace domiro
