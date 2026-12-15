// SPDX-License-Identifier: MIT
#pragma once
#include "vulkan_device.hpp"
#include "shaders/effects_fullscreen_vert.inc"
#include "shaders/normal_roughness_resolve_frag.inc"
#include <stdexcept>
#include <utility>

namespace domiro::vk {
// Optional opaque MRT attached to the actual scene color/depth pair. Its
// framebuffer and images are absent whenever the active view has no reader.
class NormalRoughnessSnapshot {
public:
    static constexpr auto format=VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;

    NormalRoughnessSnapshot(Device& device,VkSampleCountFlagBits count,bool load_sky,bool fog_mask=false)
        : d(device),samples(count),fog_mask_(fog_mask) {
        require_support();
        try {
            opaque_pass=create_pass(load_sky,false);
            if (multisampled()) setup_resolve();
        } catch (...) { destroy(); throw; }
    }
    ~NormalRoughnessSnapshot() { destroy(); }
    NormalRoughnessSnapshot(const NormalRoughnessSnapshot&)=delete;
    NormalRoughnessSnapshot& operator=(const NormalRoughnessSnapshot&)=delete;

    VkRenderPass pass() const { return opaque_pass; }
    VkImageView view() const { return multisampled()?resolved.view:surface.view; }
    void reset_target() noexcept {
        if (opaque_fb) d.DestroyFramebuffer(d.device,std::exchange(opaque_fb,VK_NULL_HANDLE),nullptr);
        if (resolve_fb) d.DestroyFramebuffer(d.device,std::exchange(resolve_fb,VK_NULL_HANDLE),nullptr);
        surface={}; resolved={}; extent={};
    }
    void prepare(VkExtent2D size,VkImageView color,VkImageView depth) {
        if (opaque_fb) return;
        try {
            surface=d.image(size,format,usage,VK_IMAGE_ASPECT_COLOR_BIT,samples);
            const VkImageView attachments[]{color,depth,surface.view};
            opaque_fb=framebuffer(opaque_pass,size,attachments,3);
            if (multisampled()) {
                resolved=d.image(size,format,usage,VK_IMAGE_ASPECT_COLOR_BIT);
                resolve_fb=framebuffer(resolve_pass,size,&resolved.view,1);
                const VkDescriptorImageInfo images[]{{sampler,depth,depth_read},{sampler,surface.view,sampled}};
                const VkWriteDescriptorSet writes[]{
                    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&images[0],nullptr,nullptr},
                    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,1,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&images[1],nullptr,nullptr}};
                d.UpdateDescriptorSets(d.device,2,writes,0,nullptr);
            }
            extent=size;
        } catch (...) { reset_target(); throw; }
    }
    void begin_opaque(VkCommandBuffer cmd) const {
        VkClearValue clear[3]{};
        clear[1].depthStencil={0,0};
        begin(cmd,opaque_pass,opaque_fb,3,clear);
    }
    // 1x can sample the now-detached opaque attachment directly. At MSAA
    // resolve the actual winning depth sample and its complete encoded tuple.
    void record_resolve(VkCommandBuffer cmd,VkImage depth) const {
        if (!multisampled()) return;
        constexpr auto attachment=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto fragment=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr auto write=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        constexpr auto read=VK_ACCESS_SHADER_READ_BIT;
        const auto transition=[&](VkImageLayout from,VkImageLayout to,VkPipelineStageFlags src,VkPipelineStageFlags dst,
                                  VkAccessFlags src_access,VkAccessFlags dst_access) {
            const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,src_access,dst_access,
                from,to,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,depth,{VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1}};
            d.CmdPipelineBarrier(cmd,src,dst,0,0,nullptr,0,nullptr,1,&barrier);
        };
        transition(attachment,depth_read,tests,fragment,write,read);
        begin(cmd,resolve_pass,resolve_fb,0,nullptr);
        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,nullptr);
        d.CmdDraw(cmd,3,1,0,0);
        d.CmdEndRenderPass(cmd);
        transition(depth_read,attachment,fragment,tests,read,VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|write);
    }

