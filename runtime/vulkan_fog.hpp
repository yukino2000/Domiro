// SPDX-License-Identifier: MIT
#pragma once

#include "camera.hpp"
#include "scene.hpp"
#include "vulkan_device.hpp"
#include <memory>

namespace domiro::vk {
// Caller finishes the scene pass first: sampled-layout color
// and depth-read-only D32. All frame resources are fenced between calls.
class FogPass {
public:
    FogPass(Device&, const FogScene&, VkSampleCountFlagBits samples, VkFormat depthFormat);
    ~FogPass();
    void resize(VkExtent2D,VkImageView sceneColor,const Image& sceneDepth);
    void reset_target() noexcept;
    VkRenderPass pass() const noexcept;
    VkDescriptorSetLayout scene_layout() const noexcept;
    VkDescriptorSet scene_set() const noexcept;
    // Draws the fogged backdrop against read-only opaque depth. Leaves the
    // pass open for the caller's sorted translucent draws and EndRenderPass.
    void begin_composite(VkCommandBuffer,const FogScene&,const CameraView&,const SceneLight* directional,
                         const std::vector<ShaderUniform>& globals,float time,bool affectBackground);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
