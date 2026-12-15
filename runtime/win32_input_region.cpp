#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "win32_input_region.hpp"
#include "render.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace domiro {
namespace {
bool same_rect(const RECT& a, const RECT& b) noexcept {
    return a.left == b.left && a.right == b.right && a.top == b.top && a.bottom == b.bottom;
}
} // namespace

bool Win32InputRegion::update(HWND window, RECT area, const std::uint8_t* mask, int stride, RECT extra,
                             const std::array<POINT, 4>* quad) {
    RECT local{};
    if (!GetClientRect(window, &local) || !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP)) {
        throw std::invalid_argument("native input region requires a Win32 no-redirection window");
    }
    RECT clipped{}, bounds{};
    if (mask && !IsRectEmpty(&area)) {
        if (area.left < 0 || area.top < 0 || area.right > max_extent || area.bottom > max_extent ||
            stride < area.right - area.left || stride > max_extent) {
            throw std::invalid_argument("invalid Win32 input mask extent");
        }
        IntersectRect(&clipped, &area, &local);
    }
    IntersectRect(&extra, &extra, &local);
    UnionRect(&bounds, &clipped, &extra);
    // RGNDATAHEADER has the alignment/layout of two RECTs. Reserve those
    // slots so the reusable rectangle vector can be handed to GDI directly.
    static_assert(sizeof(RGNDATAHEADER) == 2 * sizeof(RECT) && alignof(RECT) >= alignof(RGNDATAHEADER));
    constexpr std::size_t header = 2;
    pending_.clear();
    pending_.resize(header);
    auto last_start = header;
    for (LONG y = bounds.top; y < bounds.bottom; ++y) {
        const bool in_mask = y >= clipped.top && y < clipped.bottom;
        const bool in_extra = y >= extra.top && y < extra.bottom;
        if (!in_mask && !in_extra) { last_start = pending_.size(); continue; }
        const LONG left = !in_mask ? extra.left : !in_extra ? clipped.left : (std::min)(clipped.left, extra.left);
        const LONG right = !in_mask ? extra.right : !in_extra ? clipped.right : (std::max)(clipped.right, extra.right);
        const auto* row = in_mask ? mask + static_cast<std::size_t>(y - area.top) * stride : nullptr;
        runs_.clear();
        for (LONG x = left; x < right;) {
            if (in_extra && x >= extra.left && x < extra.right) {
                const auto begin = x;
                x = extra.right;
                if (!runs_.empty() && runs_.back().right == begin) runs_.back().right = x;
                else runs_.push_back({begin, y, x, y + 1});
            } else if (row && x >= clipped.left && x < clipped.right) {
                if (row[x - area.left]) {
                    if (!runs_.empty() && runs_.back().right == x) ++runs_.back().right;
                    else runs_.push_back({x, y, x + 1, y + 1});
                }
                ++x;
            } else if (in_extra && x < extra.left) {
                x = extra.left;
            } else if (row && x < clipped.left) {
                x = clipped.left;
            } else break;
        }
        if (runs_.size() == pending_.size() - last_start &&
            std::equal(runs_.begin(), runs_.end(), pending_.begin() + last_start, [](const RECT& a, const RECT& b) {
                return a.left == b.left && a.right == b.right && a.top == b.bottom;
            })) {
            for (auto i = last_start; i < pending_.size(); ++i) ++pending_[i].bottom;
        } else {
            last_start = pending_.size();
            pending_.insert(pending_.end(), runs_.begin(), runs_.end());
        }
    }
    const bool same_quad = has_quad_ == (quad != nullptr) && (!quad || (same_rect(local, client_) &&
        std::equal(quad->begin(), quad->end(), quad_.begin(), [](POINT a, POINT b) {
            return a.x == b.x && a.y == b.y;
        })));
    if (window_ == window && same_quad && region_.size() == pending_.size() &&
        std::equal(pending_.begin() + header, pending_.end(), region_.begin() + header, same_rect)) return false;
    const auto count = pending_.size() - header;
    HRGN region{};
    if (count) {
        RECT covered{bounds.right, pending_[header].top, bounds.left, pending_.back().bottom};
        for (auto i = header; i < pending_.size(); ++i) {
            covered.left = (std::min)(covered.left, pending_[i].left);
            covered.right = (std::max)(covered.right, pending_[i].right);
        }
        const RGNDATAHEADER rh{sizeof(RGNDATAHEADER), RDH_RECTANGLES, static_cast<DWORD>(count),
                               static_cast<DWORD>(count * sizeof(RECT)), covered};
        std::memcpy(pending_.data(), &rh, sizeof(rh));
        region = ExtCreateRegion(nullptr, static_cast<DWORD>(pending_.size() * sizeof(RECT)),
                                 reinterpret_cast<const RGNDATA*>(pending_.data()));
    } else region = CreateRectRgn(0, 0, 0, 0);
    if (!region) throw std::runtime_error("cannot create native input region");
    if (quad) {
        auto polygon = CreatePolygonRgn(quad->data(), static_cast<int>(quad->size()), WINDING);
        auto clip = CreateRectRgnIndirect(&local);
        const bool combined = polygon && clip &&
            CombineRgn(polygon, polygon, clip, RGN_AND) != ERROR &&
            CombineRgn(region, region, polygon, RGN_OR) != ERROR;
        if (polygon) DeleteObject(polygon);
        if (clip) DeleteObject(clip);
        if (!combined) {
            DeleteObject(region);
            throw std::runtime_error("cannot create native panel input polygon");
        }
    }
    if (!SetWindowRgn(window, region, TRUE)) {
        DeleteObject(region); // Ownership transfers to Windows only on success.
        throw std::runtime_error("cannot set native input region");
    }
    window_ = window;
    client_ = local;
    has_quad_ = quad != nullptr;
    if (quad) quad_ = *quad;
    region_.swap(pending_);
    return true;
}

} // namespace domiro
