// SPDX-License-Identifier: MIT
#pragma once
#include "vulkan_device.hpp"
#include "shaders/effects_fullscreen_vert.inc"
#include "shaders/depth_snapshot_frag.inc"
#include "shaders/depth_snapshot_ms_frag.inc"
#include <stdexcept>
#include <utility>

namespace domiro::vk {
// One renderer and active view. The source is its stored opaque depth; the
// destination is a single-sample float image, never the active depth attachment.
class DepthSnapshot {
public:
    static constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    static constexpr VkFormat format = VK_FORMAT_R32_SFLOAT;

    static void require_support(Device& d, VkFormat source_format, VkSampleCountFlagBits samples) {
        const auto supports=[&](VkFormat f, VkImageUsageFlags flags, VkSampleCountFlagBits count) {
            VkImageFormatProperties properties{};
            const auto result=d.GetPhysicalDeviceImageFormatProperties(d.physical,f,VK_IMAGE_TYPE_2D,
                VK_IMAGE_TILING_OPTIMAL,flags,0,&properties);
            if (result==VK_ERROR_FORMAT_NOT_SUPPORTED) return false;
            check(result,"query Vulkan depth snapshot format");
            return bool(properties.sampleCounts & count);
        };
        if (!supports(source_format,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,samples) ||
            !supports(format,usage,VK_SAMPLE_COUNT_1_BIT))
            throw std::runtime_error("Vulkan depth textures require sampled opaque depth at the selected MSAA count and sampled R32_SFLOAT color attachments");
    }

    DepthSnapshot(Device& device, VkSampleCountFlagBits samples) : d(device) {
        try { create(samples!=VK_SAMPLE_COUNT_1_BIT); }
        catch (...) { destroy(); throw; }
    }
    ~DepthSnapshot() { destroy(); }
    DepthSnapshot(const DepthSnapshot&) = delete;
    DepthSnapshot& operator=(const DepthSnapshot&) = delete;

    VkImageView view() const { return image.view; }
    void forget_source() { source_view=VK_NULL_HANDLE; }
    void prepare(VkExtent2D size, VkImageView source) {
        if (!image.image || size.width!=extent.width || size.height!=extent.height) {
            auto fresh=d.image(size,format,usage,VK_IMAGE_ASPECT_COLOR_BIT);
            const VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,1,&fresh.view,
                size.width,size.height,1};
            VkFramebuffer next{};
            check(d.CreateFramebuffer(d.device,&info,nullptr,&next),"create Vulkan depth snapshot framebuffer");
            if (target) d.DestroyFramebuffer(d.device,target,nullptr);
            target=next;
            image=std::move(fresh);
            extent=size;
        }
        if (source==source_view) return;
        const VkDescriptorImageInfo info{sampler,source,depth_read};
        const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&info,nullptr,nullptr};
        d.UpdateDescriptorSets(d.device,1,&write,0,nullptr);
        source_view=source;
    }

    // Called between scene passes. Restore the actual depth attachment (both
    // aspects for combined formats) before the resumed transparent pass loads it.
    void record(VkCommandBuffer cmd, VkImage source, VkImageAspectFlags aspects, VkRect2D area) const {
        constexpr auto attachment=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto fragment=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr auto read=VK_ACCESS_SHADER_READ_BIT;
        constexpr auto depth_write=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        constexpr auto depth_rw=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | depth_write;
        const auto transition=[&](VkImageLayout before,VkImageLayout after,VkPipelineStageFlags first,
                                   VkPipelineStageFlags second,VkAccessFlags access_before,VkAccessFlags access_after) {
            const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,access_before,access_after,
                before,after,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,source,{aspects,0,1,0,1}};
            d.CmdPipelineBarrier(cmd,first,second,0,0,nullptr,0,nullptr,1,&barrier);
        };
        transition(attachment,depth_read,tests,fragment,depth_write,read);
        const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,target,area,0,nullptr};
        const VkViewport viewport{0,0,float(extent.width),float(extent.height),0,1};
        d.CmdBeginRenderPass(cmd,&begin,VK_SUBPASS_CONTENTS_INLINE);
        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,nullptr);
        d.CmdSetViewport(cmd,0,1,&viewport);
        d.CmdSetScissor(cmd,0,1,&area);
        d.CmdDraw(cmd,3,1,0,0);
        d.CmdEndRenderPass(cmd);
        transition(depth_read,attachment,fragment,tests,read,depth_rw);
    }

