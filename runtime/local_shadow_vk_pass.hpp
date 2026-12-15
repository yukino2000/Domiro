// SPDX-License-Identifier: MIT
#pragma once

#include "local_shadow.hpp"
#include "vulkan_device.hpp"

#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace domiro::vk {

class LocalShadowPass {
public:
    static constexpr std::uint32_t set_index = 4;
    static constexpr std::uint32_t face_offset = 4;
    static constexpr std::uint32_t receiver_offset = 12;

    explicit LocalShadowPass(Device& d) : d(d) {}
    LocalShadowPass(const LocalShadowPass&) = delete;
    LocalShadowPass& operator=(const LocalShadowPass&) = delete;
    ~LocalShadowPass() {
        if (framebuffer) d.DestroyFramebuffer(d.device,framebuffer,nullptr);
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (sampler) d.DestroySampler(d.device,sampler,nullptr);
        if (pass) d.DestroyRenderPass(d.device,pass,nullptr);
        if (descriptor_layout) d.DestroyDescriptorSetLayout(d.device,descriptor_layout,nullptr);
    }

    void init() {
        if (!descriptor_layout) {
            constexpr VkDescriptorSetLayoutBinding bindings[]{
                {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
                {1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
            const VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                nullptr,0,2,bindings};
            check(d.CreateDescriptorSetLayout(d.device,&info,nullptr,&descriptor_layout),"create local shadow set layout");
        }
        if (!pass) {
            constexpr VkAttachmentDescription depth{0,scene_depth,VK_SAMPLE_COUNT_1_BIT,
                VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
            constexpr VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.pDepthStencilAttachment=&ref;
            constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            constexpr auto write=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            // The next use samples across atlas tiles, not just the current framebuffer coordinate.
            constexpr VkSubpassDependency dependencies[]{
                {VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,tests,VK_ACCESS_SHADER_READ_BIT,write,0},
                {0,VK_SUBPASS_EXTERNAL,tests,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,write,VK_ACCESS_SHADER_READ_BIT,0}};
            const VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                nullptr,0,1,&depth,1,&subpass,2,dependencies};
            check(d.CreateRenderPass(d.device,&info,nullptr,&pass),"create local shadow depth pass");
        }
    }

    VkDescriptorSetLayout layout() const { return descriptor_layout; }
    VkRenderPass render_pass() const { return pass; }

    // Only an active plan reaches this path. Extent and descriptor bindings stay
    // intact when the next active frame has the same tile grid.
    bool prepare(const local_shadow::Plan& plan) {
        const VkExtent2D size{std::uint32_t(plan.width()),std::uint32_t(plan.height())};
        const bool resized=resize(size);
        if (!set) allocate_set();
        if (resized || bound_atlas!=atlas.view) {
            const VkDescriptorImageInfo image{sampler,atlas.view,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
            const VkDescriptorBufferInfo ubo{settings.buffer,0,sizeof(local_shadow::Settings)};
            const VkWriteDescriptorSet writes[]{
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                    &image,nullptr,nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,1,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                    nullptr,&ubo,nullptr}};
            d.UpdateDescriptorSets(d.device,2,writes,0,nullptr);
            bound_atlas=atlas.view;
        }
        std::memcpy(settings.mapped,&plan.settings,sizeof(plan.settings));
        settings.flush();
        return resized;
    }

    Vec3* map_positions(std::size_t count) {
        if (positions.size<count*sizeof(Vec3))
            positions=d.buffer(count*sizeof(Vec3),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        return static_cast<Vec3*>(positions.mapped);
    }
    void flush_positions() const { positions.flush(); }
    void bind_positions(VkCommandBuffer cmd, std::uint32_t binding) const {
        constexpr VkDeviceSize offset=0;
        d.CmdBindVertexBuffers(cmd,binding,1,&positions.buffer,&offset);
    }
    void bind_set(VkCommandBuffer cmd, VkPipelineLayout layout) const {
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,set_index,1,&set,0,nullptr);
    }

    void begin(VkCommandBuffer cmd) const {
        VkClearValue clear{};
        clear.depthStencil={0,0};
        const VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,
            framebuffer,{{0,0},extent},1,&clear};
        d.CmdBeginRenderPass(cmd,&info,VK_SUBPASS_CONTENTS_INLINE);
    }
    void face(VkCommandBuffer cmd, VkPipelineLayout layout, const local_shadow::Plan& plan, std::size_t index) const {
        const auto x=std::int32_t(plan.tile_x(index)), y=std::int32_t(plan.tile_y(index));
        constexpr auto tile=local_shadow::tile_size;
        // Positive Y matches the atlas UV convention of the sampling shader.
        const VkViewport viewport{float(x),float(y),float(tile),float(tile),0,1};
        const VkRect2D rect{{x,y},{tile,tile}};
        d.CmdSetViewport(cmd,0,1,&viewport);
        d.CmdSetScissor(cmd,0,1,&rect);
        const std::int32_t push[]{plan.faces[index].slot,plan.faces[index].cube};
        d.CmdPushConstants(cmd,layout,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,
            face_offset,sizeof(push),push);
    }
    void end(VkCommandBuffer cmd) const { d.CmdEndRenderPass(cmd); }

private:
    Device& d;
    VkDescriptorSetLayout descriptor_layout=VK_NULL_HANDLE;
    VkRenderPass pass=VK_NULL_HANDLE;
    VkDescriptorPool pool=VK_NULL_HANDLE;
    VkSampler sampler=VK_NULL_HANDLE;
    VkDescriptorSet set=VK_NULL_HANDLE;
    VkImageView bound_atlas=VK_NULL_HANDLE;
    Image atlas;
    Buffer settings,positions;
    VkExtent2D extent{};
    VkFramebuffer framebuffer=VK_NULL_HANDLE;

    bool resize(VkExtent2D size) {
        if (framebuffer && extent.width==size.width && extent.height==size.height) return false;
        constexpr auto usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        VkImageFormatProperties properties{};
        check(d.GetPhysicalDeviceImageFormatProperties(d.physical,scene_depth,VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL,usage,0,&properties),"check sampled D32 local shadow atlas support");
        if (size.width>properties.maxExtent.width || size.height>properties.maxExtent.height ||
            size.width>d.properties.limits.maxFramebufferWidth || size.height>d.properties.limits.maxFramebufferHeight)
            throw std::invalid_argument("local shadow atlas exceeds Vulkan device limits");
        auto image=d.image(size,scene_depth,usage,VK_IMAGE_ASPECT_DEPTH_BIT);
        const VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,
            1,&image.view,size.width,size.height,1};
        VkFramebuffer fb=VK_NULL_HANDLE;
        check(d.CreateFramebuffer(d.device,&info,nullptr,&fb),"create local shadow framebuffer");
        if (framebuffer) d.DestroyFramebuffer(d.device,framebuffer,nullptr);
        framebuffer=fb;
        extent=size;
        atlas=std::move(image);
        return true;
    }

    void allocate_set() {
        if (!settings.buffer) settings=d.buffer(sizeof(local_shadow::Settings),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        if (!sampler) {
            VkSamplerCreateInfo info{};
            info.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
            info.minFilter=info.magFilter=VK_FILTER_NEAREST;
            info.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
            info.addressModeU=info.addressModeV=info.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            check(d.CreateSampler(d.device,&info,nullptr,&sampler),"create raw local shadow sampler");
        }
        if (!pool) {
            constexpr VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1},
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1}};
            const VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,2,sizes};
            check(d.CreateDescriptorPool(d.device,&info,nullptr,&pool),"create local shadow descriptor pool");
        }
        const VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&descriptor_layout};
        check(d.AllocateDescriptorSets(d.device,&info,&set),"allocate local shadow descriptor set");
    }
};

} // namespace domiro::vk
