// SPDX-License-Identifier: MIT
#pragma once
#include "camera.hpp"
#include "vulkan_device.hpp"
#include "shaders/effects_fullscreen_vert.inc"
#include "shaders/skin_horizontal_frag.inc"
#include "shaders/skin_vertical_frag.inc"
#include <array>
#include <stdexcept>
#include <utility>

namespace domiro::vk {
class SkinDiffusion {
public:
    explicit SkinDiffusion(Device& device) : d(device) {
        try { setup(); } catch (...) { destroy(); throw; }
    }
    ~SkinDiffusion() { destroy(); }
    SkinDiffusion(const SkinDiffusion&)=delete;
    SkinDiffusion& operator=(const SkinDiffusion&)=delete;

    void reset() noexcept {
        for (auto& fb:targets) if (fb) d.DestroyFramebuffer(d.device,std::exchange(fb,VK_NULL_HANDLE),nullptr);
        if (sampled_depth) d.DestroyImageView(d.device,std::exchange(sampled_depth,VK_NULL_HANDLE),nullptr);
        intermediate={};
    }
    void prepare(VkExtent2D size,VkImageView scene,VkImageView signal,VkImage depth,VkFormat depth_format) {
        if (targets[1]) return;
        if (std::uint64_t(size.width)*size.height*16u>256u*1024u*1024u)
            throw std::invalid_argument("Vulkan skin diffusion attachments exceed 256 MiB");
        try {
            extent=size;
            intermediate=d.image(size,scene_color,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT,VK_SAMPLE_COUNT_1_BIT);
            const VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,depth,
                VK_IMAGE_VIEW_TYPE_2D,depth_format,{}, {VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1}};
            check(d.CreateImageView(d.device,&vi,nullptr,&sampled_depth),"create skin depth view");
            const VkImageView outputs[]{intermediate.view,scene};
            for(unsigned i=0;i<2;++i) {
                const VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,passes[i],
                    1,&outputs[i],size.width,size.height,1};
                check(d.CreateFramebuffer(d.device,&fi,nullptr,&targets[i]),"create skin diffusion framebuffer");
                const VkDescriptorImageInfo values[]{{sampler,i?intermediate.view:signal,sampled},
                    {sampler,sampled_depth,depth_read},{sampler,signal,sampled}};
                VkWriteDescriptorSet write[3]{};
                for(unsigned j=0;j<3;++j) write[j]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[i],j,0,
                    1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&values[j],nullptr,nullptr};
                d.UpdateDescriptorSets(d.device,3,write,0,nullptr);
            }
        } catch (...) { reset(); throw; }
    }
    void record(VkCommandBuffer cmd,VkImage depth,VkImageAspectFlags aspects,const CameraView& view,bool fog) const {
        constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto fragment=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr auto input_read=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
        constexpr auto depth_access=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        const auto transition=[&](VkImageLayout from,VkImageLayout to,VkPipelineStageFlags src,VkPipelineStageFlags dst,
                                  VkAccessFlags before,VkAccessFlags after) {
            const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,before,after,from,to,
                VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,depth,{aspects,0,1,0,1}};
            d.CmdPipelineBarrier(cmd,src,dst,0,0,nullptr,0,nullptr,1,&barrier);
        };
        transition(depth_attachment,depth_read,tests,fragment|tests,depth_access,input_read|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
        const auto rows=view.projection_rows();
        const float camera[]{float(view.near_distance()),float(view.far_distance()),float(1.0/(2.0*rows[7])),view.perspective()?1.f:0.f};
        for(unsigned i=0;i<2;++i) {
            const VkRenderPassBeginInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,passes[i],targets[i],{{0,0},extent},0,nullptr};
            const VkViewport viewport{0,0,float(extent.width),float(extent.height),0,1};
            d.CmdBeginRenderPass(cmd,&ri,VK_SUBPASS_CONTENTS_INLINE);
            d.CmdSetViewport(cmd,0,1,&viewport);
            d.CmdSetScissor(cmd,0,1,&ri.renderArea);
            d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[i]);
            d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&sets[i],0,nullptr);
            d.CmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(camera),camera);
            d.CmdDraw(cmd,3,1,0,0);
            d.CmdEndRenderPass(cmd);
        }
        if (!fog) transition(depth_read,depth_attachment,fragment,tests,input_read,depth_access);
    }
