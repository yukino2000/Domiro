// SPDX-License-Identifier: MIT
#include "vulkan_effects.hpp"
#include "shaders/display_agx_frag.inc"
#include "shaders/display_agx_ms_frag.inc"
#include "shaders/display_frag.inc"
#include "shaders/display_ms_frag.inc"
#include "shaders/effects_fullscreen_vert.inc"
#include "shaders/shadow_frag.inc"
#include "shaders/shadow_color_frag.inc"
#include "shaders/shadow_color_vert.inc"
#include "shaders/shadow_vert.inc"
#include "shaders/temporal_frag.inc"
#include "shaders/temporal_ms_frag.inc"
#include <string_view>

namespace domiro::vk {
namespace {
namespace spv = vulkan_scene::spirv;
#include "gpu_agx_lut.inc"

constexpr VkFormat linear_color = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkFormat history_state = VK_FORMAT_R32G32_SFLOAT;
constexpr VkFormat shadow_depth = VK_FORMAT_D32_SFLOAT;
constexpr VkExtent2D shadow_extent{scene_effects::map_size, scene_effects::map_size};
constexpr auto sample_color_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
constexpr auto transfer_color_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr auto shader_read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr auto depth_read = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
constexpr auto color_attachment = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto transfer_src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

// Each descriptor set is immutable between resizes. One synchronous phase can
// advance the image index without updating a descriptor in a recorded command.
struct EffectSettings {
    std::array<float, 4> jitter{};
    std::array<std::int32_t, 4> flags{-1, 0, 0, 0};
    std::array<float, 4> shadow_depth_span{};
};
struct TemporalConstants {
    std::array<float, 4> moving, rejected;
    std::array<float, 2> pixel_jitter;
    std::int32_t samples, history_valid;
};
static_assert(sizeof(EffectSettings) == 48 && sizeof(TemporalConstants) == 48);
struct DisplayConstants { std::int32_t samples, mode; float exposure; };

VkAttachmentDescription attachment(VkFormat format, VkImageLayout final_layout,
                                   VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_DONT_CARE) {
    return {0, format, VK_SAMPLE_COUNT_1_BIT, load, VK_ATTACHMENT_STORE_OP_STORE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, final_layout};
}

VkRenderPass render_pass(Device& d, const VkAttachmentDescription* attachments,
                         std::uint32_t count, bool depth_only) {
    const VkAttachmentReference colors[]{{0, color_attachment}, {1, color_attachment}};
    const VkAttachmentReference depth{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = depth_only ? 0 : count;
    subpass.pColorAttachments = depth_only ? nullptr : colors;
    subpass.pDepthStencilAttachment = depth_only ? &depth : nullptr;
    const VkPipelineStageFlags attachment_stages = depth_only
        ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
        : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkAccessFlags attachment_writes = depth_only ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                               : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    const auto final_layout = attachments[0].finalLayout;
    const VkPipelineStageFlags consumer_stages = final_layout == transfer_src ? VK_PIPELINE_STAGE_TRANSFER_BIT
        : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    const VkAccessFlags consumer_reads = final_layout == transfer_src ? VK_ACCESS_TRANSFER_READ_BIT
        : VK_ACCESS_SHADER_READ_BIT;
    const VkSubpassDependency dependencies[] = {
        {VK_SUBPASS_EXTERNAL, 0, attachment_stages | consumer_stages, attachment_stages,
         attachment_writes | consumer_reads, attachment_writes, 0},
        {0, VK_SUBPASS_EXTERNAL, attachment_stages, consumer_stages,
         attachment_writes, consumer_reads, 0}
    };
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = count;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    VkRenderPass result{};
    check(d.CreateRenderPass(d.device, &info, nullptr, &result), "Vulkan effects render pass creation");
    return result;
}

VkFramebuffer framebuffer(Device& d, VkRenderPass pass, VkExtent2D extent,
                          const VkImageView* views, std::uint32_t count) {
    VkFramebufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    info.renderPass = pass;
    info.attachmentCount = count;
    info.pAttachments = views;
    info.width = extent.width;
    info.height = extent.height;
    info.layers = 1;
    VkFramebuffer result{};
    check(d.CreateFramebuffer(d.device, &info, nullptr, &result), "Vulkan effects framebuffer creation");
    return result;
}

void start_pass(Device& d, VkCommandBuffer cmd, VkRenderPass pass, VkFramebuffer target, VkExtent2D extent,
                VkPipeline pipeline, VkRect2D area, const VkClearValue* depth_clear = nullptr) {
    VkRenderPassBeginInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    info.renderPass = pass;
    info.framebuffer = target;
    info.renderArea = area;
    info.clearValueCount = depth_clear ? 1 : 0;
    info.pClearValues = depth_clear;
    d.CmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0, 0, float(extent.width), float(extent.height), 0, 1};
    d.CmdSetViewport(cmd, 0, 1, &viewport);
    d.CmdSetScissor(cmd, 0, 1, &info.renderArea);
    d.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
}

VkDescriptorSetLayout descriptor_layout(Device& d, const VkDescriptorSetLayoutBinding* bindings,
                                        std::uint32_t count) {
    VkDescriptorSetLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = count;
    info.pBindings = bindings;
    VkDescriptorSetLayout result{};
    check(d.CreateDescriptorSetLayout(d.device, &info, nullptr, &result), "Vulkan effects descriptor layout creation");
    return result;
}

constexpr VkDescriptorSetLayoutBinding texture_binding(std::uint32_t index) {
    return {index, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
}

VkPipelineLayout pipeline_layout(Device& d, VkDescriptorSetLayout set_layout, std::uint32_t push_size) {
    const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, push_size};
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 1;
    info.pSetLayouts = &set_layout;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &range;
    VkPipelineLayout result{};
    check(d.CreatePipelineLayout(d.device, &info, nullptr, &result), "Vulkan effects pipeline layout creation");
    return result;
}

struct ShaderCode { const std::uint32_t* data; std::size_t size; };
template<std::size_t N> constexpr ShaderCode code(const std::uint32_t (&words)[N]) {
    return {words, sizeof(words)};
}

VkPipeline pipeline(Device& d, VkRenderPass pass, VkPipelineLayout layout, ShaderCode vertex,
                    ShaderCode fragment, std::uint32_t color_count,
                    const VkPipelineVertexInputStateCreateInfo* depth_input = nullptr, ShaderCullMode cull = ShaderCullMode::Disabled) {
    struct Modules {
        Device& d;
        VkShaderModule vert{}, frag{};
        ~Modules() {
            if (frag) d.DestroyShaderModule(d.device, frag, nullptr);
            if (vert) d.DestroyShaderModule(d.device, vert, nullptr);
        }
    } modules{d};
    modules.vert = d.shader(vertex.data, vertex.size);
    modules.frag = d.shader(fragment.data, fragment.size);
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (std::uint32_t i = 0; i < 2; ++i) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = i ? modules.frag : modules.vert;
        stages[i].pName = "main";
    }
    VkPipelineVertexInputStateCreateInfo no_input{};
    no_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = cull==ShaderCullMode::Back?VK_CULL_MODE_BACK_BIT:cull==ShaderCullMode::Front?VK_CULL_MODE_FRONT_BIT:VK_CULL_MODE_NONE;
    // Light-space Y is not flipped in shadow.vert; Vulkan framebuffer winding
    // for these coordinates is opposite to GL. VK CCW matches authored GL CW.
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.depthBiasEnable = depth_input != nullptr;
    // Reverse Z, two-sided thin casters, same two-slope and four-unit offset as GL.
    raster.depthBiasConstantFactor = -4.0f;
    raster.depthBiasSlopeFactor = -2.0f;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = depth.depthWriteEnable = depth_input != nullptr;
    depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
    VkPipelineColorBlendAttachmentState blend_attachments[2]{};
    for (auto& blend : blend_attachments)
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = color_count;
    blend.pAttachments = blend_attachments;
    const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;
    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = depth_input ? depth_input : &no_input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    info.renderPass = pass;
    VkPipeline result{};
    const auto status = d.CreateGraphicsPipelines(d.device, VK_NULL_HANDLE, 1, &info, nullptr, &result);
    if (status != VK_SUCCESS && result) d.DestroyPipeline(d.device, result, nullptr);
    check(status, "Vulkan effects graphics pipeline creation");
    return result;
}

VkSampler sampler(Device& d, bool comparison) {
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = info.minFilter = comparison ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.compareEnable = comparison;
    info.compareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
    VkSampler result{};
    check(d.CreateSampler(d.device, &info, nullptr, &result), "Vulkan effects sampler creation");
    return result;
}

VkImageMemoryBarrier image_barrier(VkImage image, VkImageLayout before, VkImageLayout after,
                                  VkAccessFlags src, VkAccessFlags dst) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = src;
    barrier.dstAccessMask = dst;
    barrier.oldLayout = before;
    barrier.newLayout = after;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return barrier;
}

