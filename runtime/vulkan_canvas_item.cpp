// SPDX-License-Identifier: MIT
#include "canvas_item_gpu.hpp"
#include "vulkan_canvas_pass.hpp"
#include "shaders/effects_fullscreen_vert.inc"
#include "shaders/canvas_composite_frag.inc"
#include "vulkan_screen_snapshot.hpp"
#include <algorithm>
#include <cstring>
#include <thread>
#include <unordered_map>

namespace domiro {
namespace {
using vk::check;
constexpr VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
using canvas_gpu::Uniforms;
using canvas_gpu::max_items;
using canvas_gpu::max_screen_samplers;
// A separate descriptor per draw, including post, backdrop conversion and resolve.
constexpr unsigned draw_slots=max_items+1;
constexpr unsigned descriptor_count=draw_slots+2;
enum class Composite : std::int32_t { Premultiply, Restore, Over };
constexpr auto color_layout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto copy_src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr auto copy_dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr VkPipelineStageFlags sample_stages=VK_PIPELINE_STAGE_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
VkImageSubresourceRange color_range() { return {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}; }
VkBufferImageCopy copy_region(VkExtent2D ex) {
    return {0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0,0,0},{ex.width,ex.height,1}};
}
}

struct VulkanCanvas : canvas_gpu::Backend {
    std::unique_ptr<vk::Device> owned;
    vk::Device& gpu;
    vk::ScreenSnapshot snapshot{gpu};
    vk::ScreenSnapshot original{gpu};
    const RenderReadbackObserver observer;
    const std::thread::id thread = std::this_thread::get_id();
    VkRenderPass pass{}, load_pass{};
    VkFramebuffer fb{}, resolved_fb{};
    VkPipeline composite_pipe{};
    VkCommandPool commands{};
    VkCommandBuffer cmd{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool descriptors{};
    std::array<VkDescriptorSet,descriptor_count> sets{};
    VkPipelineLayout layout{};
    VkSampler sampler{};
    std::array<VkSampler,8> screen_samplers{};
    vk::Image output, resolved;
    vk::Buffer pixels, uniform_buffer, quad, backdrop;
    PFN_vkCmdBindIndexBuffer bind_indices{};
    PFN_vkCmdDrawIndexed draw_indexed{};
    VkExtent2D target{};
    std::size_t stride{};
    struct Pipeline { std::shared_ptr<const CanvasProgram> program; VkPipeline handle; };
    struct Texture {
        std::shared_ptr<const Frame> frame;
        vk::Image image;
        vk::Buffer upload;
        VkExtent2D extent{};
    };
    struct DynamicTexture {
        std::shared_ptr<const CanvasRgbaFrame> frame, pending;
        vk::Image image;
        vk::Buffer upload;
        VkExtent2D extent{};
    };
    std::unordered_map<const CanvasProgram*,Pipeline> pipelines;
    std::unordered_map<const Frame*,Texture> textures;
    std::unordered_map<std::string,DynamicTexture> dynamic_textures;
    Texture white, flat_normal;
    bool poisoned = false;

    explicit VulkanCanvas(const RenderOptions& options)
        : owned(std::make_unique<vk::Device>(options)),gpu(*owned),observer(options.readback_observer) {
        try { init(); } catch (...) { destroy(); throw; }
    }
    explicit VulkanCanvas(vk::Device& device) : gpu(device),observer{} {
        try { init(); } catch (...) { destroy(); throw; }
    }
    ~VulkanCanvas() override { destroy(); }
    void destroy() noexcept {
        if (poisoned) gpu.DeviceWaitIdle(gpu.device);
        if (composite_pipe) gpu.DestroyPipeline(gpu.device,composite_pipe,nullptr);
        for (auto& pair : pipelines) gpu.DestroyPipeline(gpu.device,pair.second.handle,nullptr);
        if (sampler) gpu.DestroySampler(gpu.device,sampler,nullptr);
        for (const auto handle:screen_samplers) if (handle) gpu.DestroySampler(gpu.device,handle,nullptr);
        if (layout) gpu.DestroyPipelineLayout(gpu.device,layout,nullptr);
        if (descriptors) gpu.DestroyDescriptorPool(gpu.device,descriptors,nullptr);
        if (set_layout) gpu.DestroyDescriptorSetLayout(gpu.device,set_layout,nullptr);
        if (commands) gpu.DestroyCommandPool(gpu.device,commands,nullptr);
        if (fb) gpu.DestroyFramebuffer(gpu.device,fb,nullptr);
        if (resolved_fb) gpu.DestroyFramebuffer(gpu.device,resolved_fb,nullptr);
        if (load_pass) gpu.DestroyRenderPass(gpu.device,load_pass,nullptr);
        if (pass) gpu.DestroyRenderPass(gpu.device,pass,nullptr);
    }
    VkRenderPass make_pass(bool load) {
        const VkAttachmentDescription at{0,format,VK_SAMPLE_COUNT_1_BIT,
            load?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE,VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,
            load?color_layout:VK_IMAGE_LAYOUT_UNDEFINED,copy_src};
        const VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkSubpassDescription sp{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,1,&color,nullptr,nullptr,0,nullptr};
        const VkSubpassDependency dep{0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,0};
        const VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,1,&at,1,&sp,1,&dep};
        VkRenderPass result{};
        check(gpu.CreateRenderPass(gpu.device,&rp,nullptr,&result),"create canvas pass");
        return result;
    }
    void init() {
        pass=make_pass(false);
        if (owned) {
            const VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,
                VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,gpu.queue_family};
            check(gpu.CreateCommandPool(gpu.device,&pool,nullptr,&commands),"create canvas command pool");
            const VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,commands,
                VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
            check(gpu.AllocateCommandBuffers(gpu.device,&alloc,&cmd),"allocate canvas command buffer");
        }
        constexpr auto stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        const VkDescriptorSetLayoutBinding bindings[]{{0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,stages,nullptr},
            {1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,stages,nullptr},
            {2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,max_canvas_lights,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {3,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,max_screen_samplers,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {4,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {5,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
        const VkDescriptorSetLayoutCreateInfo desc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,6,bindings};
        check(gpu.CreateDescriptorSetLayout(gpu.device,&desc,nullptr,&set_layout),"create canvas descriptor layout");
        const VkDescriptorPoolSize counts[]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,descriptor_count*(3+max_canvas_lights+max_screen_samplers)},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,descriptor_count}};
        const VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,descriptor_count,2,counts};
        check(gpu.CreateDescriptorPool(gpu.device,&dp,nullptr,&descriptors),"create canvas descriptor pool");
        std::array<VkDescriptorSetLayout,descriptor_count> layouts;
        layouts.fill(set_layout);
        const VkDescriptorSetAllocateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,descriptors,descriptor_count,layouts.data()};
        check(gpu.AllocateDescriptorSets(gpu.device,&ds,sets.data()),"allocate canvas descriptor sets");
        const VkPushConstantRange op{VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(Composite)};
        const VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&set_layout,1,&op};
        check(gpu.CreatePipelineLayout(gpu.device,&pl,nullptr,&layout),"create canvas pipeline layout");
        VkSamplerCreateInfo sc{};
        sc.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sc.magFilter=sc.minFilter=VK_FILTER_LINEAR;
        sc.addressModeU=sc.addressModeV=sc.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sc.maxAnisotropy=1;
        check(gpu.CreateSampler(gpu.device,&sc,nullptr,&sampler),"create canvas sampler");
        const auto alignment = std::max<VkDeviceSize>(1,gpu.properties.limits.minUniformBufferOffsetAlignment);
        stride = ((sizeof(Uniforms)+alignment-1)/alignment)*alignment;
        uniform_buffer = gpu.buffer(stride*draw_slots,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        bind_indices=reinterpret_cast<PFN_vkCmdBindIndexBuffer>(gpu.GetDeviceProcAddr(gpu.device,"vkCmdBindIndexBuffer"));
        draw_indexed=reinterpret_cast<PFN_vkCmdDrawIndexed>(gpu.GetDeviceProcAddr(gpu.device,"vkCmdDrawIndexed"));
        if (!bind_indices||!draw_indexed) throw std::runtime_error("Vulkan indexed canvas draw unavailable");
        quad=gpu.buffer(sizeof(canvas_gpu::quad_indices),VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        std::memcpy(quad.mapped,canvas_gpu::quad_indices,sizeof(canvas_gpu::quad_indices));
        quad.flush();
        const Pixel white_pixel{255,255,255,255};
        white = upload_texture(1,1,&white_pixel);
        const Pixel normal_pixel{255,128,128,255};
        flat_normal=upload_texture(1,1,&normal_pixel);
    }
    void begin() {
        if (poisoned) throw std::runtime_error("canvas Vulkan renderer lost submission");
        check(gpu.ResetCommandBuffer(cmd,0),"reset canvas commands");
        const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
        check(gpu.BeginCommandBuffer(cmd,&bi),"begin canvas commands");
    }
    void submit() {
        check(gpu.EndCommandBuffer(cmd),"end canvas commands");
        const VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cmd,0,nullptr};
        poisoned=true;
        check(gpu.QueueSubmit(gpu.queue,1,&si,VK_NULL_HANDLE),"submit canvas draw");
        check(gpu.QueueWaitIdle(gpu.queue),"complete canvas draw");
        poisoned=false;
    }
    void record_texture_upload(const vk::Image& tex,const vk::Buffer& upload,VkExtent2D ex,bool initialized) {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,
            initialized?VkAccessFlags(VK_ACCESS_SHADER_READ_BIT):0u,VK_ACCESS_TRANSFER_WRITE_BIT,
            initialized?sampled:VK_IMAGE_LAYOUT_UNDEFINED,copy_dst,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,
            tex.image,color_range()};
        gpu.CmdPipelineBarrier(cmd,initialized?sample_stages:VkPipelineStageFlags(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT),
            VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
        const auto copy=copy_region(ex);
        gpu.CmdCopyBufferToImage(cmd,upload.buffer,tex.image,copy_dst,1,&copy);
        barrier.oldLayout=copy_dst; barrier.newLayout=sampled;
        barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        gpu.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,sample_stages,0,0,nullptr,0,nullptr,1,&barrier);
    }
    Texture upload_texture(int w,int h,const Pixel* source) {
        const VkExtent2D ex{unsigned(w),unsigned(h)};
        const auto bytes=VkDeviceSize(w)*h*sizeof(Pixel);
        auto upload=gpu.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        std::memcpy(upload.mapped,source,static_cast<std::size_t>(bytes)); upload.flush();
        auto tex=gpu.image(ex,format,VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,VK_IMAGE_ASPECT_COLOR_BIT);
        return {{},std::move(tex),std::move(upload),ex};
    }
    VkImageView texture(const std::shared_ptr<const Frame>& frame) {
        if (!frame) return white.image.view;
        const auto it=textures.find(frame.get());
        if (it!=textures.end()) return it->second.image.view;
        canvas_gpu::validate_texture(*frame);
        auto entry=upload_texture(frame->width,frame->height,frame->pixels.data());
        entry.frame=frame;
        return textures.emplace(frame.get(),std::move(entry)).first->second.image.view;
    }
    VkImageView dynamic_texture(const CanvasItemDraw& item) {
        const auto& frame=item.frame;
        auto& cached=dynamic_textures.try_emplace(item.frame_slot).first->second;
        if (cached.frame==frame) return cached.image.view;
        canvas_gpu::validate_texture(*frame);
        const VkExtent2D extent{frame->width,frame->height};
        if (cached.extent.width!=extent.width||cached.extent.height!=extent.height) {
            auto image=gpu.image(extent,VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,VK_IMAGE_ASPECT_COLOR_BIT);
            auto upload=gpu.buffer(frame->rgba8.size(),VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            cached.frame.reset();
            cached.image=std::move(image);
            cached.upload=std::move(upload);
            cached.extent=extent;
        }
        std::memcpy(cached.upload.mapped,frame->rgba8.data(),frame->rgba8.size());
        cached.upload.flush();
        cached.pending=frame;
        return cached.image.view;
    }
    // A canceled recording leaves static uploads staged. Only the successful
    // submission publishes dynamic versions and releases the staging buffers.
    void record_uploads() {
        const auto upload=[&](const Texture& t) {
            if (t.upload.buffer) record_texture_upload(t.image,t.upload,t.extent,false);
        };
        upload(white);
        upload(flat_normal);
        for (const auto& pair:textures) upload(pair.second);
        for (const auto& pair:dynamic_textures) {
            const auto& t=pair.second;
            if (t.pending) record_texture_upload(t.image,t.upload,t.extent,bool(t.frame));
        }
    }
    void commit() noexcept {
        white.upload={};
        flat_normal.upload={};
        for (auto& pair:textures) if (pair.second.upload.buffer) pair.second.upload={};
        for (auto& pair:dynamic_textures) {
            auto& t=pair.second;
            if (t.pending) t.frame=std::move(t.pending);
        }
    }
    VkPipeline pipe(const std::shared_ptr<const CanvasProgram>& program) {
        if (!program || !program->code) throw std::invalid_argument("missing canvas shader stages");
        if (const auto it=pipelines.find(program.get());it!=pipelines.end()) return it->second.handle;
        const auto* vertex=program->code->find_stage(ShaderBackend::Vk,"vertex");
        const auto* fragment=program->code->find_stage(ShaderBackend::Vk,"fragment");
        if (!vertex || !fragment || vertex->spirv.empty() || fragment->spirv.empty())
            throw std::invalid_argument("missing canvas shader stages");
        auto found=pipelines.emplace(program.get(),Pipeline{program,{}}).first;
        try {
            return found->second.handle=make_pipeline(vertex->spirv.data(),vertex->spirv.size()*4,
                fragment->spirv.data(),fragment->spirv.size()*4,program->indexed_quad,program->blend);
        } catch (...) {
            pipelines.erase(found);
            throw;
        }
    }
    VkPipeline make_pipeline(const std::uint32_t* vertex,std::size_t vertex_bytes,
                             const std::uint32_t* fragment,std::size_t fragment_bytes,bool triangles,CanvasBlend mode) {
        struct Module {
            vk::Device& g; VkShaderModule v;
            ~Module() { g.DestroyShaderModule(g.device,v,nullptr); }
        } vs{gpu,gpu.shader(vertex,vertex_bytes)},fs{gpu,gpu.shader(fragment,fragment_bytes)};
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vs.v,"main",nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,fs.v,"main",nullptr}};
        const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,nullptr,0,
            triangles?VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,VK_FALSE};
        const VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blend{VK_TRUE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,
            VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,0xf};
        switch(mode) {
        case CanvasBlend::Add: case CanvasBlend::Sub:
            blend.srcColorBlendFactor=VK_BLEND_FACTOR_SRC_ALPHA;
            blend.dstColorBlendFactor=VK_BLEND_FACTOR_ONE;
            blend.srcAlphaBlendFactor=VK_BLEND_FACTOR_SRC_ALPHA;
            blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
            if(mode==CanvasBlend::Sub) blend.colorBlendOp=blend.alphaBlendOp=VK_BLEND_OP_REVERSE_SUBTRACT;
            break;
        case CanvasBlend::Mul:
            blend.srcColorBlendFactor=VK_BLEND_FACTOR_DST_COLOR;
            blend.srcAlphaBlendFactor=VK_BLEND_FACTOR_DST_ALPHA;
            blend.dstColorBlendFactor=blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_ZERO;
            break;
        case CanvasBlend::Disabled: blend.blendEnable=VK_FALSE; break;
        case CanvasBlend::Mix: case CanvasBlend::Premul: break;
        }
        VkPipelineColorBlendStateCreateInfo bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        bs.attachmentCount=1; bs.pAttachments=&blend;
        constexpr VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,states};
        const VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,
            &vi,&ia,nullptr,&vp,&rs,&ms,nullptr,&bs,&dy,layout,pass,0,VK_NULL_HANDLE,-1};
        VkPipeline handle{};
        const auto result=gpu.CreateGraphicsPipelines(gpu.device,VK_NULL_HANDLE,1,&ci,nullptr,&handle);
        if (result!=VK_SUCCESS) {
            if (handle) gpu.DestroyPipeline(gpu.device,handle,nullptr);
            check(result,"create canvas pipeline");
        }
        return handle;
    }
    void create_target(VkExtent2D ex,vk::Image& texture,VkFramebuffer& framebuffer) {
        auto image=gpu.image(ex,format,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|
            VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,VK_IMAGE_ASPECT_COLOR_BIT);
        const VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,1,&image.view,ex.width,ex.height,1};
        VkFramebuffer next{};
        check(gpu.CreateFramebuffer(gpu.device,&ci,nullptr,&next),"create canvas target");
        if (framebuffer) gpu.DestroyFramebuffer(gpu.device,framebuffer,nullptr);
        framebuffer=next;
        texture=std::move(image);
    }
    void resize(VkExtent2D ex) {
        if (fb && target.width==ex.width && target.height==ex.height) return;
        vk::Buffer buffer;
        if (owned) buffer=gpu.buffer(VkDeviceSize(ex.width)*ex.height*sizeof(Pixel),VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        create_target(ex,output,fb);
        if (resolved_fb) gpu.DestroyFramebuffer(gpu.device,resolved_fb,nullptr);
        resolved_fb={};
        resolved={};
        pixels=std::move(buffer);
        target=ex;
    }
    VkSampler screen_sampler(const SpatialSampler& policy) {
        const auto filter=static_cast<unsigned>(policy.filter);
        auto& handle=screen_samplers.at(filter*2+unsigned(policy.repeat));
        if (!handle) {
            const bool nearest=policy.filter==SpatialSamplerFilter::Nearest || policy.filter==SpatialSamplerFilter::NearestMipmap;
            const bool mips=policy.filter==SpatialSamplerFilter::NearestMipmap || policy.filter==SpatialSamplerFilter::LinearMipmap;
            VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            sc.magFilter=sc.minFilter=nearest?VK_FILTER_NEAREST:VK_FILTER_LINEAR;
            sc.mipmapMode=mips?VK_SAMPLER_MIPMAP_MODE_LINEAR:VK_SAMPLER_MIPMAP_MODE_NEAREST;
            sc.addressModeU=sc.addressModeV=sc.addressModeW=
                policy.repeat?VK_SAMPLER_ADDRESS_MODE_REPEAT:VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sc.maxAnisotropy=1;
            sc.maxLod=mips?VK_LOD_CLAMP_NONE:0.f;
            check(gpu.CreateSampler(gpu.device,&sc,nullptr,&handle),"create canvas screen sampler");
        }
        return handle;
    }
    void backdrop_barrier(VkImageLayout from,VkImageLayout to,VkPipelineStageFlags src_stage,VkPipelineStageFlags dst_stage,
                          VkAccessFlags src_access,VkAccessFlags dst_access) {
        const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,src_access,dst_access,
            from,to,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,output.image,color_range()};
        gpu.CmdPipelineBarrier(cmd,src_stage,dst_stage,0,0,nullptr,0,nullptr,1,&barrier);
    }
    void prepare_textures(const CanvasDrawList& list,const CanvasDrawList* post=nullptr) {
        // Descriptors built for either stage must keep all their texture views.
        if (textures.size()>canvas_gpu::retained_textures) textures.clear();
        for(auto it=dynamic_textures.begin();it!=dynamic_textures.end();){
            if(canvas_gpu::uses_frame_slot(list,it->first)||(post&&canvas_gpu::uses_frame_slot(*post,it->first))) {
                it->second.pending.reset();
                ++it;
            }
            else it=dynamic_textures.erase(it);
        }
    }
    // A recycled slot may switch programs after resize or HUD changes. Keep
    // every sampler valid, including those not read by this draw (lavapipe).
    void write_set(VkDescriptorSet set,const VkDescriptorBufferInfo& ub,const VkDescriptorImageInfo& image,
                   const VkDescriptorImageInfo* cookies,const VkDescriptorImageInfo* screens,
                   const VkDescriptorImageInfo& normal,const VkDescriptorImageInfo& spec) {
        constexpr auto type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto tag=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        const VkWriteDescriptorSet writes[]{
            {tag,nullptr,set,0,0,1,type,&image,nullptr,nullptr},
            {tag,nullptr,set,1,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&ub,nullptr},
            {tag,nullptr,set,2,0,max_canvas_lights,type,cookies,nullptr,nullptr},
            {tag,nullptr,set,3,0,max_screen_samplers,type,screens,nullptr,nullptr},
            {tag,nullptr,set,4,0,1,type,&normal,nullptr,nullptr},
            {tag,nullptr,set,5,0,1,type,&spec,nullptr,nullptr}};
        gpu.UpdateDescriptorSets(gpu.device,6,writes,0,nullptr);
    }
    struct Batch {
        std::size_t start=0,end=0,first_reader=draw_slots;
    };
    struct Draw {
        VkRect2D scissor;
        VkPipeline pipeline;
        bool indexed;
    };
    std::array<Draw,draw_slots> draws{};
    Batch prepare(const CanvasDrawList& list,std::size_t start) {
        const auto& region=list.region;
        Batch batch;
        batch.start=start;
        auto count=start;
        for (const auto& item:list.items) {
            const auto crop=canvas_gpu::crop(list,item);
            if (!crop.width || !crop.height) continue;
            draws[count].pipeline=pipe(item.program);
            draws[count].indexed=item.program->indexed_quad;
            const auto view=item.frame?dynamic_texture(item):texture(item.texture);
            const auto offset=stride*count;
            const auto lights=canvas_gpu::select_lights(item);
            const auto data=canvas_gpu::uniforms(list,item,lights);
            std::memcpy(static_cast<unsigned char*>(uniform_buffer.mapped)+offset,&data,sizeof(data));
            const VkDescriptorImageInfo im{sampler,view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            std::array<VkDescriptorImageInfo,max_canvas_lights> cookies;
            cookies.fill({sampler,white.image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            if (item.program->receives_lights) {
                for (unsigned i=0;i<lights.count;++i)
                    cookies[i].imageView=texture(lights.lights[i]->cookie);
            }
            const VkDescriptorBufferInfo ub{uniform_buffer.buffer,offset,sizeof(Uniforms)};
            std::array<VkDescriptorImageInfo,max_screen_samplers> images;
            images.fill({sampler,white.image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            if (item.program->reads_screen()) {
                batch.first_reader=(std::min)(batch.first_reader,count);
                const auto& policies=item.program->code->canvas_screen_samplers;
                for (std::size_t i=0;i<policies.size();++i)
                    images[i]={screen_sampler(policies[i]),snapshot.view(),VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            }
            const VkDescriptorImageInfo normal{sampler,item.program->indexed_quad && item.normal_texture?
                texture(item.normal_texture):flat_normal.image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            const VkDescriptorImageInfo spec{sampler,item.program->indexed_quad?
                texture(item.specular_texture):white.image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            write_set(sets[count],ub,im,cookies.data(),images.data(),normal,spec);
            draws[count++].scissor={{crop.x-region.x,crop.y-region.y},{unsigned(crop.width),unsigned(crop.height)}};
        }
        batch.end=count;
        return batch;
    }
    void start(VkFramebuffer framebuffer,bool load) {
        if (load&&!load_pass) load_pass=make_pass(true);
        const VkViewport viewport{0,0,float(target.width),float(target.height),0,1};
        const VkClearValue clear{};
        const VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,load?load_pass:pass,
            framebuffer,{{0,0},target},load?0u:1u,load?nullptr:&clear};
        gpu.CmdBeginRenderPass(cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
        gpu.CmdSetViewport(cmd,0,1,&viewport);
    }
    void execute(const Batch& batch,bool capture_first=true) {
        bind_indices(cmd,quad.buffer,0,VK_INDEX_TYPE_UINT16);
        for (auto i=batch.start;i<batch.end;++i) {
            if (i==batch.first_reader && (i!=batch.start||capture_first)) {
                gpu.CmdEndRenderPass(cmd);
                snapshot.record_copy(cmd,output.image,copy_src,color_layout);
                start(fb,true);
            }
            gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,draws[i].pipeline);
            gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&sets[i],0,nullptr);
            gpu.CmdSetScissor(cmd,0,1,&draws[i].scissor);
            if (draws[i].indexed) draw_indexed(cmd,6,1,0,0,0); else gpu.CmdDraw(cmd,4,1,0,0);
        }
        gpu.CmdEndRenderPass(cmd);
    }
    void load_target(const Batch& batch,VkImageLayout before) {
        if (batch.first_reader==batch.start) snapshot.record_copy(cmd,output.image,before,color_layout);
        else backdrop_barrier(before,color_layout,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_MEMORY_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        start(fb,true);
        execute(batch,false);
    }
    Frame draw(const CanvasDrawList& list) override {
        canvas_gpu::validate(list,thread);
        if (poisoned) throw std::runtime_error("canvas Vulkan renderer lost submission");
        const auto screen=canvas_gpu::screen_packet(list);
        const auto region=list.region;
        prepare_textures(list);
        resize({unsigned(region.width),unsigned(region.height)});
        if (screen.reads) snapshot.resize(target,format,screen.mips);
        const auto batch=prepare(list,0);
        uniform_buffer.flush();
        begin();
        record_uploads();
        const auto copy=copy_region(target);
        if (list.backdrop) {
            const auto bytes=VkDeviceSize(target.width)*target.height*sizeof(Pixel);
            if (backdrop.size<bytes) backdrop=gpu.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            const auto& source=list.backdrop->pixels;
            auto* const destination=static_cast<Pixel*>(backdrop.mapped);
            if(list.attachment_rgba) std::copy(source.begin(),source.end(),destination);
            else std::transform(source.begin(),source.end(),destination,premultiply);
            backdrop.flush();
            backdrop_barrier(VK_IMAGE_LAYOUT_UNDEFINED,copy_dst,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,0,VK_ACCESS_TRANSFER_WRITE_BIT);
            gpu.CmdCopyBufferToImage(cmd,backdrop.buffer,output.image,copy_dst,1,&copy);
            load_target(batch,copy_dst);
        } else {
            start(fb,false);
            execute(batch);
        }
        gpu.CmdCopyImageToBuffer(cmd,output.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,pixels.buffer,1,&copy);
        const VkBufferMemoryBarrier read{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_HOST_READ_BIT,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,pixels.buffer,0,VK_WHOLE_SIZE};
        gpu.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&read,0,nullptr);
        const ScopedRenderReadback span(observer);
        submit();
        commit();
        pixels.invalidate();
        Frame frame{region.width,region.height,std::vector<Pixel>(std::size_t(region.width)*region.height)};
        std::memcpy(frame.pixels.data(),pixels.mapped,frame.pixels.size()*sizeof(Pixel));
        return frame;
    }
};

struct vk::CanvasPass::Impl final : VulkanCanvas {
    explicit Impl(vk::Device& device) : VulkanCanvas(device) {}

    void composite(Composite op) {
        using namespace vulkan_scene::spirv;
        if (!composite_pipe)
            composite_pipe=make_pipeline(effects_fullscreen_vert,sizeof(effects_fullscreen_vert),
                canvas_composite_frag,sizeof(canvas_composite_frag),true,CanvasBlend::Disabled);
        const bool premultiply=op==Composite::Premultiply;
        const auto set=sets[draw_slots+(premultiply?0:1)];
        const VkDescriptorImageInfo base{sampler,original.view(),sampled};
        const VkDescriptorImageInfo source{sampler,premultiply?original.view():output.view,sampled};
        std::array<VkDescriptorImageInfo,(std::max<std::size_t>)(max_canvas_lights,max_screen_samplers)> images;
        images.fill(base);
        write_set(set,{uniform_buffer.buffer,0,sizeof(Uniforms)},source,images.data(),images.data(),base,base);
        const VkRect2D full{{0,0},target};
        gpu.CmdSetScissor(cmd,0,1,&full);
        gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,composite_pipe);
        gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,nullptr);
        gpu.CmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(op),&op);
        gpu.CmdDraw(cmd,3,1,0,0);
    }

    VkImage record(VkCommandBuffer recording,VkImage scene,VkExtent2D extent,
                   const CanvasDrawList& post,const CanvasDrawList& hud) {
        canvas_gpu::validate(post,thread);
        canvas_gpu::validate(hud,thread);
        if (!recording||!scene||scene==output.image||scene==resolved.image)
            throw std::invalid_argument("expected a clean Vulkan scene for canvas composition");
        const auto camera=canvas_gpu::screen_packet(post,true);
        const auto screen=canvas_gpu::screen_packet(hud,true);
        if (!post.items.empty()) {
            const auto& item=post.items.front();
            if (post.items.size()!=1||!camera.reads||item.program->blend!=CanvasBlend::Disabled)
                throw std::invalid_argument("camera post requires a single blend_disabled screen reader");
            if (item.frame&&canvas_gpu::uses_frame_slot(hud,item.frame_slot))
                throw std::invalid_argument("duplicate dynamic canvas texture slot across stages");
        }
        prepare_textures(hud,&post);
        cmd=recording;
        // Even a fully clipped frame is committed by the scene renderer.
        // Finish any staged defaults or uploads left by an abandoned frame.
        if (!camera.visible&&!screen.visible) {
            record_uploads();
            return scene;
        }
        resize(extent);
        // The stages have independent first readers. They may reuse snapshot
        // storage: record_copy orders a new write after all preceding readers.
        if (camera.reads||screen.reads) snapshot.resize(target,format,camera.mips||screen.mips);
        const auto effect=prepare(post,0);
        const auto overlay=prepare(hud,effect.end);
        uniform_buffer.flush();
        record_uploads();

        // A transfer, not a blit, preserves the display bytes when going from
        // the scene's BGRA8_SRGB to the canvas's BGRA8_UNORM.
        if (camera.visible) {
            snapshot.record_copy(cmd,scene,copy_src,copy_src);
            start(fb,false);
            execute(effect,false);
            if (!screen.visible) return output.image;
        }
        if (screen.raw) {
            // Destination blend equations operate on the raw RGBA attachment.
            if (!camera.visible) {
                backdrop_barrier(VK_IMAGE_LAYOUT_UNDEFINED,copy_dst,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,0,VK_ACCESS_TRANSFER_WRITE_BIT);
                constexpr VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
                const VkImageCopy area{layer,{},layer,{},{extent.width,extent.height,1}};
                gpu.CmdCopyImage(cmd,scene,copy_src,output.image,copy_dst,1,&area);
            }
            load_target(overlay,camera.visible?copy_src:copy_dst);
            return output.image;
        }

        // Screen readers see the premultiplied destination plus earlier HUD
        // draws. With no reader, keep the HUD separate until source-over so
        // that low-alpha rounding matches the standalone composition path.
        original.resize(target,format,false);
        original.record_copy(cmd,camera.visible?output.image:scene,copy_src,copy_src);
        start(fb,false);
        if (screen.reads) composite(Composite::Premultiply);
        execute(overlay);
        backdrop_barrier(copy_src,sampled,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
        if (!resolved_fb) create_target(target,resolved,resolved_fb);
        start(resolved_fb,false);
        composite(screen.reads?Composite::Restore:Composite::Over);
        gpu.CmdEndRenderPass(cmd);
        return resolved.image;
    }
};

vk::CanvasPass::CanvasPass(Device& device) : impl_(std::make_unique<Impl>(device)) {}
vk::CanvasPass::~CanvasPass()=default;
VkImage vk::CanvasPass::record(VkCommandBuffer cmd,VkImage scene,VkExtent2D extent,float time,
                               const std::vector<CanvasItemDraw>& post,const std::vector<CanvasItemDraw>& hud) {
    const int w=int(extent.width),h=int(extent.height);
    const CanvasRect full{0,0,w,h};
    return impl_->record(cmd,scene,extent,{w,h,full,time,post},{w,h,full,time,hud});
}
void vk::CanvasPass::commit() noexcept { impl_->commit(); }

std::unique_ptr<canvas_gpu::Backend> canvas_gpu::make_vulkan(const RenderOptions& options) {
    return std::make_unique<VulkanCanvas>(options);
}
} // namespace domiro