private:
    struct Module {
        Device& gpu;
        const VkShaderModule handle;
        Module(Device& d,const std::uint32_t* words,std::size_t bytes) : gpu(d),handle(d.shader(words,bytes)) {}
        ~Module() { gpu.DestroyShaderModule(gpu.device,handle,nullptr); }
        Module(const Module&)=delete;
        Module& operator=(const Module&)=delete;
    };
    static constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    static constexpr auto depth_read=VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    static constexpr auto depth_attachment=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    Device& d;
    Image intermediate;
    VkExtent2D extent{};
    VkImageView sampled_depth{};
    VkSampler sampler{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    VkPipelineLayout layout{};
    std::array<VkDescriptorSet,2> sets{};
    std::array<VkRenderPass,2> passes{};
    std::array<VkFramebuffer,2> targets{};
    std::array<VkPipeline,2> pipelines{};

    void setup() {
        VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sc.addressModeU=sc.addressModeV=sc.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(d.CreateSampler(d.device,&sc,nullptr,&sampler),"create skin sampler");
        VkDescriptorSetLayoutBinding bindings[3]{};
        for(unsigned i=0;i<3;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
        const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
        check(d.CreateDescriptorSetLayout(d.device,&si,nullptr,&set_layout),"create skin descriptors");
        const VkDescriptorPoolSize count{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,6};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,2,1,&count};
        check(d.CreateDescriptorPool(d.device,&pi,nullptr,&pool),"create skin descriptor pool");
        const VkDescriptorSetLayout layouts[]{set_layout,set_layout};
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,2,layouts};
        check(d.AllocateDescriptorSets(d.device,&ai,sets.data()),"allocate skin descriptors");
        const VkPushConstantRange constants{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};
        const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&set_layout,1,&constants};
        check(d.CreatePipelineLayout(d.device,&li,nullptr,&layout),"create skin pipeline layout");
        using namespace vulkan_scene::spirv;
        const Module vs(d,effects_fullscreen_vert,sizeof(effects_fullscreen_vert));
        for(unsigned i=0;i<2;++i) {
            const VkAttachmentDescription attachment{0,scene_color,VK_SAMPLE_COUNT_1_BIT,
                i?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_STORE,
                VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,i?sampled:VK_IMAGE_LAYOUT_UNDEFINED,sampled};
            const VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            const VkSubpassDescription sub{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,1,&color,nullptr,nullptr,0,nullptr};
            constexpr auto output=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            constexpr auto read=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT;
            constexpr auto write=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            constexpr auto sample=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
            const VkSubpassDependency dependencies[]{
                {VK_SUBPASS_EXTERNAL,0,output|read,output|read,write|sample,write|sample|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,0},
                {0,VK_SUBPASS_EXTERNAL,output,read|output,write,sample|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|write,0}};
            const VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,1,&attachment,1,&sub,2,dependencies};
            check(d.CreateRenderPass(d.device,&ri,nullptr,&passes[i]),"create skin diffusion render pass");
            const Module fs(d,i?skin_vertical_frag:skin_horizontal_frag,i?sizeof(skin_vertical_frag):sizeof(skin_horizontal_frag));
            make_pipeline(i,vs,fs);
        }
    }
    void make_pipeline(unsigned i,const Module& vs,const Module& fs) {
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vs.handle,"main",nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,fs.handle,"main",nullptr}};
        constexpr VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        constexpr VkPipelineInputAssemblyStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            nullptr,0,VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,VK_FALSE};
        constexpr VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth=1.f;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        const VkPipelineColorBlendAttachmentState blend{i?VK_TRUE:VK_FALSE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE,VK_BLEND_OP_ADD,
            VK_BLEND_FACTOR_ZERO,VK_BLEND_FACTOR_ONE,VK_BLEND_OP_ADD,i?0x7u:0xfu};
        VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        color.attachmentCount=1; color.pAttachments=&blend;
        constexpr VkDynamicState flags[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,flags};
        const VkGraphicsPipelineCreateInfo pipe{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,&vertices,&input,
            nullptr,&viewport,&raster,&samples,nullptr,&color,&dynamic,layout,passes[i],0,VK_NULL_HANDLE,-1};
        check(d.CreateGraphicsPipelines(d.device,VK_NULL_HANDLE,1,&pipe,nullptr,&pipelines[i]),"create skin diffusion pipeline");
    }
    void destroy() noexcept {
        reset();
        for (auto p:pipelines) if (p) d.DestroyPipeline(d.device,p,nullptr);
        for (auto p:passes) if (p) d.DestroyRenderPass(d.device,p,nullptr);
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (layout) d.DestroyPipelineLayout(d.device,layout,nullptr);
        if (set_layout) d.DestroyDescriptorSetLayout(d.device,set_layout,nullptr);
        if (sampler) d.DestroySampler(d.device,sampler,nullptr);
    }
};
} // namespace domiro::vk
