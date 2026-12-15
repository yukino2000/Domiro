// SPDX-License-Identifier: MIT
#pragma once

#include "scene.hpp"
#include <algorithm>
#include <cstring>

namespace domiro {

// Per-consumer, render-thread-owned frames. The sealed scene and its texture
// inventory never mutate, and auxiliary sessions cannot access this bank.
struct CameraTextureFrames {
    struct Slot {
        std::size_t index;
        std::uint64_t revision = 0;
        std::optional<Frame> frame;
    };
    std::vector<Slot> slots;

    const Slot& get(std::size_t index) const {
        for (const auto& slot : slots) if (slot.index == index && slot.frame) return slot;
        throw std::logic_error("camera texture has no completed frame");
    }
    bool publish(std::size_t ordinal, Frame frame) {
        auto& slot = slots[ordinal];
        if (slot.frame && frame.pixels.size()==slot.frame->pixels.size() &&
            std::memcmp(frame.pixels.data(),slot.frame->pixels.data(),frame.pixels.size()*sizeof(Pixel))==0) return false;
        slot.frame = std::move(frame);
        ++slot.revision;
        return true;
    }
};

inline bool samples_camera_texture(const RenderScene& scene, const SceneMaterial& material) {
    if (scene.camera_textures.empty() || !material.shader) return false;
    for (const auto slot : material.shader->spatial_textures) if (slot >= 0 &&
        std::size_t(slot) < scene.textures.size() && scene.textures[slot].camera_capture) return true;
    return false;
}

inline bool triangle_visible_in_camera(const SceneTriangle& triangle, const CameraView& view) {
    return (triangle.render_layers & view.cull_mask()) != 0;
}

// Split only at visibility changes; never compact/reindex triangles, so R32
// ownership, source-local indices, and picking all retain the original order.
template<class Emit>
inline void visible_triangle_spans(const RenderScene& scene, std::uint32_t mask, std::size_t first, std::size_t count,
                                   const Emit& emit) {
    const auto end = first+count;
    const auto visible = [&](std::size_t i) { return (scene.triangles[i].render_layers & mask) != 0; };
    while (first<end) {
        if (!visible(first)) { ++first; continue; }
        auto next = first+1;
        while (next<end && visible(next)) ++next;
        emit(first,next-first);
        first=next;
    }
}

} // namespace domiro
