// SPDX-License-Identifier: MIT
#pragma once

#include "scene.hpp"
#include "vulkan_device.hpp"
#include "shaders/texture_blit_vert.inc"
#include <cstring>
#include <limits>

namespace domiro::vk {

// All resources belong to the renderer's queue and survive ordinary frames.
// `commit` is after its phase-zero fence; `cancel` is after discarding recording.
class TextureBlitter {
    struct Drawable {
        Image image;
        std::vector<VkImageView> attachments;
        VkImageView srgb_view = VK_NULL_HANDLE;
        DrawableFormat kind = DrawableFormat::rgba8;
        VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
        VkExtent2D extent{};
        uint32_t levels = 1;
    };
    struct Draw {
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet descriptors = VK_NULL_HANDLE;
        VkRenderPass render_pass = VK_NULL_HANDLE;
        VkViewport viewport{};
        VkRect2D area{};
        Buffer uniform;
        ShaderValues previous{};
        float time = 0;
        bool pending = false;
    };
    struct Push { std::array<float,4> modulate; float time; };
    static constexpr auto aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    static constexpr auto sampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    static constexpr auto attachment = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    static constexpr auto src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    static constexpr auto dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    Device& d;
    const RenderScene& scene;
    std::vector<Drawable> images;
    Drawable white;
    std::vector<Draw> draws;
    std::vector<Buffer> staging;
    std::vector<uint8_t> changed;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::array<std::array<VkRenderPass,4>,4> passes{};
    std::array<VkSampler,8> samplers{};
    unsigned input_count = 4;
    bool initialized = false;

public:
    TextureBlitter(Device& device, const RenderScene& source) : d(device), scene(source), images(scene.textures.size()),
        draws(scene.texture_blits.size()), changed(scene.textures.size()) {
        try { setup(); } catch (...) { destroy(); throw; }
    }
    ~TextureBlitter() { destroy(); }
    TextureBlitter(const TextureBlitter&) = delete;
    TextureBlitter& operator=(const TextureBlitter&) = delete;

    VkImageView target_view(int i,bool color = false) const {
        if (i<0 || std::size_t(i)>=images.size()) return VK_NULL_HANDLE;
        const auto& image=images[i];
        if (image.attachments.empty() && !scene.textures[i].drawable) return VK_NULL_HANDLE;
        return color && image.srgb_view ? image.srgb_view : image.image.view;
    }

