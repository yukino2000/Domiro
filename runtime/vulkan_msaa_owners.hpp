// SPDX-License-Identifier: MIT
#pragma once
#include "vulkan_device.hpp"
#include <utility>

namespace domiro::vk {
class MsaaOwners {
    static constexpr auto owner_format=VK_FORMAT_R32G32_UINT;
    static constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    static constexpr auto color_layout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    static constexpr auto depth_layout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    static constexpr auto copy_src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    static constexpr auto owner_usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    Device& d;
    VkSampleCountFlagBits samples;
    VkExtent2D extent{};
    Image owners, resolved;
    VkRenderPass appearance{}, resolve{};
    VkFramebuffer target{}, output{};
    VkRect2D current_resolve{};
    VkSampler sampler{};
    VkDescriptorSetLayout binding{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkPipelineLayout layout{};
    VkPipeline program{};
public:
    MsaaOwners(Device& device,VkSampleCountFlagBits count,bool load_sky):d(device),samples(count) {
        VkImageFormatProperties support{};
        const auto status=d.GetPhysicalDeviceImageFormatProperties(d.physical,owner_format,VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL,owner_usage,0,&support);
        if (status==VK_ERROR_FORMAT_NOT_SUPPORTED || (status==VK_SUCCESS && !(support.sampleCounts&samples)))
            throw std::invalid_argument("Vulkan alpha-to-coverage ownership needs sampled multisampled R32G32_UINT");
        check(status,"query Vulkan multisample owner attachment");
        appearance=make_pass(false,load_sky);
    }
    ~MsaaOwners() {
        reset_target();
        if (program) d.DestroyPipeline(d.device,program,nullptr);
        if (layout) d.DestroyPipelineLayout(d.device,layout,nullptr);
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (binding) d.DestroyDescriptorSetLayout(d.device,binding,nullptr);
        if (sampler) d.DestroySampler(d.device,sampler,nullptr);
        if (resolve) d.DestroyRenderPass(d.device,resolve,nullptr);
        d.DestroyRenderPass(d.device,appearance,nullptr);
    }
    MsaaOwners(const MsaaOwners&)=delete;
    MsaaOwners& operator=(const MsaaOwners&)=delete;
    VkRenderPass pass() const { return appearance; }
    void reset_target() noexcept {
        if (target) d.DestroyFramebuffer(d.device,std::exchange(target,VK_NULL_HANDLE),nullptr);
        if (output) d.DestroyFramebuffer(d.device,std::exchange(output,VK_NULL_HANDLE),nullptr);
        owners={}; resolved={}; extent={};
        current_resolve={};
    }
    void prepare(VkExtent2D size,VkImageView color,VkImageView depth) {
        if (target) return;
        auto fresh=d.image(size,owner_format,owner_usage,VK_IMAGE_ASPECT_COLOR_BIT,samples);
        const VkImageView views[]{color,depth,fresh.view};
        target=framebuffer(appearance,size,views,3);
        owners=std::move(fresh); extent=size;
    }
    void begin_appearance(VkCommandBuffer cmd) {
        current_resolve={};
        VkClearValue clear[3]{};
        clear[1].depthStencil={0,0};
        begin_pass(cmd,appearance,target,{{0,0},extent},3,clear);
    }
    VkImage result() const { return resolved.image; }
    bool needs_resolve(VkRect2D rect) const {
        const auto& cached=current_resolve;
        return cached.extent.width==0 || rect.offset.x<cached.offset.x || rect.offset.y<cached.offset.y ||
            rect.offset.x+int(rect.extent.width)>cached.offset.x+int(cached.extent.width) ||
            rect.offset.y+int(rect.extent.height)>cached.offset.y+int(cached.extent.height);
    }
    void mark_resolved(VkRect2D rect) { current_resolve=rect; }
    template<class MakePipeline> void prepare_resolve(MakePipeline&& make_pipeline) {
        if (!resolve) resolve=make_pass(true,false);
        if (!sampler) {
            VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            info.addressModeU=info.addressModeV=info.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            check(d.CreateSampler(d.device,&info,nullptr,&sampler),"create Vulkan multisample owner sampler");
        }
        if (!binding) {
            const VkDescriptorSetLayoutBinding row{0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
            const VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,1,&row};
            check(d.CreateDescriptorSetLayout(d.device,&info,nullptr,&binding),"create Vulkan multisample owner binding");
        }
        if (!pool) {
            const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1};
            const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
            check(d.CreateDescriptorPool(d.device,&pi,nullptr,&pool),"create Vulkan multisample owner descriptor pool");
        }
        if (!set) {
            const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&binding};
            check(d.AllocateDescriptorSets(d.device,&ai,&set),"allocate Vulkan multisample owner descriptor");
        }
        if (!layout) {
            const VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&binding,0,nullptr};
            check(d.CreatePipelineLayout(d.device,&info,nullptr,&layout),"create Vulkan multisample owner resolve layout");
        }
        if (!program) program=make_pipeline(resolve,layout);
        if (output) return;
        auto fresh=d.image(extent,VK_FORMAT_R32_UINT,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
        output=framebuffer(resolve,extent,&fresh.view,1);
        resolved=std::move(fresh);
        const VkDescriptorImageInfo image{sampler,owners.view,sampled};
        const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&image,nullptr,nullptr};
        d.UpdateDescriptorSets(d.device,1,&write,0,nullptr);
    }
    void record_resolve(VkCommandBuffer cmd,VkRect2D rect) const {
        begin_pass(cmd,resolve,output,rect,0,nullptr);
        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,program);
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,nullptr);
        d.CmdDraw(cmd,3,1,0,0);
        d.CmdEndRenderPass(cmd);
    }