std::array<float, 4> top_left(const scene_effects::TemporalRect& rect, float height) {
    return {rect.edges[0], height - rect.edges[3], rect.edges[2], height - rect.edges[1]};
}

struct Target {
    VkFramebuffer framebuffer{};
    Image color{}, state{};
    void clear(Device& d) {
        if (framebuffer) d.DestroyFramebuffer(d.device, framebuffer, nullptr);
        framebuffer = {};
        state = {};
        color = {};
    }
};
struct Pass { VkRenderPass pass{}; VkPipeline pipeline{}; };

} // namespace

struct Effects::Impl {
    Device& d;
    const VkSampleCountFlagBits samples;
    const bool taa, shadows, agx;
    VkExtent2D extent{};
    Target shadow, history[2], offline, alpha;
    Pass shadow_pass, temporal_pass, display_pass, alpha_pass;
    VkPipeline shadow_back{}, shadow_front{};
    VkPipeline active_shadow_pipeline{};
    VkPipelineLayout temporal_layout{}, display_layout{};
    VkDescriptorSetLayout scene_set_layout{}, temporal_set_layout{}, display_set_layout{};
    VkDescriptorSet scene_set{}, temporal_sets[2]{}, display_sets[2]{};
    VkDescriptorPool pool{};
    VkSampler nearest{}, compare{};
    Buffer settings, lut_upload;
    Image lut;
    bool history_ready = false, phase_accumulated = false;
    bool shadow_ready = false, shadow_open = false, shadow_recorded = false;
    bool shadow_initialized = false, shadow_layout_recorded = false;
    float shadow_depth_span = 0;
    int history_index = 0, shadow_light_index = -1;
    scene_effects::TemporalState temporal;
    std::vector<scene_effects::Clip> shadow_clip;
    std::vector<scene_effects::Clip> shadow_caster_clip;
    const std::vector<TemporalTriangleClip> no_motion;