    void record(VkCommandBuffer cmd, float time, const std::vector<ShaderUniform>& globals) {
        if (draws.empty()) return;
        if (!std::isfinite(time)) throw std::invalid_argument("invalid texture_blit time");
        if (!initialized) {
            const Pixel opaque_white{255,255,255,255};
            initialize(cmd,white,&opaque_white);
            for (std::size_t i=0;i<images.size();++i)
                if (images[i].image.image) {
                    const auto& texture=scene.textures[i];
                    initialize(cmd,images[i],texture.pixels.data(),texture.drawable ? texture.drawable->initial_color : std::nullopt);
                }
        }
        std::fill(changed.begin(),changed.end(),uint8_t{});
        for (std::size_t i=0;i<draws.size();++i) {
            auto& draw=draws[i];
            const auto& pass=scene.texture_blits[i];
            const auto values=pack_shader_values(pass.shader,&globals);
            const auto affected=[&](int index) { return index>=0 && changed[index]; };
            if (initialized && (!pass.uses_time || time==draw.time) &&
                std::memcmp(&values,&draw.previous,sizeof(values))==0 &&
                std::none_of(pass.sources.begin(),pass.sources.end(),affected)) continue;
            draw.pending=true;
            draw.time=time;
            std::memcpy(draw.uniform.mapped,&values,sizeof(values));
            draw.uniform.flush();
            record_draw(cmd,pass,draw,time);
            for (const auto target : pass.targets) changed[target]=1;
        }
    }
    void commit() noexcept {
        for (auto& draw : draws) if (draw.pending) {
            std::memcpy(&draw.previous,draw.uniform.mapped,sizeof(draw.previous));
            draw.pending=false;
        }
        staging.clear();
        initialized=true;
    }
    void cancel() noexcept {
        for (auto& draw : draws) {
            // Mark these passes for replay (and restore the committed state of TIME).
            if (draw.pending) draw.time=std::numeric_limits<float>::quiet_NaN();
            draw.pending=false;
        }
        staging.clear();
    }

private:
    void destroy() noexcept {
        for (auto& draw : draws) {
            if (draw.pipeline) d.DestroyPipeline(d.device,draw.pipeline,nullptr);
            if (draw.framebuffer) d.DestroyFramebuffer(d.device,draw.framebuffer,nullptr);
        }
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (layout) d.DestroyPipelineLayout(d.device,layout,nullptr);
        if (set_layout) d.DestroyDescriptorSetLayout(d.device,set_layout,nullptr);
        for (const auto& group : passes)
            for (const auto pass : group) if (pass) d.DestroyRenderPass(d.device,pass,nullptr);
        for (const auto s : samplers) if (s) d.DestroySampler(d.device,s,nullptr);
        for (auto& image : images) {
            if (image.srgb_view) d.DestroyImageView(d.device,image.srgb_view,nullptr);
            for (const auto view : image.attachments) if (view) d.DestroyImageView(d.device,view,nullptr);
        }
    }
    void allocate(Drawable& image,VkExtent2D extent,DrawableFormat kind,uint8_t uses) {
        const bool mipmaps=uses&2, target=uses&4, blend=uses&8, linear=uses&16;
        constexpr VkFormat formats[]{VK_FORMAT_B8G8R8A8_UNORM,VK_FORMAT_B8G8R8A8_UNORM,
            VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32G32B32A32_SFLOAT};
        image.kind=kind;
        image.format=formats[static_cast<unsigned>(kind)];
        image.extent=extent;
        if (mipmaps) image.levels=1+blit_max_mip(extent.width,extent.height);
        VkImageUsageFlags usage=VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (image.levels>1) usage|=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (target) usage|=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        VkFormatFeatureFlags needed=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if (linear || image.levels>1) needed|=VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if (image.levels>1) needed|=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if (target) needed|=VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        if (blend) needed|=VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
        VkFormatProperties props{};
        d.GetPhysicalDeviceFormatProperties(d.physical,image.format,&props);
        if ((props.optimalTilingFeatures&needed)!=needed) throw std::runtime_error(
            "Vulkan device lacks required drawable texture features for "+std::string(drawable_format_names[static_cast<unsigned>(kind)]));
        const bool srgb=kind==DrawableFormat::rgba8_srgb;
        image.image=d.image(extent,image.format,usage,aspect,VK_SAMPLE_COUNT_1_BIT,image.levels,
            srgb ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0);
        if (srgb) {
            const VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,image.image.image,
                VK_IMAGE_VIEW_TYPE_2D,VK_FORMAT_B8G8R8A8_SRGB,{}, {aspect,0,image.levels,0,1}};
            check(d.CreateImageView(d.device,&info,nullptr,&image.srgb_view),"create drawable sRGB color view");
        }
        if (target) image.attachments.resize(image.levels,VK_NULL_HANDLE);
    }
    VkImageView attachment_at(Drawable& image, unsigned mip) {
        auto& view=image.attachments.at(mip);
        if (!view) {
            const VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,image.image.image,
                VK_IMAGE_VIEW_TYPE_2D,image.format,{}, {aspect,mip,1,0,1}};
            check(d.CreateImageView(d.device,&info,nullptr,&view),"create drawable texture attachment");
        }
        return view;
    }
    void setup() {
        if (draws.empty()) return;
        if (draws.size()>max_texture_blits) throw std::invalid_argument("too many texture_blit passes");
        std::vector<uint8_t> uses(images.size());
        for (const auto& pass : scene.texture_blits) {
            validate_blit_pass(pass);
            input_count=std::max(input_count,pass.input_count);
            for (unsigned i=0;i<pass.input_count;++i) {
                const auto& [slot,s]=pass.inputs[i];
                if (pass.sources[slot]<0) continue;
                uses.at(std::size_t(pass.sources[slot])) |= 1 | (s.mipmaps?2:0) | (!s.nearest?16:0);
            }
            for (const auto i : pass.targets)
                uses.at(std::size_t(i)) |= 7 | (pass.blend!=TextureBlitBlend::disabled?8:0);
        }
        // Typed source-only resources can also be sampled by legacy materials.
        for (const auto& m : scene.materials) for (int i : {m.base_texture,m.lightmap}) {
            if (i>=0 && scene.textures[i].drawable) uses[i] |= 19;
        }
        for (std::size_t i=0;i<uses.size();++i) if (uses[i]) {
            const auto& pixels=scene.textures[i];
            allocate(images[i],{uint32_t(pixels.width),uint32_t(pixels.height)},pixels.drawable_format(),uses[i]);
        }
        allocate(white,{1,1},DrawableFormat::rgba8,17);
        std::array<VkDescriptorSetLayoutBinding,17> bindings{};
        for (unsigned i=0;i<=input_count;++i) bindings[i]={i,i==4 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
        const VkDescriptorSetLayoutCreateInfo sets{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,input_count+1,bindings.data()};
        check(d.CreateDescriptorSetLayout(d.device,&sets,nullptr,&set_layout),"create texture_blit set layout");
        const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(Push)};
        const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&set_layout,1,&range};
        check(d.CreatePipelineLayout(d.device,&li,nullptr,&layout),"create texture_blit pipeline layout");
        const auto count=static_cast<uint32_t>(draws.size());
        const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,count*input_count},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,count}};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,count,2,sizes};
        check(d.CreateDescriptorPool(d.device,&pi,nullptr,&pool),"create texture_blit descriptor pool");
        for (std::size_t i=0;i<draws.size();++i) setup_draw(draws[i],scene.texture_blits[i]);
    }
    VkSampler sampler(TextureBlitSampler input) {
        auto& handle=samplers[unsigned(input.nearest)+2*unsigned(input.mipmaps)+4*unsigned(input.repeat)];
        if (!handle) {
            const auto filter=input.nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
            // Godot RD defaults to linear interpolation between mip levels for both filters.
            const auto mip=input.mipmaps ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
            const auto wrap=input.repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            const VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,nullptr,0,filter,filter,mip,wrap,wrap,wrap,0,
                VK_FALSE,1,VK_FALSE,VK_COMPARE_OP_ALWAYS,0,input.mipmaps ? VK_LOD_CLAMP_NONE : 0.0f,VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,VK_FALSE};
            check(d.CreateSampler(d.device,&ci,nullptr,&handle),"create texture_blit source sampler");
        }
        return handle;
    }
    VkRenderPass render_pass(uint32_t count,const Drawable& image) {
        auto& handle=passes[static_cast<unsigned>(image.kind)][count-1];
        if (!handle) {
            VkAttachmentDescription color[4]{};
            VkAttachmentReference refs[4]{};
            for (uint32_t i=0;i<count;++i) {
                color[i]={0,image.format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
                    VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,attachment,attachment};
                refs[i]={i,attachment};
            }
            const VkSubpassDescription sp{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,count,refs,nullptr,nullptr,0,nullptr};
            const VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,count,color,1,&sp,0,nullptr};
            check(d.CreateRenderPass(d.device,&ri,nullptr,&handle),"create texture_blit render pass");
        }
        return handle;
    }
    static VkPipelineColorBlendAttachmentState blend(TextureBlitBlend op) {
        VkPipelineColorBlendAttachmentState s{VK_TRUE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE,VK_BLEND_OP_ADD,
            VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE,VK_BLEND_OP_ADD,0xf};
        switch (op) {
        case TextureBlitBlend::disabled: s.blendEnable=VK_FALSE; break;
        case TextureBlitBlend::mix: s.srcColorBlendFactor=VK_BLEND_FACTOR_SRC_ALPHA; [[fallthrough]];
        case TextureBlitBlend::premul_alpha: s.dstColorBlendFactor=s.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; break;
        case TextureBlitBlend::add: break;
        case TextureBlitBlend::sub: s.colorBlendOp=s.alphaBlendOp=VK_BLEND_OP_REVERSE_SUBTRACT; break;
        case TextureBlitBlend::mul:
            s.srcColorBlendFactor=VK_BLEND_FACTOR_DST_COLOR; s.srcAlphaBlendFactor=VK_BLEND_FACTOR_DST_ALPHA;
            s.dstColorBlendFactor=s.dstAlphaBlendFactor=VK_BLEND_FACTOR_ZERO; break;
        }
        return s;
    }
    void setup_draw(Draw& draw,const TextureBlitPass& pass) {
        const auto count=static_cast<uint32_t>(pass.targets.size());
        const auto& first=images[pass.targets.front()];
        const auto rp=draw.render_pass=render_pass(count,first);
        const auto base=first.extent;
        const auto mip=pass.target_mip;
        if (mip>blit_max_mip(base.width,base.height))
            throw std::invalid_argument("texture_blit target mip exceeds the drawable mip chain");
        const VkExtent2D extent{std::max(1u,base.width>>mip),std::max(1u,base.height>>mip)};
        std::array<VkImageView,4> views{};
        for (unsigned i=0;i<count;++i) {
            auto& image=images[pass.targets[i]];
            if (image.extent.width!=base.width || image.extent.height!=base.height)
                throw std::invalid_argument("texture_blit target extents differ");
            if (image.kind!=first.kind) throw std::invalid_argument("texture_blit target drawable formats differ");
            views[i]=attachment_at(image,mip);
        }
        const auto& r=pass.rect;
        if (int64_t(r[0])+r[2]>base.width || int64_t(r[1])+r[3]>base.height)
            throw std::invalid_argument("texture_blit rectangle exceeds target");
        // Godot normalizes the rect by the base extent, then draws it into the slice.
        // Keep the viewport fractional for UV/pixel-center coverage; the render area
        // encloses it conservatively without loading/storing the entire slice.
        const auto x=uint32_t(r[0])*extent.width, w=uint32_t(r[2])*extent.width;
        const auto y=uint32_t(r[1])*extent.height, h=uint32_t(r[3])*extent.height;
        draw.viewport={float(x)/base.width,float(y)/base.height,float(w)/base.width,float(h)/base.height,0,1};
        const auto left=x/base.width, top=y/base.height;
        const auto right=(x+w+base.width-1)/base.width, bottom=(y+h+base.height-1)/base.height;
        draw.area={{int32_t(left),int32_t(top)},{right-left,bottom-top}};
        const VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,rp,count,views.data(),extent.width,extent.height,1};
        check(d.CreateFramebuffer(d.device,&fi,nullptr,&draw.framebuffer),"create texture_blit framebuffer");
        const auto* fragment=pass.shader.code && pass.shader.code->mode==ShaderMode::TextureBlit
            ? pass.shader.code->find_stage(ShaderBackend::Vk,"fragment",count-1) : nullptr;
        if (!fragment || fragment->spirv.empty()) throw std::invalid_argument("missing authorized texture_blit Vulkan fragment stage");
        using vulkan_scene::spirv::texture_blit_vert;
        struct Module { Device& d; VkShaderModule handle; ~Module() { d.DestroyShaderModule(d.device,handle,nullptr); } };
        const Module vert{d,d.shader(texture_blit_vert,sizeof(texture_blit_vert))};
        const Module frag{d,d.shader(fragment->spirv.data(),fragment->spirv.size()*sizeof(uint32_t))};
        const VkBool32 encode=first.kind==DrawableFormat::rgba8_srgb;
        if (encode && !pass.shader.code->metadata.count("srgb_output"))
            throw std::invalid_argument("texture_blit sRGB target requires an sRGB-capable program");
        const VkSpecializationMapEntry constant{0,0,sizeof(encode)};
        const VkSpecializationInfo specialization{1,&constant,sizeof(encode),&encode};
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vert.handle,"main",nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,frag.handle,"main",encode?&specialization:nullptr}};
        const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,nullptr,0,VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,VK_FALSE};
        const VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType=VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO; rs.polygonMode=VK_POLYGON_MODE_FILL; rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO; ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        std::array<VkPipelineColorBlendAttachmentState,4> colors{};
        colors.fill(blend(pass.blend));
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO; cb.attachmentCount=count; cb.pAttachments=colors.data();
        constexpr VkDynamicState dyn[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,dyn};
        const VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,&vi,&ia,nullptr,&vs,&rs,&ms,nullptr,&cb,&dy,layout,rp,0,VK_NULL_HANDLE,-1};
        check(d.CreateGraphicsPipelines(d.device,VK_NULL_HANDLE,1,&pi,nullptr,&draw.pipeline),"create authored texture_blit pipeline");
        draw.uniform=d.buffer(sizeof(ShaderValues),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        const VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&set_layout};
        check(d.AllocateDescriptorSets(d.device,&alloc,&draw.descriptors),"allocate texture_blit descriptors");
        std::array<VkDescriptorImageInfo,16> inputs{};
        std::array<VkWriteDescriptorSet,17> writes{};
        for (unsigned i=0;i<input_count;++i) {
            const auto input=i<pass.input_count?pass.inputs[i]:BlitInput{};
            const auto texture=i<pass.input_count?pass.sources[input.source]:-1;
            inputs[i]={sampler(input.sampler),texture<0?white.image.view:images[texture].image.view,sampled};
            writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,draw.descriptors,i<4?i:i+1,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&inputs[i],nullptr,nullptr};
        }
        const VkDescriptorBufferInfo uniforms{draw.uniform.buffer,0,sizeof(ShaderValues)};
        writes[input_count]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,draw.descriptors,4,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&uniforms,nullptr};
        d.UpdateDescriptorSets(d.device,input_count+1,writes.data(),0,nullptr);
    }
    void barrier(VkCommandBuffer cmd,const Drawable& i,VkImageLayout before,VkImageLayout after,
                 VkPipelineStageFlags a,VkPipelineStageFlags b,VkAccessFlags read,VkAccessFlags write,uint32_t first=0,uint32_t n=1) {
        const VkImageMemoryBarrier range{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,read,write,before,after,
            VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,i.image.image,{aspect,first,n,0,1}};
        d.CmdPipelineBarrier(cmd,a,b,0,0,nullptr,0,nullptr,1,&range);
    }
    void mip_chain(VkCommandBuffer cmd,const Drawable& i,VkImageLayout before,VkPipelineStageFlags stage,VkAccessFlags access,bool initial) {
        constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto shader=VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
        constexpr auto sampling=VK_ACCESS_SHADER_READ_BIT;
        constexpr auto writing=VK_ACCESS_TRANSFER_WRITE_BIT;
        constexpr auto reading=VK_ACCESS_TRANSFER_READ_BIT;
        if (i.levels==1) {
            barrier(cmd,i,before,sampled,stage,shader,access,sampling);
            return;
        }
        if (!initial) barrier(cmd,i,sampled,dst,shader,transfer,sampling,writing,1,i.levels-1);
        barrier(cmd,i,before,src,stage,transfer,access,reading);
        int w=int(i.extent.width),h=int(i.extent.height);
        for (uint32_t n=1;n<i.levels;++n) {
            const auto nw=std::max(1,w/2),nh=std::max(1,h/2);
            const VkImageBlit area{{aspect,n-1,0,1},{{0,0,0},{w,h,1}},{aspect,n,0,1},{{0,0,0},{nw,nh,1}}};
            d.CmdBlitImage(cmd,i.image.image,src,i.image.image,dst,1,&area,VK_FILTER_LINEAR);
            barrier(cmd,i,src,sampled,transfer,shader,reading|writing,sampling,n-1);
            if (n+1<i.levels) barrier(cmd,i,dst,src,transfer,transfer,writing,reading,n);
            else barrier(cmd,i,dst,sampled,transfer,shader,writing,sampling,n);
            w=nw; h=nh;
        }
    }
    static uint16_t normalized_half(uint8_t value) {
        if (!value) return 0;
        // Nonzero byte/255 is always a normal half. Round its mantissa to nearest-even.
        const float f=float(value)/255;
        uint32_t bits;
        std::memcpy(&bits,&f,sizeof(bits));
        return uint16_t(((bits + 0xfff + ((bits>>13)&1))>>13)-((127-15)<<10));
    }
    void initialize(VkCommandBuffer cmd,const Drawable& i,const Pixel* pixels,
                    const std::optional<std::array<float,4>>& seed=std::nullopt) {
        constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto writing=VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier(cmd,i,VK_IMAGE_LAYOUT_UNDEFINED,dst,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,transfer,0,writing,0,i.levels);
        if (seed) {
            const VkClearColorValue color{{(*seed)[0],(*seed)[1],(*seed)[2],(*seed)[3]}};
            const VkImageSubresourceRange levels{aspect,0,i.levels,0,1};
            d.CmdClearColorImage(cmd,i.image.image,dst,&color,1,&levels);
            barrier(cmd,i,dst,sampled,transfer,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,writing,VK_ACCESS_SHADER_READ_BIT,0,i.levels);
            return;
        }
        const auto count=std::size_t(i.extent.width)*i.extent.height;
        const auto bytes=count*(i.kind==DrawableFormat::rgbaf?16u : i.kind==DrawableFormat::rgbah?8u : sizeof(Pixel));
        staging.push_back(d.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT));
        auto& upload=staging.back();
        if (i.kind==DrawableFormat::rgbaf) {
            auto* channels=static_cast<float*>(upload.mapped);
            for (std::size_t n=0;n<count;++n)
                for (uint8_t c : {pixels[n].r,pixels[n].g,pixels[n].b,pixels[n].a}) *channels++=float(c)/255;
        } else if (i.kind==DrawableFormat::rgbah) {
            auto* channels=static_cast<uint16_t*>(upload.mapped);
            for (std::size_t n=0;n<count;++n)
                for (uint8_t c : {pixels[n].r,pixels[n].g,pixels[n].b,pixels[n].a}) *channels++=normalized_half(c);
        } else std::memcpy(upload.mapped,pixels,bytes);
        upload.flush();
        const VkBufferImageCopy copy{0,0,0,{aspect,0,0,1},{0,0,0},{i.extent.width,i.extent.height,1}};
        d.CmdCopyBufferToImage(cmd,upload.buffer,i.image.image,dst,1,&copy);
        mip_chain(cmd,i,dst,transfer,writing,true);
    }
    void record_draw(VkCommandBuffer cmd,const TextureBlitPass& pass,const Draw& draw,float time) {
        constexpr auto execution=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        constexpr auto shader=VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
        const auto mip=pass.target_mip;
        for (const auto target : pass.targets) barrier(cmd,images[target],sampled,attachment,shader,
            execution,VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,mip);
        const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,draw.render_pass,
            draw.framebuffer,draw.area,0,nullptr};
        d.CmdBeginRenderPass(cmd,&begin,VK_SUBPASS_CONTENTS_INLINE);
        d.CmdSetViewport(cmd,0,1,&draw.viewport);
        d.CmdSetScissor(cmd,0,1,&draw.area);
        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,draw.pipeline);
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&draw.descriptors,0,nullptr);
        const Push constants{pass.modulate,time};
        d.CmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(constants),&constants);
        d.CmdDraw(cmd,3,1,0,0);
        d.CmdEndRenderPass(cmd);
        for (const auto target : pass.targets) {
            const auto& image=images[target];
            if (mip) barrier(cmd,image,attachment,sampled,execution,shader,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,mip);
            else mip_chain(cmd,image,attachment,execution,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,false);
        }
    }
};

} // namespace domiro::vk