private:
    VkFramebuffer framebuffer(VkRenderPass pass,VkExtent2D size,const VkImageView* views,unsigned count) const {
        const VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,count,views,size.width,size.height,1};
        VkFramebuffer result{};
        check(d.CreateFramebuffer(d.device,&info,nullptr,&result),"create Vulkan multisample owner framebuffer");
        return result;
    }
    void begin_pass(VkCommandBuffer cmd,VkRenderPass pass,VkFramebuffer fb,VkRect2D rect,
                    unsigned count,const VkClearValue* clear) const {
        const VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,fb,rect,count,clear};
        const VkViewport viewport{0,0,float(extent.width),float(extent.height),0,1};
        d.CmdBeginRenderPass(cmd,&info,VK_SUBPASS_CONTENTS_INLINE);
        d.CmdSetViewport(cmd,0,1,&viewport);
        d.CmdSetScissor(cmd,0,1,&rect);
    }
    VkRenderPass make_pass(bool resolving,bool load_sky) const {
        constexpr auto clear=VK_ATTACHMENT_LOAD_OP_CLEAR;
        constexpr auto discard=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        constexpr auto store=VK_ATTACHMENT_STORE_OP_STORE;
        constexpr auto discard_store=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        constexpr auto undefined=VK_IMAGE_LAYOUT_UNDEFINED;
        const VkAttachmentDescription attachments[]{
            {0,resolving?VK_FORMAT_R32_UINT:scene_color,resolving?VK_SAMPLE_COUNT_1_BIT:samples,
                resolving?discard:load_sky?VK_ATTACHMENT_LOAD_OP_LOAD:clear,store,discard,discard_store,
                load_sky?sampled:undefined,resolving?copy_src:sampled},
            {0,scene_depth,samples,clear,discard_store,discard,discard_store,undefined,depth_layout},
            {0,owner_format,samples,clear,store,discard,discard_store,undefined,sampled}};
        const VkAttachmentReference colors[]{{0,color_layout},{2,color_layout}}, depth{1,depth_layout};
        const VkSubpassDescription sub{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,resolving?1u:2u,colors,nullptr,
            resolving?nullptr:&depth,0,nullptr};
        constexpr VkPipelineStageFlags color=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        constexpr VkPipelineStageFlags frag=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr VkAccessFlags write=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        const VkSubpassDependency deps[]{
            {VK_SUBPASS_EXTERNAL,0,color|frag,color|tests,write|VK_ACCESS_SHADER_READ_BIT,
                write|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,0},
            {0,VK_SUBPASS_EXTERNAL,color,resolving?VK_PIPELINE_STAGE_TRANSFER_BIT:frag,write,
                VkAccessFlags(resolving?VK_ACCESS_TRANSFER_READ_BIT:VK_ACCESS_SHADER_READ_BIT),0}};
        const VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,resolving?1u:3u,attachments,1,&sub,2,deps};
        VkRenderPass result{};
        check(d.CreateRenderPass(d.device,&info,nullptr,&result),"create Vulkan multisample owner pass");
        return result;
    }
};
} // namespace domiro::vk