private:
    static constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    static constexpr auto depth_attachment=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    static constexpr auto depth_read=VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    Device& d;
    const VkSampleCountFlagBits samples;
    const bool fog_mask_;
    VkExtent2D extent{};
    Image surface,resolved;
    VkRenderPass opaque_pass{},resolve_pass{};
    VkFramebuffer opaque_fb{},resolve_fb{};
    VkSampler sampler{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};

    bool multisampled() const { return samples!=VK_SAMPLE_COUNT_1_BIT; }
    void require_support() const {
        const auto supports=[&](VkFormat f,VkImageUsageFlags u,VkSampleCountFlagBits count) {
            VkImageFormatProperties props{};
            const auto r=d.GetPhysicalDeviceImageFormatProperties(d.physical,f,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,u,0,&props);
            if (r==VK_ERROR_FORMAT_NOT_SUPPORTED) return false;
            check(r,"query Vulkan normal/roughness attachment format");
            return bool(props.sampleCounts & count);
        };
        if (d.properties.limits.maxColorAttachments<3 || !supports(format,usage,samples) ||
            (multisampled() && (!supports(format,usage,VK_SAMPLE_COUNT_1_BIT) ||
                !supports(scene_depth,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,samples))))
            throw std::runtime_error("Vulkan normal/roughness requires RGBA16F attachments and sampled D32F at the selected MSAA count");
    }
    void destroy() noexcept {
        reset_target();
        if (pipeline) d.DestroyPipeline(d.device,pipeline,nullptr);
        if (layout) d.DestroyPipelineLayout(d.device,layout,nullptr);
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (set_layout) d.DestroyDescriptorSetLayout(d.device,set_layout,nullptr);
        if (sampler) d.DestroySampler(d.device,sampler,nullptr);
        if (resolve_pass) d.DestroyRenderPass(d.device,resolve_pass,nullptr);
        if (opaque_pass) d.DestroyRenderPass(d.device,opaque_pass,nullptr);
    }
    VkFramebuffer framebuffer(VkRenderPass pass,VkExtent2D e,const VkImageView* views,unsigned count) const {
        const VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,count,views,e.width,e.height,1};
        VkFramebuffer result{};
        check(d.CreateFramebuffer(d.device,&info,nullptr,&result),"create Vulkan normal/roughness framebuffer");
        return result;
    }
    void begin(VkCommandBuffer cmd,VkRenderPass pass,VkFramebuffer fb,unsigned count,const VkClearValue* clear) const {
        const VkRect2D area{{0,0},extent};
        const VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,fb,area,count,clear};
        const VkViewport viewport{0,0,float(extent.width),float(extent.height),0,1};
        d.CmdBeginRenderPass(cmd,&info,VK_SUBPASS_CONTENTS_INLINE);
        d.CmdSetViewport(cmd,0,1,&viewport);
        d.CmdSetScissor(cmd,0,1,&area);
    }
    VkRenderPass create_pass(bool load_sky,bool resolve) const {
        constexpr auto clear=VK_ATTACHMENT_LOAD_OP_CLEAR, discard=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        constexpr auto store=VK_ATTACHMENT_STORE_OP_STORE, discard_store=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        constexpr auto undefined=VK_IMAGE_LAYOUT_UNDEFINED, color=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        const VkAttachmentDescription attachments[]{
            {0,resolve?format:scene_color,resolve?VK_SAMPLE_COUNT_1_BIT:samples,
                resolve?discard:load_sky?VK_ATTACHMENT_LOAD_OP_LOAD:clear,store,discard,discard_store,load_sky?sampled:undefined,sampled},
            {0,fog_mask_?VK_FORMAT_D32_SFLOAT_S8_UINT:scene_depth,samples,clear,store,
                fog_mask_?clear:discard,fog_mask_?store:discard_store,undefined,depth_attachment},
            {0,format,samples,clear,store,discard,discard_store,undefined,sampled}};
        const VkAttachmentReference colors[]{{0,color},{VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_UNDEFINED},{2,color}};
        const VkAttachmentReference depth{1,depth_attachment};
        const VkSubpassDescription sub{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,resolve?1u:3u,colors,nullptr,resolve?nullptr:&depth,0,nullptr};
        constexpr auto color_stage=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto fragment=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr auto color_write=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        const VkSubpassDependency deps[]{
            {VK_SUBPASS_EXTERNAL,0,color_stage|fragment|tests,color_stage|tests,
                color_write|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                color_write|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,0},
            {0,VK_SUBPASS_EXTERNAL,color_stage|tests,color_stage|tests|fragment|VK_PIPELINE_STAGE_TRANSFER_BIT,
                color_write|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                color_write|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|
                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT,0}};
        const VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,resolve?1u:3u,attachments,1,&sub,2,deps};
        VkRenderPass result{};
        check(d.CreateRenderPass(d.device,&info,nullptr,&result),"create Vulkan normal/roughness pass");
        return result;
    }
    void setup_resolve() {
        resolve_pass=create_pass(false,true);
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter=si.minFilter=VK_FILTER_NEAREST;
        si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(d.CreateSampler(d.device,&si,nullptr,&sampler),"create Vulkan normal/roughness resolve sampler");
        const VkDescriptorSetLayoutBinding bindings[]{
            {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
        const VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,2,bindings};
        check(d.CreateDescriptorSetLayout(d.device,&sl,nullptr,&set_layout),"create Vulkan normal/roughness resolve descriptor layout");
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2};
        const VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
        check(d.CreateDescriptorPool(d.device,&dp,nullptr,&pool),"create Vulkan normal/roughness resolve descriptor pool");
        const VkDescriptorSetAllocateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&set_layout};
        check(d.AllocateDescriptorSets(d.device,&ds,&set),"allocate Vulkan normal/roughness resolve descriptor");
        const VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&set_layout,0,nullptr};
        check(d.CreatePipelineLayout(d.device,&pl,nullptr,&layout),"create Vulkan normal/roughness resolve layout");

        using namespace vulkan_scene::spirv;
        struct Module {
            Device& d; VkShaderModule shader;
            ~Module() { d.DestroyShaderModule(d.device,shader,nullptr); }
        } vs{d,d.shader(effects_fullscreen_vert,sizeof(effects_fullscreen_vert))},
          fs{d,d.shader(normal_roughness_resolve_frag,sizeof(normal_roughness_resolve_frag))};
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vs.shader,"main",nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,fs.shader,"main",nullptr}};
        const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,nullptr,0,VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,VK_FALSE};
        const VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState output{};
        output.colorWriteMask=0xf;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=1;
        blend.pAttachments=&output;
        constexpr VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,states};
        const VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,&vi,&ia,nullptr,
            &vp,&raster,&ms,nullptr,&blend,&dyn,layout,resolve_pass,0,VK_NULL_HANDLE,-1};
        check(d.CreateGraphicsPipelines(d.device,VK_NULL_HANDLE,1,&pi,nullptr,&pipeline),"create Vulkan normal/roughness resolve pipeline");
    }
};
} // namespace domiro::vk