    Impl(Device& device, VkSampleCountFlagBits count, bool temporalAA, bool directionalShadows, bool agxView)
        : d(device), samples(count), taa(temporalAA), shadows(directionalShadows), agx(agxView) {}

    ~Impl() {
        clear_size();
        shadow.clear(d);
        for (const auto p : {shadow_back,shadow_front}) if (p) d.DestroyPipeline(d.device,p,nullptr);
        for (auto pass : {shadow_pass, temporal_pass, display_pass, alpha_pass}) {
            if (pass.pipeline) d.DestroyPipeline(d.device, pass.pipeline, nullptr);
            if (pass.pass) d.DestroyRenderPass(d.device, pass.pass, nullptr);
        }
        if (pool) d.DestroyDescriptorPool(d.device, pool, nullptr);
        for (auto layout : {temporal_layout, display_layout})
            if (layout) d.DestroyPipelineLayout(d.device, layout, nullptr);
        for (auto layout : {scene_set_layout, temporal_set_layout, display_set_layout})
            if (layout) d.DestroyDescriptorSetLayout(d.device, layout, nullptr);
        for (auto value : {nearest, compare})
            if (value) d.DestroySampler(d.device, value, nullptr);
    }

    void clear_size() {
        for (auto& h : history) h.clear(d);
        offline.clear(d);
        alpha.clear(d);
        extent = {};
        history_ready = phase_accumulated = false;
        temporal.reset();
    }

