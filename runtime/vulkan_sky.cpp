#include "vulkan_sky.hpp"

#include "scene.hpp"
#include "shaders/effects_fullscreen_vert.inc"
#include "shaders/sky_environment_filter_frag.inc"

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

namespace domiro::vulkan_sky {
namespace {
using namespace vk;
constexpr VkImageLayout sampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr VkImageLayout color_attachment = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto target_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
constexpr unsigned radiance_extent = 256;
constexpr unsigned radiance_levels = 9; // 256 down to one texel.
constexpr float radiance_border = 4.0f / radiance_extent;
constexpr unsigned environment_tile = 128;
constexpr unsigned environment_layers = 8; // Matches sky_environment_oct.glsl.
constexpr std::size_t sky_lights = 4;
using F4 = std::array<float, 4>;

struct SkyState {
    F4 eye_time{}, right_tan{}, up_tan{}, forward{};
    std::array<F4, sky_lights> light_direction{}, light_color{};
    ShaderValues values{};
};
struct alignas(16) DrawState {
    F4 inv_size{}; // vec2 + std430 padding
    F4 oct_border{};
    std::array<std::int32_t, 4> pass{};
};
static_assert(sizeof(SkyState) == 448 && sizeof(DrawState) == 48);

enum Slot : unsigned { Black, White, CubeQuarter, CubeHalf, Cube, ScreenQuarter, ScreenHalf, Screen, Count };
enum Set : unsigned { CubeQuarterSet, CubeHalfSet, CubeSet, ScreenQuarterSet, ScreenHalfSet, ScreenSet, SetCount };

struct Target {
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    Image image;
    VkImageView color_view{};
    VkExtent2D extent{};
    void reset(Device& d) noexcept {
        if (framebuffer) d.DestroyFramebuffer(d.device, framebuffer, nullptr);
        framebuffer = VK_NULL_HANDLE;
        if (color_view) d.DestroyImageView(d.device, color_view, nullptr);
        color_view = VK_NULL_HANDLE;
        image = {};
        extent = {};
    }
    void resize(Device& d, VkRenderPass pass, VkExtent2D size, unsigned levels = 1) {
        if (size.width == extent.width && size.height == extent.height) return;
        reset(d);
        const auto usage = target_usage | (levels > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0);
        image = d.image(size, scene_color, usage, VK_IMAGE_ASPECT_COLOR_BIT, VK_SAMPLE_COUNT_1_BIT, levels);
        if (levels > 1) {
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = image.image;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = scene_color;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            check(d.CreateImageView(d.device, &view, nullptr, &color_view), "create sky radiance render view");
        }
        const VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0,
            pass, 1, color_view ? &color_view : &image.view, size.width, size.height, 1};
        check(d.CreateFramebuffer(d.device, &info, nullptr, &framebuffer), "create sky framebuffer");
        extent = size;
    }
};

VkRenderPass make_texture_pass(Device& d) {
    const VkAttachmentDescription attachment{0, scene_color, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
        VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, sampled};
    const VkAttachmentReference color{0, color_attachment};
    const VkSubpassDescription subpass{0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, nullptr, 1, &color};
    const VkSubpassDependency dependencies[]{
        {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 0}
    };
    const VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0,
        1, &attachment, 1, &subpass, 2, dependencies};
    VkRenderPass pass{};
    check(d.CreateRenderPass(d.device, &info, nullptr, &pass), "create sky render pass");
    return pass;
}

VkPipeline make_pipeline(Device& d, VkRenderPass pass, VkPipelineLayout layout, VkSampleCountFlagBits samples,
                         bool motion, const uint32_t* words, std::size_t bytes) {
    VkShaderModule vertex{}, fragment{};
    try {
        const auto& vertex_words = vulkan_scene::spirv::effects_fullscreen_vert;
        vertex = d.shader(vertex_words, sizeof(vertex_words));
        fragment = d.shader(words, bytes);
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main"}
        };
        const VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        const VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            nullptr, 0, 1, nullptr, 1};
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1;
        const VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            nullptr, 0, samples};
        const VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState output[2]{};
        output[0].colorWriteMask = output[1].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                                            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        const VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            nullptr, 0, VK_FALSE, VK_LOGIC_OP_COPY, motion ? 2u : 1u, output};
        const VkDynamicState dynamic_states[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            nullptr, 0, 2, dynamic_states};
        const VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr, 0,
            2, stages, &input, &assembly, nullptr, &viewport, &raster, &ms, &depth, &blend, &dynamic, layout, pass};
        VkPipeline pipeline{};
        check(d.CreateGraphicsPipelines(d.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline), "create sky graphics pipeline");
        d.DestroyShaderModule(d.device, fragment, nullptr);
        d.DestroyShaderModule(d.device, vertex, nullptr);
        return pipeline;
    } catch (...) {
        if (fragment) d.DestroyShaderModule(d.device, fragment, nullptr);
        if (vertex) d.DestroyShaderModule(d.device, vertex, nullptr);
        throw;
    }
}

