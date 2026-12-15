#pragma once

#include "vulkan_device.hpp"
#include <memory>

namespace domiro {
struct RenderScene;
struct Camera;
struct SkyProgram;
namespace vulkan_sky {

// Owns the authored sky passes and optional spatial reflection/irradiance atlas.
class Pass {
public:
    Pass(vk::Device&, VkRenderPass main, VkSampleCountFlagBits, bool temporal, const SkyProgram&, bool environment);
    ~Pass();
    Pass(const Pass&) = delete;
    Pass& operator=(const Pass&) = delete;
    void prepare(VkExtent2D, const RenderScene&, const Camera&, float elapsed_seconds);
    void record(VkCommandBuffer);
    void draw(VkCommandBuffer);
    void submitted() noexcept;
    VkImageView environment_view() const noexcept;
    VkDescriptorSetLayout environment_layout() const noexcept;
    VkDescriptorSet environment_set() const noexcept;

private:
    struct State;
    std::unique_ptr<State> impl_;
};

} // namespace vulkan_sky
} // namespace domiro