    void allocate_sets(VkDescriptorSetLayout layout, VkDescriptorSet* dst, std::uint32_t count) {
        const VkDescriptorSetLayout layouts[]{layout, layout};
        VkDescriptorSetAllocateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        info.descriptorPool = pool;
        info.descriptorSetCount = count;
        info.pSetLayouts = layouts;
        check(d.AllocateDescriptorSets(d.device, &info, dst), "Vulkan effects descriptor allocation");
    }

    void bind_images(VkDescriptorSet set, const VkDescriptorImageInfo* images, std::uint32_t count) {
        VkWriteDescriptorSet writes[4]{};
        for (std::uint32_t i = 0; i < count; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &images[i];
        }
        d.UpdateDescriptorSets(d.device, count, writes, 0, nullptr);
    }

    void init(VkPipelineLayout shadowLayout, const VkPipelineVertexInputStateCreateInfo& shadowInput,
              bool authored_cull,bool painted_color) {
        nearest = sampler(d, false);
        const bool scene_effects = taa || shadows;
        const std::uint32_t display_count = taa ? 2 : 1;
        const std::uint32_t display_bindings = agx ? 2 : 1;
        const VkDescriptorPoolSize sizes[]{
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, (shadows ? 2u : 0u) + (taa ? 8u : 0u) +
                                                       display_count * display_bindings},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}
        };
        VkDescriptorPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_info.maxSets = (scene_effects ? 1u : 0u) + (taa ? 2u : 0u) + display_count;
        pool_info.poolSizeCount = scene_effects ? 2 : 1;
        pool_info.pPoolSizes = sizes;
        check(d.CreateDescriptorPool(d.device, &pool_info, nullptr, &pool), "Vulkan effects descriptor pool creation");
        const VkDescriptorSetLayoutBinding textures[]{texture_binding(0), texture_binding(1),
                                                      texture_binding(2), texture_binding(3)};
        display_set_layout = descriptor_layout(d, textures, display_bindings);
        display_layout = pipeline_layout(d, display_set_layout, sizeof(DisplayConstants));
        allocate_sets(display_set_layout, display_sets, display_count);
        if (agx) {
            const VkExtent3D size{agx_lut_edge, agx_lut_edge, agx_lut_edge};
            // R occupies the least significant 10 bits of each shared packed texel.
            lut = d.image(size, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                          VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            lut_upload = d.buffer(sizeof(agx_lut), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            std::memcpy(lut_upload.mapped, agx_lut, sizeof(agx_lut));
            lut_upload.flush();
        }
        if (scene_effects) {
            const VkDescriptorSetLayoutBinding scene_bindings[]{texture_binding(0),
                {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                 VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},texture_binding(2)};
            scene_set_layout = descriptor_layout(d, scene_bindings + (shadows ? 0 : 1), shadows ? 3 : 1);
            allocate_sets(scene_set_layout, &scene_set, 1);
            settings = d.buffer(sizeof(EffectSettings), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            const VkDescriptorBufferInfo buffer_info{settings.buffer, 0, sizeof(EffectSettings)};
            VkWriteDescriptorSet write{};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = scene_set;
            write.dstBinding = 1;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            write.pBufferInfo = &buffer_info;
            d.UpdateDescriptorSets(d.device, 1, &write, 0, nullptr);
        }
        if (shadows) {
            compare = sampler(d, true);
            shadow.color = d.image(shadow_extent, shadow_depth,
                                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                   VK_IMAGE_ASPECT_DEPTH_BIT);
            const auto desc = attachment(shadow_depth, depth_read, VK_ATTACHMENT_LOAD_OP_CLEAR);
            shadow_pass.pass = render_pass(d, &desc, 1, true);
            shadow.framebuffer = framebuffer(d, shadow_pass.pass, shadow_extent, &shadow.color.view, 1);
            const auto vertex=painted_color?code(spv::shadow_color_vert):code(spv::shadow_vert);
            const auto fragment=painted_color?code(spv::shadow_color_frag):code(spv::shadow_frag);
            shadow_pass.pipeline = pipeline(d,shadow_pass.pass,shadowLayout,vertex,fragment,0,&shadowInput);
            if (authored_cull) {
                shadow_back=pipeline(d,shadow_pass.pass,shadowLayout,vertex,fragment,0,&shadowInput,ShaderCullMode::Back);
                shadow_front=pipeline(d,shadow_pass.pass,shadowLayout,vertex,fragment,0,&shadowInput,ShaderCullMode::Front);
            }
            const VkDescriptorImageInfo image_info{compare, shadow.color.view, depth_read};
            bind_images(scene_set, &image_info, 1);
            const VkDescriptorImageInfo raw_depth{nearest,shadow.color.view,depth_read};
            VkWriteDescriptorSet raw{};
            raw.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            raw.dstSet=scene_set;
            raw.dstBinding=2;
            raw.descriptorCount=1;
            raw.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            raw.pImageInfo=&raw_depth;
            d.UpdateDescriptorSets(d.device,1,&raw,0,nullptr);
        }
        if (taa) {
            temporal_set_layout = descriptor_layout(d, textures, 4);
            temporal_layout = pipeline_layout(d, temporal_set_layout, sizeof(TemporalConstants));
            allocate_sets(temporal_set_layout, temporal_sets, 2);
            const VkAttachmentDescription desc[]{attachment(linear_color, shader_read),
                                                 attachment(history_state, shader_read)};
            temporal_pass.pass = render_pass(d, desc, 2, false);
            const auto frag = samples == VK_SAMPLE_COUNT_1_BIT ? code(spv::temporal_frag) : code(spv::temporal_ms_frag);
            temporal_pass.pipeline = pipeline(d, temporal_pass.pass, temporal_layout,
                                              code(spv::effects_fullscreen_vert), frag, 2);
        }
    }

    void check_size(VkExtent2D size) const {
        constexpr auto temporal_budget = 384ull * 1024 * 1024;
        if (taa && std::uint64_t(size.width) * size.height * (16 * std::uint32_t(samples) + 32) > temporal_budget)
            throw std::runtime_error("Vulkan temporal history exceeds the 384 MiB attachment budget");
    }

    void resize(VkExtent2D size, VkImageView sceneColor, VkImageView sceneMotion) {
        check_size(size);
        clear_size();
        if (taa) {
            for (auto& h : history) {
                h.color = d.image(size, linear_color, sample_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
                h.state = d.image(size, history_state, sample_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
                const VkImageView views[]{h.color.view, h.state.view};
                h.framebuffer = framebuffer(d, temporal_pass.pass, size, views, 2);
            }
            for (int i = 0; i < 2; ++i) {
                const VkDescriptorImageInfo views[]{{nearest, sceneColor, shader_read},
                    {nearest, sceneMotion, shader_read}, {nearest, history[i].color.view, shader_read},
                    {nearest, history[i].state.view, shader_read}};
                bind_images(temporal_sets[i], views, 4);
            }
        }
        for (int i = 0; i < (taa ? 2 : 1); ++i) {
            const VkDescriptorImageInfo views[]{{nearest, taa ? history[i].color.view : sceneColor, shader_read},
                                                {nearest, lut.view, shader_read}};
            bind_images(display_sets[i], views, agx ? 2 : 1);
        }
        extent = size;
    }

    void begin_phase(VkCommandBuffer cmd) {
        phase_accumulated = false;
        shadow_open = shadow_recorded = shadow_layout_recorded = false;
        if (settings.buffer) {
            EffectSettings value{};
            value.flags[0] = shadow_light_index;
            value.shadow_depth_span[0] = shadow_depth_span;
            if (taa) {
                value.jitter = temporal.jitter({int(extent.width), int(extent.height)});
                value.flags[1] = temporal.motion_stream;
            }
            std::memcpy(settings.mapped, &value, sizeof(value));
            settings.flush();
        }
        if (shadows && shadow_light_index<0 && !shadow_initialized) {
            auto barrier=image_barrier(shadow.color.image,VK_IMAGE_LAYOUT_UNDEFINED,depth_read,0,VK_ACCESS_SHADER_READ_BIT);
            barrier.subresourceRange.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
            d.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                0,0,nullptr,0,nullptr,1,&barrier);
            shadow_layout_recorded=true;
        }
        if (taa && !history_ready) {
            // Descriptors must match image layout even when historyValid=0 and
            // the shader does not fetch their (intentionally undefined) texels.
            VkImageMemoryBarrier barriers[4];
            for (int i = 0; i < 2; ++i) {
                barriers[i * 2] = image_barrier(history[i].color.image, VK_IMAGE_LAYOUT_UNDEFINED,
                                                shader_read, 0, VK_ACCESS_SHADER_READ_BIT);
                barriers[i * 2 + 1] = image_barrier(history[i].state.image, VK_IMAGE_LAYOUT_UNDEFINED,
                                                    shader_read, 0, VK_ACCESS_SHADER_READ_BIT);
            }
            d.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 4, barriers);
        }
        if (lut_upload.buffer) {
            constexpr auto upload_layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            const auto before = image_barrier(lut.image, VK_IMAGE_LAYOUT_UNDEFINED, upload_layout,
                                              0, VK_ACCESS_TRANSFER_WRITE_BIT);
            d.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &before);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {agx_lut_edge, agx_lut_edge, agx_lut_edge};
            d.CmdCopyBufferToImage(cmd, lut_upload.buffer, lut.image, upload_layout, 1, &region);
            const auto after = image_barrier(lut.image, upload_layout, shader_read,
                                             VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
            d.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &after);
        }
    }

    void accumulate(VkCommandBuffer cmd) {
        const auto& next = history[1 - history_index];
        const float width = float(extent.width), height = float(extent.height);
        const auto jitter = temporal.jitter({int(extent.width), int(extent.height)});
        const TemporalConstants constants{top_left(temporal.moving, height), top_left(temporal.rejected, height),
            {jitter[0] * width * .5f, -jitter[1] * height * .5f}, int(samples), temporal.valid};
        start_pass(d, cmd, temporal_pass.pass, next.framebuffer, extent, temporal_pass.pipeline, {{0, 0}, extent});
        d.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, temporal_layout, 0, 1,
                                &temporal_sets[history_index], 0, nullptr);
        d.CmdPushConstants(cmd, temporal_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
        d.CmdDraw(cmd, 3, 1, 0, 0);
        d.CmdEndRenderPass(cmd);
        phase_accumulated = true;
    }

    ShaderCode display_shader() const {
        const bool ms = !taa && samples != VK_SAMPLE_COUNT_1_BIT;
        if (agx) return ms ? code(spv::display_agx_ms_frag) : code(spv::display_agx_frag);
        return ms ? code(spv::display_ms_frag) : code(spv::display_frag);
    }

    void ensure_display_pass(Pass& pass, VkFormat format) {
        if (!pass.pass) {
            const auto desc = attachment(format, transfer_src);
            pass.pass = render_pass(d, &desc, 1, false);
        }
        if (!pass.pipeline)
            pass.pipeline = pipeline(d, pass.pass, display_layout, code(spv::effects_fullscreen_vert),
                                     display_shader(), 1);
    }

    void draw_display(VkCommandBuffer cmd, const Pass& pass, VkFramebuffer target, VkRect2D area,
                      int mode, float exposure) {
        const auto displayed_index = phase_accumulated ? 1 - history_index : history_index;
        const DisplayConstants constants{taa ? 1 : int(samples), mode, exposure};
        start_pass(d, cmd, pass.pass, target, extent, pass.pipeline, area);
        d.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, display_layout, 0, 1,
                                &display_sets[displayed_index], 0, nullptr);
        d.CmdPushConstants(cmd, display_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
        d.CmdDraw(cmd, 3, 1, 0, 0);
        d.CmdEndRenderPass(cmd);
    }

    VkImage display_to_image(VkCommandBuffer cmd, Pass& pass, Target& target, VkFormat format,
                             VkRect2D area, int mode, float exposure) {
        ensure_display_pass(pass, format);
        if (!target.color.image) target.color = d.image(extent, format, transfer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
        if (!target.framebuffer) target.framebuffer = framebuffer(d, pass.pass, extent, &target.color.view, 1);
        draw_display(cmd, pass, target.framebuffer, area, mode, exposure);
        return target.color.image;
    }
};

Effects::Effects(Device& d, VkSampleCountFlagBits samples, bool taa, bool shadows, bool agx,
                 VkPipelineLayout shadowLayout, const VkPipelineVertexInputStateCreateInfo& shadowInput,
                 bool authored_cull,bool painted_color)
    : impl_(std::make_unique<Impl>(d, samples, taa, shadows, agx)) {
    impl_->init(shadowLayout, shadowInput, authored_cull,painted_color);
}
Effects::~Effects() = default;
VkDescriptorSetLayout Effects::scene_layout() const { return impl_->scene_set_layout; }
VkDescriptorSet Effects::scene_set() const { return impl_->scene_set; }
void Effects::check_size(VkExtent2D size) const { impl_->check_size(size); }
void Effects::resize(VkExtent2D size, VkImageView sceneColor, VkImageView sceneMotion) {
    impl_->resize(size, sceneColor, sceneMotion);
}
void Effects::begin_frame(const RenderScene& scene, const CameraView& view, const Camera& camera, bool final,
                          scene_effects::ShadowPositions positions, bool camera_capture) {
    auto& s = *impl_;
    s.shadow_ready = false;
    if (s.taa) {
        if (final) s.temporal.reset();
        else s.temporal.begin(scene, view, camera, s.shadows);
    }
    if (s.shadows) {
        s.shadow_clip.clear();
        s.shadow_caster_clip.clear();
        s.shadow_depth_span=0;
        s.shadow_light_index = scene_effects::shadow_light(scene);
        if (s.shadow_light_index < 0 || !scene_effects::shadow_receiver_present(scene,view,camera_capture)) {
            s.shadow_light_index = -1;
            return;
        }
        const scene_effects::LightFit fit(scene, scene_effects::light_at(scene,s.shadow_light_index).direction,positions,camera_capture);
        if (fit.inv_half[0] == 0) {
            s.shadow_light_index = -1;
            return;
        }
        s.shadow_depth_span=float(2.0/fit.inv_half[2]);
        s.shadow_clip.reserve(scene.triangles.size() * 3);
        if (!positions.caster.empty()) s.shadow_caster_clip.reserve(scene.triangles.size()*3);
        for (std::size_t tri=0;tri<scene.triangles.size();++tri) {
            const auto& triangle=scene.triangles[tri];
            const bool receives=scene_effects::receives_shadow(scene,triangle,camera_capture);
            const bool casts=scene_effects::casts_shadow(scene,triangle,camera_capture);
            for (std::size_t corner=0;corner<3;++corner) {
                const auto camera_clip=receives || casts ?
                    fit.clip(positions.point(scene,tri,corner,!receives),receives) : scene_effects::Clip{};
                s.shadow_clip.push_back(camera_clip);
                if (!positions.caster.empty()) {
                    const auto caster_clip=casts && receives && positions.distinct(scene,tri) ?
                        fit.clip(positions.point(scene,tri,corner,true),false) : camera_clip;
                    s.shadow_caster_clip.push_back(caster_clip);
                }
            }
        }
    }
}
const std::vector<scene_effects::Clip>& Effects::shadow_vertices() const { return impl_->shadow_clip; }
const std::vector<scene_effects::Clip>& Effects::shadow_caster_vertices() const { return impl_->shadow_caster_clip; }
const std::vector<Effects::TemporalTriangleClip>& Effects::previous_clip() const {
    return impl_->temporal.motion_stream ? impl_->temporal.previous_clip : impl_->no_motion;
}
void Effects::begin_phase(VkCommandBuffer cmd) { impl_->begin_phase(cmd); }
bool Effects::begin_shadow(VkCommandBuffer cmd) {
    auto& s = *impl_;
    // All subpixel phases of a final frame see the same light-space geometry.
    if (!s.shadows || s.shadow_ready || s.shadow_light_index<0) return false;
    VkClearValue clear{};
    clear.depthStencil = {0, 0};
    start_pass(s.d, cmd, s.shadow_pass.pass, s.shadow.framebuffer, shadow_extent, s.shadow_pass.pipeline,
               {{0, 0}, shadow_extent}, &clear);
    s.shadow_open = true;
    s.active_shadow_pipeline = s.shadow_pass.pipeline;
    return true;
}
VkPipeline Effects::make_cutout_shadow_pipeline(VkPipelineLayout layout, const VkPipelineVertexInputStateCreateInfo& input,
    const ShaderStageArtifact& vertex, const ShaderStageArtifact& fragment, ShaderCullMode cull) {
    const ShaderCode v{vertex.spirv.data(),vertex.spirv.size()*sizeof(std::uint32_t)};
    const ShaderCode f{fragment.spirv.data(),fragment.spirv.size()*sizeof(std::uint32_t)};
    return pipeline(impl_->d,impl_->shadow_pass.pass,layout,v,f,0,&input,cull);
}
void Effects::shadow_bind(VkCommandBuffer cmd, ShaderCullMode mode, VkPipeline cutout) {
    auto& s=*impl_;
    const auto p=cutout ? cutout :
        mode==ShaderCullMode::Back ? s.shadow_back : mode==ShaderCullMode::Front ? s.shadow_front : s.shadow_pass.pipeline;
    if (!p) throw std::logic_error("no shadow pipeline for authored cull state");
    if (p==s.active_shadow_pipeline) return;
    s.d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,p);
    s.active_shadow_pipeline=p;
}
void Effects::end_shadow(VkCommandBuffer cmd) {
    auto& s = *impl_;
    if (!s.shadow_open) return;
    s.d.CmdEndRenderPass(cmd);
    s.shadow_open = false;
    s.shadow_recorded = true;
}
void Effects::accumulate(VkCommandBuffer cmd) { if (impl_->taa) impl_->accumulate(cmd); }
VkImage Effects::display(VkCommandBuffer cmd, VkRect2D area, float exposure) {
    return impl_->display_to_image(cmd, impl_->display_pass, impl_->offline, readback_color, area, 0, exposure);
}
VkImage Effects::display_alpha(VkCommandBuffer cmd, VkRect2D area) {
    return impl_->display_to_image(cmd, impl_->alpha_pass, impl_->alpha, VK_FORMAT_R8_UNORM, area, 2, 1);
}
void Effects::phase_complete() {
    auto& s = *impl_;
    s.lut_upload = {};
    s.history_ready = true;
    s.shadow_ready = s.shadow_ready || s.shadow_recorded;
    s.shadow_initialized = s.shadow_initialized || s.shadow_recorded || s.shadow_layout_recorded;
    if (s.phase_accumulated) {
        s.history_index = 1 - s.history_index;
        s.temporal.advance();
        s.phase_accumulated = false;
    }
}
void Effects::reset_temporal_history() { impl_->temporal.reset(); }
bool Effects::temporal_pending() const { return impl_->taa && impl_->temporal.remaining > 0; }

} // namespace domiro::vk