bool feature(const ShaderBytecode& code, std::string_view name) {
    const auto value = code.metadata.find(name);
    return value != code.metadata.end() && value->second == "1";
}

VkExtent2D reduced(VkExtent2D size, unsigned divisor) {
    return {std::max(1u, size.width / divisor), std::max(1u, size.height / divisor)};
}

} // namespace

struct Pass::State {
    Device& d;
    std::shared_ptr<const ShaderBytecode> code;
    std::array<Target, Screen> targets;
    std::array<VkDescriptorSet, SetCount> sets{};
    VkRenderPass texture_pass{};
    VkPipeline main_pipeline{}, texture_pipeline{};
    VkPipelineLayout layout{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    VkSampler sampler{};
    Buffer state;
    Target environment;
    VkPipeline environment_pipeline{};
    VkPipelineLayout environment_filter_layout{};
    VkDescriptorSetLayout environment_set_layout{};
    VkDescriptorPool environment_pool{};
    std::array<VkDescriptorSet,2> environment_sets{};
    VkExtent2D extent{};
    SkyState prepared{};
    bool cached{};
    bool half{}, quarter{}, uses_time{}, pending{};

    explicit State(Device& device) : d(device) {}
    ~State() {
        if (main_pipeline) d.DestroyPipeline(d.device, main_pipeline, nullptr);
        if (environment_pipeline) d.DestroyPipeline(d.device, environment_pipeline, nullptr);
        if (environment_filter_layout) d.DestroyPipelineLayout(d.device, environment_filter_layout, nullptr);
        if (environment_pool) d.DestroyDescriptorPool(d.device, environment_pool, nullptr);
        if (environment_set_layout) d.DestroyDescriptorSetLayout(d.device, environment_set_layout, nullptr);
        environment.reset(d);
        if (texture_pipeline) d.DestroyPipeline(d.device, texture_pipeline, nullptr);
        if (layout) d.DestroyPipelineLayout(d.device, layout, nullptr);
        if (pool) d.DestroyDescriptorPool(d.device, pool, nullptr);
        if (set_layout) d.DestroyDescriptorSetLayout(d.device, set_layout, nullptr);
        if (sampler) d.DestroySampler(d.device, sampler, nullptr);
        for (auto& target : targets) target.reset(d);
        if (texture_pass) d.DestroyRenderPass(d.device, texture_pass, nullptr);
    }

    void init(VkRenderPass main, VkSampleCountFlagBits samples, bool temporal, const SkyProgram& sky, bool lighting) {
        code = sky.code;
        if (!code || code->mode != ShaderMode::Sky) throw std::invalid_argument("sky binding requires a sky program");
        const auto* plain = code->find_stage(ShaderBackend::Vk, "fragment", 0);
        const auto* visible = code->find_stage(ShaderBackend::Vk, "fragment", temporal ? 1u : 0u);
        if (!plain || plain->spirv.empty() || !visible || visible->spirv.empty()) {
            throw std::invalid_argument("sky program is missing a required Vulkan fragment stage");
        }
        VkFormatProperties props{};
        d.GetPhysicalDeviceFormatProperties(d.physical, scene_color, &props);
        constexpr auto required = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                  VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if ((props.optimalTilingFeatures & required) != required)
            throw std::runtime_error("sky host requires linearly sampled Vulkan HDR render targets");
        half = feature(*code, "half");
        quarter = feature(*code, "quarter");
        uses_time = feature(*code, "usesTime");
        texture_pass = make_texture_pass(d);
        state = d.buffer(sizeof(SkyState), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        constexpr std::array types{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER};
        std::array<VkDescriptorSetLayoutBinding, types.size()> bindings{};
        for (unsigned i = 0; i < bindings.size(); ++i) bindings[i] = {i, types[i], 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        const VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
            unsigned(bindings.size()), bindings.data()};
        check(d.CreateDescriptorSetLayout(d.device, &di, nullptr, &set_layout), "create sky descriptor layout");
        const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(DrawState)};
        const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set_layout, 1, &push};
        check(d.CreatePipelineLayout(d.device, &li, nullptr, &layout), "create sky pipeline layout");
        const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SetCount},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, SetCount * 3}, {VK_DESCRIPTOR_TYPE_SAMPLER, SetCount}};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, SetCount, 3, sizes};
        check(d.CreateDescriptorPool(d.device, &pi, nullptr, &pool), "create sky descriptor pool");
        std::array<VkDescriptorSetLayout, SetCount> layouts{};
        layouts.fill(set_layout);
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool,
            SetCount, layouts.data()};
        check(d.AllocateDescriptorSets(d.device, &ai, sets.data()), "allocate sky descriptors");
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        si.maxLod = float(radiance_levels - 1);
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(d.CreateSampler(d.device, &si, nullptr, &sampler), "create sky sampler");
        texture_pipeline = make_pipeline(d, texture_pass, layout, VK_SAMPLE_COUNT_1_BIT, false,
            plain->spirv.data(), plain->spirv.size() * sizeof(uint32_t));
        main_pipeline = make_pipeline(d, main, layout, samples, temporal,
            visible->spirv.data(), visible->spirv.size() * sizeof(uint32_t));
        if (lighting) init_environment();
    }

    void init_environment() {
        const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
            VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        const VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
        check(d.CreateDescriptorSetLayout(d.device, &di, nullptr, &environment_set_layout), "create sky environment layout");
        constexpr VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 3 * sizeof(float)};
        const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &environment_set_layout, 1, &push};
        check(d.CreatePipelineLayout(d.device, &li, nullptr, &environment_filter_layout), "create sky environment filter layout");
        constexpr VkDescriptorPoolSize entry{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 2, 1, &entry};
        check(d.CreateDescriptorPool(d.device, &pi, nullptr, &environment_pool), "create sky environment descriptor pool");
        const VkDescriptorSetLayout layouts[]{environment_set_layout, environment_set_layout};
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, environment_pool, 2, layouts};
        check(d.AllocateDescriptorSets(d.device, &ai, environment_sets.data()), "allocate sky environment descriptors");
        environment.resize(d, texture_pass, {environment_tile, environment_tile * environment_layers});
        write_environment(1, environment.image.view);
        const auto& words = vulkan_scene::spirv::sky_environment_filter_frag;
        environment_pipeline = make_pipeline(d, texture_pass, environment_filter_layout, VK_SAMPLE_COUNT_1_BIT,
            false, words, sizeof(words));
    }

    void write_environment(unsigned index, VkImageView view) {
        const VkDescriptorImageInfo image{sampler, view, sampled};
        const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, environment_sets[index],
            0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image};
        d.UpdateDescriptorSets(d.device, 1, &write, 0, nullptr);
    }

    void write(Set target, Slot radiance, Slot half_image, Slot quarter_image) {
        const VkDescriptorBufferInfo buffer{state.buffer, 0, sizeof(SkyState)};
        const VkDescriptorImageInfo images[]{
            {VK_NULL_HANDLE, targets[radiance].image.view, sampled},
            {VK_NULL_HANDLE, targets[half_image].image.view, sampled},
            {VK_NULL_HANDLE, targets[quarter_image].image.view, sampled},
            {sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
        };
        std::array<VkWriteDescriptorSet, 5> writes{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[target], 0, 0, 1,
            VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &buffer};
        for (unsigned i = 1; i < writes.size(); ++i) {
            writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[target], i, 0, 1,
                i == 4 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &images[i-1]};
        }
        d.UpdateDescriptorSets(d.device, unsigned(writes.size()), writes.data(), 0, nullptr);
    }

    void resize(VkExtent2D next) {
        if (next.width == extent.width && next.height == extent.height) return;
        extent = {};
        cached = false;
        const auto make = [&](Slot slot, VkExtent2D dimensions) { targets[slot].resize(d, texture_pass, dimensions); };
        make(Black, {1,1});
        make(White, {1,1});
        targets[Cube].resize(d, texture_pass, {radiance_extent,radiance_extent}, radiance_levels);
        if (environment_pipeline) write_environment(0, targets[Cube].image.view);
        if (quarter) {
            make(CubeQuarter, reduced(targets[Cube].extent, 4));
            make(ScreenQuarter, reduced(next, 4));
        }
        if (half) {
            make(CubeHalf, reduced(targets[Cube].extent, 2));
            make(ScreenHalf, reduced(next, 2));
        }
        if (quarter) write(CubeQuarterSet, Black, Black, Black);
        if (half) write(CubeHalfSet, Black, Black, quarter ? CubeQuarter : Black);
        write(CubeSet, Black, half ? CubeHalf : Black, quarter ? CubeQuarter : Black);
        if (quarter) write(ScreenQuarterSet, Cube, White, White);
        if (half) write(ScreenHalfSet, Cube, White, quarter ? ScreenQuarter : White);
        write(ScreenSet, Cube, half ? ScreenHalf : White, quarter ? ScreenQuarter : White);
        extent = next;
    }

    void prepare(VkExtent2D next, const RenderScene& scene, const Camera& camera, float elapsed_seconds) {
        if (!scene.sky || scene.sky->code != code) throw std::invalid_argument("sky program changed during Vulkan session");
        resize(next);
        const auto rows = CameraView(camera, {int(next.width), int(next.height)}).projection_rows();
        const auto row = [&](unsigned n) {
            const unsigned i = n * 4;
            return F4{float(rows[i]), float(rows[i+1]), float(rows[i+2]), float(rows[i+3])};
        };
        SkyState packed{};
        packed.eye_time = row(0);
        packed.eye_time[3] = uses_time ? elapsed_seconds : 0;
        // Godot draws a distant directional background even for orthographic
        // cameras, deriving the angular span from the projection coefficients.
        packed.right_tan = row(1);
        packed.up_tan = row(2);
        packed.forward = row(3);
        std::size_t slot = 0;
        for (std::size_t i = 0; i <= scene.additional_lights.size() && slot < sky_lights; ++i) {
            const auto& item = i == 0 ? scene.light : scene.additional_lights[i-1];
            if (item.kind != SceneLightKind::Directional) continue;
            const auto [x, y, z] = item.direction;
            const auto [r, g, b] = item.color;
            const double len = std::sqrt(double(x)*x + double(y)*y + double(z)*z);
            if (len > 0 && std::isfinite(len)) packed.light_direction[slot] = {float(x/len), float(y/len), float(z/len), item.intensity};
            const auto degrees = item.angular_diameter_degrees;
            if (!(degrees >= 0 && degrees <= max_directional_light_angular_diameter_degrees))
                throw std::invalid_argument("invalid sky light angular diameter");
            constexpr float radians_per_degree = 0.01745329251994329577f;
            packed.light_color[slot++] = {r, g, b, degrees * radians_per_degree};
        }
        packed.values = pack_shader_values(*scene.sky, &scene.shader_globals);
        if (cached && std::memcmp(&prepared, &packed, sizeof(packed)) == 0) return;
        prepared = packed;
        cached = false; // Only cache after the synchronous submission completes.
        std::memcpy(state.mapped, &packed, sizeof(packed));
        state.flush();
        pending = true;
    }

    void bind_draw(VkCommandBuffer cmd, VkPipeline pipeline, Set set, VkExtent2D size, bool cube,
                   int divisor, bool visible) {
        d.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        d.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[set], 0, nullptr);
        // Same normalized border at all octahedral resolutions: the smallest
        // pass has a one-texel border and the full image has four.
        const DrawState push{{1.0f/size.width, 1.0f/size.height, 0, 0},
            {radiance_border, 1-2*radiance_border, radiance_border, 1-2*radiance_border}, {int(cube), divisor, 0, int(visible)}};
        d.CmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        d.CmdDraw(cmd, 3, 1, 0, 0);
    }

    void begin_texture(VkCommandBuffer cmd, const Target& target, float clear_value = 0) {
        const auto size = target.extent;
        const VkRect2D area{{0,0}, size};
        VkClearValue clear{};
        clear.color = {{clear_value, clear_value, clear_value, 1.0f}};
        const VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
            texture_pass, target.framebuffer, area, 1, &clear};
        d.CmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    }
    void texture(VkCommandBuffer cmd, Slot slot, Set set, bool cube, int divisor) {
        begin_texture(cmd, targets[slot]);
        const auto size = targets[slot].extent;
        const VkRect2D area{{0,0}, size};
        const VkViewport viewport{0,0,float(size.width),float(size.height),0,1};
        d.CmdSetViewport(cmd, 0, 1, &viewport);
        d.CmdSetScissor(cmd, 0, 1, &area);
        bind_draw(cmd, texture_pipeline, set, size, cube, divisor, false);
        d.CmdEndRenderPass(cmd);
    }
    void filter_radiance(VkCommandBuffer cmd) {
        constexpr auto src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        constexpr auto dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        constexpr auto transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto fragment = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr auto read = VK_ACCESS_TRANSFER_READ_BIT, write = VK_ACCESS_TRANSFER_WRITE_BIT;
        constexpr VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        const auto image = targets[Cube].image.image;
        const auto barrier = [&](unsigned level, unsigned count, VkImageLayout from, VkImageLayout to,
                                 VkPipelineStageFlags source, VkPipelineStageFlags target, VkAccessFlags a, VkAccessFlags b) {
            const VkImageMemoryBarrier info{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, a, b,
                from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, {aspect, level, count, 0, 1}};
            d.CmdPipelineBarrier(cmd, source, target, 0, 0, nullptr, 0, nullptr, 1, &info);
        };
        barrier(0, 1, sampled, src, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, transfer,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, read);
        barrier(1, radiance_levels - 1, VK_IMAGE_LAYOUT_UNDEFINED, dst, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, transfer, 0, write);
        for (unsigned level = 1; level < radiance_levels; ++level) {
            const int side = int(radiance_extent >> level);
            const VkImageBlit region{{aspect, level - 1, 0, 1}, {{0,0,0}, {side*2,side*2,1}},
                                     {aspect, level, 0, 1}, {{0,0,0}, {side,side,1}}};
            d.CmdBlitImage(cmd, image, src, image, dst, 1, &region, VK_FILTER_LINEAR);
            if (level + 1 < radiance_levels) barrier(level, 1, dst, src, transfer, transfer, write, read);
        }
        barrier(0, radiance_levels - 1, src, sampled, transfer, fragment, read | write, VK_ACCESS_SHADER_READ_BIT);
        barrier(radiance_levels - 1, 1, dst, sampled, transfer, fragment, write, VK_ACCESS_SHADER_READ_BIT);
    }
    void filter_environment(VkCommandBuffer cmd) {
        if (!environment_pipeline) return;
        begin_texture(cmd, environment);
        const VkRect2D area{{0,0}, environment.extent};
        const VkViewport viewport{0,0,float(area.extent.width),float(area.extent.height),0,1};
        d.CmdSetViewport(cmd, 0, 1, &viewport);
        d.CmdSetScissor(cmd, 0, 1, &area);
        d.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, environment_pipeline);
        d.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, environment_filter_layout, 0, 1,
            &environment_sets[0], 0, nullptr);
        constexpr float push[]{radiance_border, 1 - 2*radiance_border, float(environment_tile)};
        d.CmdPushConstants(cmd, environment_filter_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
        d.CmdDraw(cmd, 3, 1, 0, 0);
        d.CmdEndRenderPass(cmd);
    }
    void record(VkCommandBuffer cmd) {
        if (!pending) return;
        begin_texture(cmd, targets[Black]);
        d.CmdEndRenderPass(cmd);
        begin_texture(cmd, targets[White], 1);
        d.CmdEndRenderPass(cmd);
        if (quarter) texture(cmd, CubeQuarter, CubeQuarterSet, true, 4);
        if (half) texture(cmd, CubeHalf, CubeHalfSet, true, 2);
        texture(cmd, Cube, CubeSet, true, 1);
        filter_radiance(cmd);
        filter_environment(cmd);
        if (quarter) texture(cmd, ScreenQuarter, ScreenQuarterSet, false, 4);
        if (half) texture(cmd, ScreenHalf, ScreenHalfSet, false, 2);
        pending = false;
    }
};

Pass::Pass(Device& d, VkRenderPass main, VkSampleCountFlagBits samples, bool temporal, const SkyProgram& program, bool environment)
    : impl_(std::make_unique<State>(d)) { impl_->init(main, samples, temporal, program, environment); }
Pass::~Pass() = default;
void Pass::prepare(VkExtent2D extent, const RenderScene& scene, const Camera& camera, float elapsed_seconds) {
    impl_->prepare(extent, scene, camera, elapsed_seconds);
}
void Pass::record(VkCommandBuffer cmd) { impl_->record(cmd); }
void Pass::draw(VkCommandBuffer cmd) { impl_->bind_draw(cmd, impl_->main_pipeline, ScreenSet, impl_->extent, false, 1, true); }
void Pass::submitted() noexcept { impl_->cached = !impl_->pending; }
VkImageView Pass::environment_view() const noexcept { return impl_->environment.image.view; }
VkDescriptorSetLayout Pass::environment_layout() const noexcept { return impl_->environment_set_layout; }
VkDescriptorSet Pass::environment_set() const noexcept { return impl_->environment_sets[1]; }

} // namespace domiro::vulkan_sky
