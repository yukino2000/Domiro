#pragma once

#include "gpu.hpp"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <cstddef>
#include <cstdint>

namespace domiro::vk {

inline constexpr VkFormat scene_color = VK_FORMAT_R16G16B16A16_SFLOAT;
inline constexpr VkFormat scene_motion = VK_FORMAT_R32G32B32A32_SFLOAT;
inline constexpr VkFormat scene_depth = VK_FORMAT_D32_SFLOAT;
inline constexpr VkFormat readback_color = VK_FORMAT_B8G8R8A8_SRGB;
void check(VkResult result, const char* operation);
VkSampleCountFlagBits sample_count(int value);

class Device;
struct Buffer {
    Device* owner = nullptr;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    bool coherent = false;

    Buffer() = default;
    ~Buffer();
    Buffer(Buffer&& other) noexcept;
    Buffer& operator=(Buffer&& other) noexcept;
    void flush() const;
    void invalidate() const;
};
struct Image {
    Device* owner = nullptr;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;

    Image() = default;
    ~Image();
    Image(Image&& other) noexcept;
    Image& operator=(Image&& other) noexcept;
};

#define DOMIRO_VK_INSTANCE_FUNCTIONS(F) \
    F(DestroyInstance) F(EnumeratePhysicalDevices) F(GetPhysicalDeviceProperties) \
    F(GetPhysicalDeviceFeatures) F(GetPhysicalDeviceMemoryProperties) F(GetPhysicalDeviceQueueFamilyProperties) \
    F(GetPhysicalDeviceFormatProperties) F(GetPhysicalDeviceImageFormatProperties) \
    F(EnumerateDeviceExtensionProperties) F(CreateDevice) F(GetDeviceProcAddr)

#define DOMIRO_VK_DEVICE_FUNCTIONS(F) \
    F(DestroyDevice) F(DeviceWaitIdle) F(GetDeviceQueue) F(QueueSubmit) F(QueueWaitIdle) \
    F(CreateCommandPool) F(DestroyCommandPool) F(AllocateCommandBuffers) F(FreeCommandBuffers) \
    F(ResetCommandBuffer) F(BeginCommandBuffer) F(EndCommandBuffer) \
    F(CreateFence) F(DestroyFence) F(WaitForFences) F(ResetFences) \
    F(CreateBuffer) F(DestroyBuffer) F(GetBufferMemoryRequirements) F(BindBufferMemory) \
    F(AllocateMemory) F(FreeMemory) F(MapMemory) F(UnmapMemory) F(FlushMappedMemoryRanges) F(InvalidateMappedMemoryRanges) \
    F(CreateImage) F(DestroyImage) F(GetImageMemoryRequirements) F(BindImageMemory) F(CreateImageView) F(DestroyImageView) \
    F(CreateSampler) F(DestroySampler) F(CreateShaderModule) F(DestroyShaderModule) \
    F(CreateRenderPass) F(DestroyRenderPass) F(CreateFramebuffer) F(DestroyFramebuffer) \
    F(CreateDescriptorSetLayout) F(DestroyDescriptorSetLayout) F(CreateDescriptorPool) F(DestroyDescriptorPool) \
    F(ResetDescriptorPool) F(AllocateDescriptorSets) F(FreeDescriptorSets) F(UpdateDescriptorSets) \
    F(CreatePipelineLayout) F(DestroyPipelineLayout) F(CreateGraphicsPipelines) F(CreateComputePipelines) F(DestroyPipeline) \
    F(CmdPipelineBarrier) F(CmdFillBuffer) F(CmdCopyBuffer) F(CmdCopyBufferToImage) F(CmdCopyImageToBuffer) F(CmdCopyImage) F(CmdResolveImage) F(CmdBlitImage) \
    F(CmdClearColorImage) F(CmdClearDepthStencilImage) F(CmdBeginRenderPass) F(CmdEndRenderPass) \
    F(CmdBindPipeline) F(CmdBindDescriptorSets) F(CmdPushConstants) F(CmdBindVertexBuffers) F(CmdSetViewport) \
    F(CmdSetScissor) F(CmdSetDepthBias) F(CmdDraw) F(CmdDispatch)

// Select mip-blit capabilities only for the formats required by the scene.
struct TextureMipRequirements { bool srgb=false, data=false; };
class Device {
public:
    explicit Device(const RenderOptions& options, TextureMipRequirements authored_mips = {}, bool fog_depth_input=false,
                    bool spatial_streaming=false, bool require_alpha_to_one=false, bool spatial_coverage=false);
    ~Device();
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    bool large_points = false, fill_mode_non_solid = false;
    bool alpha_to_one = false;
    VkPhysicalDeviceMemoryProperties memory_properties{};
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::uint32_t queue_family = 0;
    VkQueueFlags queue_flags = 0;
    RenderDevice info{};

#define DOMIRO_VK_DECLARE(name) PFN_vk##name name = nullptr;
    DOMIRO_VK_INSTANCE_FUNCTIONS(DOMIRO_VK_DECLARE)
    DOMIRO_VK_DEVICE_FUNCTIONS(DOMIRO_VK_DECLARE)
#undef DOMIRO_VK_DECLARE

    Buffer buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host = true);
    Image image(VkExtent2D extent, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, std::uint32_t mip_levels = 1,
                VkImageCreateFlags flags = 0);
    Image image(VkExtent3D extent, VkFormat format, VkImageUsageFlags usage);
    VkShaderModule shader(const std::uint32_t* words, std::size_t bytes) const;
    std::uint32_t memory_type(std::uint32_t allowed, VkMemoryPropertyFlags required,
                              VkMemoryPropertyFlags preferred = 0) const;

private:
    void destroy() noexcept;
    void* loader_ = nullptr;
    PFN_vkGetInstanceProcAddr proc_ = nullptr;
};

} // namespace domiro::vk
