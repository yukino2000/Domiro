#pragma once

#include <array>
#include <cstdint>
#include <vector>
#include <windows.h>

namespace domiro {

// Native pixel-exact hit geometry for a borderless WS_EX_NOREDIRECTIONBITMAP
// HWND. Its WindowProc may host real input controls/IME, but the region itself
// has no visual pixels. The optional panel shape is a native rectangle or
// an affine-transformed quadrilateral in client pixels.
class Win32InputRegion {
public:
    bool update(HWND window, RECT mask_area, const std::uint8_t* mask, int stride, RECT extra = {},
                const std::array<POINT, 4>* quad = nullptr);
    void invalidate() noexcept { window_ = nullptr; }

private:
    HWND window_{};
    RECT client_{};
    std::array<POINT, 4> quad_{};
    bool has_quad_ = false;
    std::vector<RECT> region_, pending_, runs_;
};

} // namespace domiro
