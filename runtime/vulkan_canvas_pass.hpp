// SPDX-License-Identifier: MIT
#pragma once

#include "canvas_item.hpp"
#include "vulkan_device.hpp"

namespace domiro::vk {
// The device, command buffer and submission belong to the scene renderer.
// Both scene and result are straight-alpha display BGRA8 in TRANSFER_SRC_OPTIMAL.
// The scene remains intact. Consume the result before the next recording.
class CanvasPass {
public:
    explicit CanvasPass(Device&);
    ~CanvasPass();
    VkImage record(VkCommandBuffer cmd,VkImage scene,VkExtent2D extent,float time,
                   const std::vector<CanvasItemDraw>& post,const std::vector<CanvasItemDraw>& hud);
    // Only after successful completion. An abandoned recording is retried on the next call.
    void commit() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace domiro::vk