private:
    static constexpr auto depth_read = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    static constexpr auto sampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    Device& d;
    Image image;
    VkExtent2D extent{};
    VkImageView source_view{};
    VkFramebuffer target{};
    VkRenderPass pass{};
    VkSampler sampler{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};

    void destroy() noexcept {
        if (target) d.DestroyFramebuffer(d.device,target,nullptr);
        if (pipeline) d.DestroyPipeline(d.device,pipeline,nullptr);
        if (layout) d.DestroyPipelineLayout(d.device,layout,nullptr);
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (set_layout) d.DestroyDescriptorSetLayout(d.device,set_layout,nullptr);
        if (sampler) d.DestroySampler(d.device,sampler,nullptr);
        if (pass) d.DestroyRenderPass(d.device,pass,nullptr);
    }

    void create(bool msaa) {
        const VkAttachmentDescription attachment{0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_STORE,VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_IMAGE_LAYOUT_UNDEFINED,sampled};
        const VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkSubpassDescription subpass{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,1,&ref,nullptr,nullptr,0,nullptr};
        const VkSubpassDependency deps[]{
            {VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,0},
            {0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,0}};
        const VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,1,&attachment,1,&subpass,2,deps};
        check(d.CreateRenderPass(d.device,&rp,nullptr,&pass),"create Vulkan depth snapshot pass");
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter=si.minFilter=VK_FILTER_NEAREST;
        si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(d.CreateSampler(d.device,&si,nullptr,&sampler),"create Vulkan depth snapshot sampler");
        const VkDescriptorSetLayoutBinding binding{0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
        const VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,1,&binding};
        check(d.CreateDescriptorSetLayout(d.device,&sl,nullptr,&set_layout),"create Vulkan depth snapshot descriptor layout");
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
        check(d.CreateDescriptorPool(d.device,&pi,nullptr,&pool),"create Vulkan depth snapshot descriptor pool");
        const VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&set_layout};
        check(d.AllocateDescriptorSets(d.device,&alloc,&set),"allocate Vulkan depth snapshot descriptor");
        const VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&set_layout,0,nullptr};
        check(d.CreatePipelineLayout(d.device,&pl,nullptr,&layout),"create Vulkan depth snapshot pipeline layout");

        using namespace vulkan_scene::spirv;
        struct Module {
            Device& d; VkShaderModule shader;
            ~Module() { d.DestroyShaderModule(d.device,shader,nullptr); }
        } vert{d,d.shader(effects_fullscreen_vert,sizeof(effects_fullscreen_vert))},
          frag{d,msaa?d.shader(depth_snapshot_ms_frag,sizeof(depth_snapshot_ms_frag)):
                      d.shader(depth_snapshot_frag,sizeof(depth_snapshot_frag))};
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vert.shader,"main",nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,frag.shader,"main",nullptr}};
        const VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,nullptr,0,
            VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,VK_FALSE};
        const VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState target_blend{};
        target_blend.colorWriteMask=VK_COLOR_COMPONENT_R_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=1;
        blend.pAttachments=&target_blend;
        constexpr VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,states};
        const VkGraphicsPipelineCreateInfo graphics{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,&vertex,&ia,
            nullptr,&vp,&raster,&samples,nullptr,&blend,&dyn,layout,pass,0,VK_NULL_HANDLE,-1};
        check(d.CreateGraphicsPipelines(d.device,VK_NULL_HANDLE,1,&graphics,nullptr,&pipeline),"create Vulkan depth snapshot pipeline");
    }
};
} // namespace domiro::vk
