#include "gpu_vulkan.hpp"
#include "vulkan_device.hpp"
#include "vulkan_canvas_pass.hpp"
#include "vulkan_effects.hpp"
#include "vulkan_geometry.hpp"
#include "scene_shader_texture.hpp"
#include "scene_texture_residency.hpp"
#include "scene_stencil.hpp"
#include "vulkan_blit.hpp"
#include "vulkan_fog.hpp"
#include "vulkan_particles.hpp"
#include "vulkan_authored_trails.hpp"
#include "vulkan_screen_snapshot.hpp"
#include "vulkan_depth_snapshot.hpp"
#include "vulkan_normal_roughness.hpp"
#include "vulkan_msaa_owners.hpp"
#include "shaders/effects_owner_resolve_frag.inc"
#include "shaders/scene_owner_vert.inc"
#include "shaders/scene_shadow_owner_vert.inc"
#include "shaders/scene_owner_0_frag.inc"
#include "shaders/scene_owner_1_frag.inc"
#include "shaders/scene_owner_2_frag.inc"
#include "shaders/scene_owner_3_frag.inc"
#include "shaders/scene_owner_4_frag.inc"
#include "shaders/scene_owner_5_frag.inc"
#include "shaders/scene_owner_6_frag.inc"
#include "shaders/scene_owner_7_frag.inc"
#include "vulkan_skin_diffusion.hpp"
#include "shaders/scene_opaque_surface_0_frag.inc"
#include "shaders/scene_opaque_surface_1_frag.inc"
#include "shaders/scene_opaque_surface_2_frag.inc"
#include "shaders/scene_opaque_surface_3_frag.inc"
#include "shaders/scene_opaque_surface_4_frag.inc"
#include "shaders/scene_opaque_surface_5_frag.inc"
#include "shaders/scene_opaque_surface_6_frag.inc"
#include "shaders/scene_opaque_surface_7_frag.inc"
#include "vulkan_sky.hpp"
#include "vulkan_room_reflection.hpp"
#include "scene_reflection.hpp"
#include "local_shadow_vk_pass.hpp"
#include "shaders/shadow_capture_frag.inc"
#include "shaders/scene_vert.inc"
#include "shaders/scene_points_vert.inc"
#include "shaders/scene_pick_points_vert.inc"
#include "shaders/scene_shadow_points_vert.inc"
#include "shaders/scene_temporal_points_vert.inc"
#include "shaders/scene_shadow_temporal_points_vert.inc"
#include "shaders/scene_fog_frag.inc"
#include "shaders/scene_shadow_fog_frag.inc"
#include "shaders/scene_frag.inc"
#include "shaders/scene_pick_vert.inc"
#include "shaders/scene_pick_frag.inc"
#include "shaders/scene_stencil_frag.inc"
#include "shaders/scene_pick_color_frag.inc"
#include "shaders/scene_pick_color_vert.inc"
#include "shaders/scene_pick_color_points_vert.inc"
#include "shaders/scene_shadow_vert.inc"
#include "shaders/scene_shadow_frag.inc"
#include "shaders/scene_temporal_vert.inc"
#include "shaders/scene_temporal_frag.inc"
#include "shaders/scene_shadow_temporal_vert.inc"
#include "shaders/scene_shadow_temporal_frag.inc"
#include "shaders/scene_ambient_frag.inc"
#include "shaders/scene_shadow_ambient_frag.inc"
#include "shaders/scene_temporal_ambient_frag.inc"
#include "shaders/scene_shadow_temporal_ambient_frag.inc"
#include "shaders/scene_fog_ambient_frag.inc"
#include "shaders/scene_shadow_fog_ambient_frag.inc"
#include "shaders/scene_local_frag.inc"
#include "shaders/scene_shadow_local_frag.inc"
#include "shaders/scene_temporal_local_frag.inc"
#include "shaders/scene_shadow_temporal_local_frag.inc"
#include "shaders/scene_local_ambient_frag.inc"
#include "shaders/scene_shadow_local_ambient_frag.inc"
#include "shaders/scene_temporal_local_ambient_frag.inc"
#include "shaders/scene_shadow_temporal_local_ambient_frag.inc"
#include "shaders/scene_local_fog_frag.inc"
#include "shaders/scene_shadow_local_fog_frag.inc"
#include "shaders/scene_local_fog_ambient_frag.inc"
#include "shaders/scene_shadow_local_fog_ambient_frag.inc"
#include "shaders/shadow_local_vert.inc"
#include "shaders/shadow_frag.inc"
#include "shaders/shadow_color_frag.inc"
#include "shaders/shadow_local_color_vert.inc"
#include "shaders/particle_model_vert.inc"
#include "shaders/particle_image_frag.inc"
#include "shaders/particle_image_fog_frag.inc"

#include <algorithm>
#include <cstring>
#include <map>
#include <thread>
#include <tuple>
#include <utility>

namespace domiro {
namespace {
using namespace vk;
using namespace vulkan_scene;
using Rect = VulkanRenderRect;
constexpr auto scene_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
constexpr auto depth_usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
constexpr auto depth_aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr auto stencil_depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
constexpr auto stencil_depth_aspects = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
constexpr auto color_aspect = VK_IMAGE_ASPECT_COLOR_BIT;
constexpr auto pick_format = VK_FORMAT_R32_UINT;
constexpr auto copy_src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr auto color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto sampled_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

VkExtent2D check_extent(int width, int height, int samples) {
    if (width < 1 || height < 1 || width > max_extent || height > max_extent ||
        uint64_t(width) * height > max_pixels) throw std::invalid_argument("invalid frame size");
    if (samples > 1 && uint64_t(width) * height * (12u * samples + 4) > 256u * 1024 * 1024)
        throw std::invalid_argument("Vulkan multisample attachments exceed 256 MiB");
    return {static_cast<uint32_t>(width),static_cast<uint32_t>(height)};
}
Rect full_rect(VkExtent2D extent) { return {0,0,int(extent.width),int(extent.height)}; }
VkRect2D render_area(Rect r) { return {{r.x,r.y},{uint32_t(r.width),uint32_t(r.height)}}; }
void check_rect(Rect r, VkExtent2D extent) {
    if (r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0 ||
        uint64_t(r.x)+r.width > extent.width || uint64_t(r.y)+r.height > extent.height)
        throw std::invalid_argument("Vulkan readback region is outside the frame");
}
bool same_size(VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; }
void validate_scene(const RenderScene& s,const WebTextureFrames* frames=nullptr) {
    if (s.textures.size() > max_scene_textures || s.materials.size() > max_scene_materials ||
        s.triangles.size() > max_scene_triangles) throw std::invalid_argument("scene exceeds Vulkan size limits");
    validate_scene_texture_data(s,frames);
    validate_spatial_shader_textures(s);
    for (const auto& m : s.materials) {
        for (const auto i : {m.base_texture,m.lightmap,m.normal_texture})
            if (i < -1 || (i >= 0 && std::size_t(i) >= s.textures.size())) throw std::invalid_argument("invalid scene texture index");
        for (const auto f : m.base_color) if (!(f >= 0 && f <= 1)) throw std::invalid_argument("invalid material color");
        if (m.base_sampler) (void)material_sampler_info(*m.base_sampler);
        validate_toon_ramp(m.toon_ramp);
        validate_fragment_program(m.fragment);
        validate_mask_cutout(m);
        validate_toon_outline(m);
        validate_toon_interior_ink(m);
    }
}
void validate_options(const RenderOptions& o, bool flat) {
    if (!o.vertex_shader.empty() || !o.fragment_shader.empty())
        throw std::invalid_argument("trusted custom GLSL shaders require explicit OpenGL selection");
    if (flat && (o.temporal_aa || o.agx || o.directional_shadows))
        throw std::invalid_argument("temporal AA, directional shadows, and AgX require a lit scene");
    (void)inherited_sampler(o.texture_filter);
}
const RenderOptions& checked(const RenderOptions& o, bool flat) { validate_options(o,flat); return o; }

using StageMask = VkPipelineStageFlags;
void image_barrier(Device& d, VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                   StageMask src, StageMask dst, VkAccessFlags read, VkAccessFlags write,
                   uint32_t first = 0, uint32_t levels = 1) {
    const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, read, write,
        from,to,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,image,{color_aspect,first,levels,0,1}};
    d.CmdPipelineBarrier(cmd,src,dst,0,0,nullptr,0,nullptr,1,&barrier);
}

struct Target {
    Device& d;
    VkExtent2D extent{};
    Image color, depth, motion;
    VkFramebuffer fb = VK_NULL_HANDLE;
    bool sampled_depth=false;
    explicit Target(Device& device) : d(device) {}
    ~Target() { reset(); }
    void reset() noexcept {
        if (fb) d.DestroyFramebuffer(d.device,std::exchange(fb,VK_NULL_HANDLE),nullptr);
        color = {}; depth = {}; motion = {}; extent = {};
        sampled_depth=false;
    }
    void resize(VkRenderPass pass, VkExtent2D size, VkSampleCountFlagBits samples, bool taa, bool picking,
                bool sample_depth=false, bool screen_snapshot=false, bool depth_snapshot=false, bool stencil=false) {
        const bool keep_color=fb && same_size(size,extent);
        if (keep_color && sampled_depth==depth_snapshot) return;
        if (!keep_color) {
            reset();
            color = d.image(size,picking?pick_format:scene_color,
                picking ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT :
                    scene_usage | (screen_snapshot?VkImageUsageFlags(VK_IMAGE_USAGE_TRANSFER_SRC_BIT):0u),color_aspect,samples);
            if (taa) motion = d.image(size,scene_motion,scene_usage,color_aspect,samples);
        }
        auto fresh_depth=d.image(size,stencil?stencil_depth_format:scene_depth,depth_usage |
            (sample_depth?VkImageUsageFlags(VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT):0u) |
            (depth_snapshot?VkImageUsageFlags(VK_IMAGE_USAGE_SAMPLED_BIT):0u),
            stencil?VkImageAspectFlags(stencil_depth_aspects):VkImageAspectFlags(depth_aspect),samples);
        const VkImageView views[]{color.view,fresh_depth.view,motion.view};
        const VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,taa?3u:2u,views,
            size.width,size.height,1};
        VkFramebuffer next{};
        check(d.CreateFramebuffer(d.device,&fi,nullptr,&next),"create scene framebuffer");
        if (fb) d.DestroyFramebuffer(d.device,fb,nullptr);
        fb=next;
        depth=std::move(fresh_depth);
        sampled_depth=depth_snapshot;
        extent = size;
    }
};

VkRenderPass render_pass(Device& d, VkSampleCountFlagBits samples, bool taa, bool picking, bool sample_depth=false,
                         bool split_snapshots=false, bool resume=false, bool stencil=false) {
    const auto final = picking ? copy_src : sampled_layout;
    const auto attachment = [&](VkFormat format, VkImageLayout layout, bool store) {
        return VkAttachmentDescription{0,format,samples,resume?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_CLEAR,
            store?VK_ATTACHMENT_STORE_OP_STORE:VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,resume?layout:VK_IMAGE_LAYOUT_UNDEFINED,layout};
    };
    auto depth = attachment(stencil?stencil_depth_format:scene_depth,
        sample_depth?VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        sample_depth||split_snapshots);
    if (stencil) depth.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
    if (stencil && sample_depth) depth.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
    const VkAttachmentDescription atts[]{attachment(picking?pick_format:scene_color,final,true),depth,attachment(scene_motion,final,true)};
    const VkAttachmentReference color_refs[]{{0,color_layout},{2,color_layout}};
    const VkAttachmentReference depth_ref{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription sp{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,taa?2u:1u,color_refs,nullptr,&depth_ref,0,nullptr};
    const VkSubpassDependency deps[]{
        {VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
            0,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,0},
        {0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            (sample_depth?VkPipelineStageFlags(VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT):0u),
            VkPipelineStageFlags(picking?VK_PIPELINE_STAGE_TRANSFER_BIT:VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                (sample_depth?VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT:0)),
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                (sample_depth?VkAccessFlags(VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT):0u),
            VkAccessFlags(picking?VK_ACCESS_TRANSFER_READ_BIT:sample_depth?
                VK_ACCESS_INPUT_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT:VK_ACCESS_SHADER_READ_BIT),
            sample_depth?VK_DEPENDENCY_BY_REGION_BIT:0u}};
    // Both passes must remain compatible with the same pipelines/framebuffer.
    // The resumed pass loads depth as well as color and optional motion.
    const VkSubpassDependency snapshot_dependencies[]{
        {VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,0},
        {0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT,0}};
    const VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,taa?3u:2u,atts,1,&sp,2,
        split_snapshots?snapshot_dependencies:deps};
    VkRenderPass out = VK_NULL_HANDLE;
    check(d.CreateRenderPass(d.device,&ci,nullptr,&out),"create scene render pass");
    return out;
}

constexpr VkFormat shadow_capture_format=VK_FORMAT_R32G32B32A32_SFLOAT;
VkRenderPass make_shadow_capture_pass(Device& d) {
    VkImageFormatProperties format_properties{};
    check(d.GetPhysicalDeviceImageFormatProperties(d.physical,shadow_capture_format,VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,0,&format_properties),
        "check RGBA32F authored vertex capture support");
    const VkAttachmentDescription attachment{0,shadow_capture_format,VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,copy_src};
    const VkAttachmentReference ref{0,color_layout};
    const VkSubpassDescription subpass{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,1,&ref,nullptr,nullptr,0,nullptr};
    const VkSubpassDependency dep{0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,0};
    const VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,1,&attachment,1,&subpass,1,&dep};
    VkRenderPass pass{};
    check(d.CreateRenderPass(d.device,&ci,nullptr,&pass),"create authored vertex capture pass");
    return pass;
}

constexpr VkVertexInputBindingDescription bindings[]{
    {0,sizeof(PoseVertex),VK_VERTEX_INPUT_RATE_VERTEX},{1,sizeof(UvVertex),VK_VERTEX_INPUT_RATE_VERTEX},
    {2,sizeof(Float4),VK_VERTEX_INPUT_RATE_VERTEX},{3,sizeof(scene_effects::Clip),VK_VERTEX_INPUT_RATE_VERTEX},
    {4,sizeof(Float4),VK_VERTEX_INPUT_RATE_VERTEX}};
constexpr VkVertexInputAttributeDescription attributes[]{
    {0,0,VK_FORMAT_R32G32B32A32_SFLOAT,offsetof(PoseVertex,position)},
    {1,0,VK_FORMAT_R32G32B32A32_SFLOAT,offsetof(PoseVertex,normal)},
    {2,1,VK_FORMAT_R32G32_SFLOAT,offsetof(UvVertex,base)},{3,1,VK_FORMAT_R32G32_SFLOAT,offsetof(UvVertex,bake)},
    {4,2,VK_FORMAT_R32G32B32A32_SFLOAT,0},{5,3,VK_FORMAT_R32G32B32A32_SFLOAT,0},
    {6,4,VK_FORMAT_R32G32B32A32_SFLOAT,0}};
constexpr VkVertexInputBindingDescription pick_bindings[]{bindings[0],bindings[1]};
constexpr VkVertexInputAttributeDescription pick_attributes[]{attributes[0],attributes[2],attributes[3]};
constexpr VkVertexInputBindingDescription shadow_bindings[]{bindings[1],bindings[3]};
constexpr VkVertexInputAttributeDescription shadow_attributes[]{attributes[2],attributes[5]};
constexpr VkVertexInputBindingDescription local_binding{5,sizeof(ShaderLocalVertex),VK_VERTEX_INPUT_RATE_VERTEX};
constexpr VkVertexInputAttributeDescription local_position{7,5,VK_FORMAT_R32G32B32_SFLOAT,offsetof(ShaderLocalVertex,position)};
constexpr VkVertexInputAttributeDescription local_normal{8,5,VK_FORMAT_R32G32B32_SFLOAT,offsetof(ShaderLocalVertex,normal)};
constexpr VkVertexInputBindingDescription authored_bindings[]{bindings[0],bindings[1],bindings[2],local_binding};
constexpr VkVertexInputAttributeDescription authored_attributes[]{
    attributes[0],attributes[1],attributes[2],attributes[3],attributes[4],local_position,local_normal};
constexpr VkVertexInputBindingDescription authored_temporal_bindings[]{bindings[0],bindings[1],bindings[2],bindings[4],local_binding};
constexpr VkVertexInputAttributeDescription authored_temporal_attributes[]{
    attributes[0],attributes[1],attributes[2],attributes[3],attributes[4],attributes[6],local_position,local_normal};
constexpr VkVertexInputBindingDescription authored_shadow_bindings[]{bindings[0],bindings[1],bindings[2],bindings[3],local_binding};
constexpr VkVertexInputAttributeDescription authored_shadow_attributes[]{
    attributes[0],attributes[1],attributes[2],attributes[3],attributes[4],attributes[5],local_position,local_normal};
constexpr VkVertexInputBindingDescription authored_all_bindings[]{
    bindings[0],bindings[1],bindings[2],bindings[3],bindings[4],local_binding};
constexpr VkVertexInputAttributeDescription authored_all_attributes[]{
    attributes[0],attributes[1],attributes[2],attributes[3],attributes[4],attributes[5],attributes[6],local_position,local_normal};
constexpr VkVertexInputBindingDescription authored_pick_bindings[]{bindings[1],local_binding};
constexpr VkVertexInputAttributeDescription authored_pick_attributes[]{attributes[2],attributes[3],local_position,local_normal};
constexpr VkVertexInputAttributeDescription cutout_shadow_attributes[]{attributes[2],attributes[3],attributes[5]};
constexpr VkVertexInputBindingDescription local_cutout_shadow_bindings[]{bindings[1],bindings[3],local_binding};
constexpr VkVertexInputAttributeDescription local_cutout_shadow_attributes[]{
    attributes[2],attributes[3],attributes[5],local_position,local_normal};
constexpr VkVertexInputBindingDescription local_atlas_position_binding{3,sizeof(Vec3),VK_VERTEX_INPUT_RATE_VERTEX};
constexpr VkVertexInputAttributeDescription local_atlas_position{5,3,VK_FORMAT_R32G32B32_SFLOAT,0};
constexpr VkVertexInputBindingDescription local_atlas_bindings[]{bindings[1],local_atlas_position_binding};
constexpr VkVertexInputAttributeDescription local_atlas_attributes[]{attributes[2],local_atlas_position};
constexpr VkVertexInputAttributeDescription local_atlas_cutout_attributes[]{attributes[2],attributes[3],local_atlas_position};
constexpr VkVertexInputBindingDescription local_atlas_displaced_bindings[]{bindings[1],local_atlas_position_binding,local_binding};
constexpr VkVertexInputAttributeDescription local_atlas_displaced_attributes[]{
    attributes[2],attributes[3],local_atlas_position,local_position,local_normal};
struct ParticleMaterialVertex {
    std::array<float,3> position;
    Float4 normal; // W marks a missing authored normal, as for two-sided scene face normals.
    std::array<float,2> uv,uv2;
};
constexpr VkVertexInputBindingDescription particle_model_bindings[]{{0,sizeof(ParticleMaterialVertex),VK_VERTEX_INPUT_RATE_VERTEX}};
constexpr VkVertexInputAttributeDescription particle_model_attributes[]{
    {0,0,VK_FORMAT_R32G32B32_SFLOAT,offsetof(ParticleMaterialVertex,position)},
    {1,0,VK_FORMAT_R32G32B32A32_SFLOAT,offsetof(ParticleMaterialVertex,normal)},
    {2,0,VK_FORMAT_R32G32_SFLOAT,offsetof(ParticleMaterialVertex,uv)},
    {3,0,VK_FORMAT_R32G32_SFLOAT,offsetof(ParticleMaterialVertex,uv2)}};
constexpr std::uint32_t particle_state_set=4;
struct ParticleMaterialDraw { DrawPass pass; float size; };
static_assert(sizeof(ParticleMaterialDraw)==8 && offsetof(ParticleMaterialDraw,size)==4);
constexpr std::uint32_t shader_model_offset=16;
constexpr std::uint32_t shader_model_size=16*sizeof(float);
constexpr std::uint32_t shader_instance_custom_offset=shader_model_offset+shader_model_size;
constexpr std::uint32_t shader_scene_push_size=shader_instance_custom_offset+sizeof(MeshChannelValue);

template<size_t N,size_t M> VkPipelineVertexInputStateCreateInfo input(const VkVertexInputBindingDescription (&bb)[N],
                                                                      const VkVertexInputAttributeDescription (&aa)[M]) {
    return {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,nullptr,0,uint32_t(N),bb,uint32_t(M),aa};
}

// Vulkan default attributes use a one-value, zero-stride stream. Painted
// attributes read the immutable corner stream with the same binding number.
// Aliasing an existing bound attribute avoids a default COLOR allocation
// for stock programs. Unpainted COLOR is bypassed by the material uniform.
constexpr unsigned stock_color_input = 1u << mesh_channel_count;
struct MeshVertexInput {
    std::array<VkVertexInputBindingDescription,16> bindings;
    std::array<VkVertexInputAttributeDescription,16> attributes;
    void apply(VkPipelineVertexInputStateCreateInfo& vi,unsigned mask,unsigned painted) {
        if (!mask) return;
        std::copy_n(vi.pVertexBindingDescriptions,vi.vertexBindingDescriptionCount,bindings.begin());
        std::copy_n(vi.pVertexAttributeDescriptions,vi.vertexAttributeDescriptionCount,attributes.begin());
        if (mask & stock_color_input) {
            if (painted & 1u) mask |= 1u;
            else if (!(mask & 1u)) {
                auto alias = vi.pVertexAttributeDescriptions[0];
                alias.location = 9;
                attributes[vi.vertexAttributeDescriptionCount++] = alias;
            }
        }
        for (std::uint32_t lane=0;lane<mesh_channel_count;++lane) if (mask&(1u<<lane)) {
            bindings[vi.vertexBindingDescriptionCount++]={6+lane,painted&(1u<<lane)?uint32_t(mesh_channel_stride(lane)):0,
                VK_VERTEX_INPUT_RATE_VERTEX};
            const auto format=lane==bone_indices_lane ? VK_FORMAT_R16G16B16A16_UINT :
                lane==bone_weights_lane ? VK_FORMAT_R16G16B16A16_UNORM : VK_FORMAT_R32G32B32A32_SFLOAT;
            attributes[vi.vertexAttributeDescriptionCount++]={9+lane,6+lane,format,0};
        }
        vi.pVertexBindingDescriptions=bindings.data();
        vi.pVertexAttributeDescriptions=attributes.data();
    }
};
struct Shader {
    Device& d;
    VkShaderModule handle;
    Shader(Device& dev, const uint32_t* data, size_t bytes) : d(dev),handle(d.shader(data,bytes)) {}
    ~Shader() { d.DestroyShaderModule(d.device,handle,nullptr); }
};
struct Shaders { const uint32_t* vert; size_t vert_bytes; const uint32_t* frag; size_t frag_bytes; };
#define DOMIRO_VK_SHADERS(v,f) {spirv::v,sizeof(spirv::v),spirv::f,sizeof(spirv::f)}
Shaders select_shaders(bool shadow, bool temporal, bool pick, bool environment = false) {
    if (pick) return DOMIRO_VK_SHADERS(scene_pick_vert,scene_pick_frag);
    if (environment) {
        if (shadow && temporal) return DOMIRO_VK_SHADERS(scene_shadow_temporal_vert,scene_shadow_temporal_ambient_frag);
        if (shadow) return DOMIRO_VK_SHADERS(scene_shadow_vert,scene_shadow_ambient_frag);
        if (temporal) return DOMIRO_VK_SHADERS(scene_temporal_vert,scene_temporal_ambient_frag);
        return DOMIRO_VK_SHADERS(scene_vert,scene_ambient_frag);
    }
    if (shadow && temporal) return DOMIRO_VK_SHADERS(scene_shadow_temporal_vert,scene_shadow_temporal_frag);
    if (shadow) return DOMIRO_VK_SHADERS(scene_shadow_vert,scene_shadow_frag);
    if (temporal) return DOMIRO_VK_SHADERS(scene_temporal_vert,scene_temporal_frag);
    return DOMIRO_VK_SHADERS(scene_vert,scene_frag);
}
Shaders select_local_shaders(bool shadow, bool temporal, bool environment) {
    if (environment) {
        if (shadow && temporal) return DOMIRO_VK_SHADERS(scene_shadow_temporal_vert,scene_shadow_temporal_local_ambient_frag);
        if (shadow) return DOMIRO_VK_SHADERS(scene_shadow_vert,scene_shadow_local_ambient_frag);
        if (temporal) return DOMIRO_VK_SHADERS(scene_temporal_vert,scene_temporal_local_ambient_frag);
        return DOMIRO_VK_SHADERS(scene_vert,scene_local_ambient_frag);
    }
    if (shadow && temporal) return DOMIRO_VK_SHADERS(scene_shadow_temporal_vert,scene_shadow_temporal_local_frag);
    if (shadow) return DOMIRO_VK_SHADERS(scene_shadow_vert,scene_shadow_local_frag);
    if (temporal) return DOMIRO_VK_SHADERS(scene_temporal_vert,scene_temporal_local_frag);
    return DOMIRO_VK_SHADERS(scene_vert,scene_local_frag);
}
Shaders select_opaque_surface_shaders(bool shadow,bool environment,bool local) {
    using namespace vulkan_scene::spirv;
    const auto entry=[&](const auto& frag) {
        return Shaders{shadow?scene_shadow_vert:scene_vert,
            shadow?sizeof(scene_shadow_vert):sizeof(scene_vert),frag,sizeof(frag)};
    };
    switch (unsigned(shadow)|(unsigned(environment)<<1)|(unsigned(local)<<2)) {
    case 0: return entry(scene_opaque_surface_0_frag);
    case 1: return entry(scene_opaque_surface_1_frag);
    case 2: return entry(scene_opaque_surface_2_frag);
    case 3: return entry(scene_opaque_surface_3_frag);
    case 4: return entry(scene_opaque_surface_4_frag);
    case 5: return entry(scene_opaque_surface_5_frag);
    case 6: return entry(scene_opaque_surface_6_frag);
    default: return entry(scene_opaque_surface_7_frag);
    }
}
Shaders select_owner_shaders(bool shadow,bool environment,bool local) {
    using namespace vulkan_scene::spirv;
    const auto entry=[&](const auto& frag) {
        return Shaders{shadow?scene_shadow_owner_vert:scene_owner_vert,
            shadow?sizeof(scene_shadow_owner_vert):sizeof(scene_owner_vert),frag,sizeof(frag)};
    };
    switch (unsigned(shadow)|(unsigned(environment)<<1)|(unsigned(local)<<2)) {
    case 0: return entry(scene_owner_0_frag);
    case 1: return entry(scene_owner_1_frag);
    case 2: return entry(scene_owner_2_frag);
    case 3: return entry(scene_owner_3_frag);
    case 4: return entry(scene_owner_4_frag);
    case 5: return entry(scene_owner_5_frag);
    case 6: return entry(scene_owner_6_frag);
    default: return entry(scene_owner_7_frag);
    }
}
#undef DOMIRO_VK_SHADERS

VkPipeline pipeline(Device& d, VkPipelineLayout layout, VkRenderPass pass, const Shader& vert,
                    const Shader& frag, VkSampleCountFlagBits samples, bool shadow, bool temporal,
                    bool pick, bool outline, bool blend, bool strict, ShaderCullMode cull = ShaderCullMode::Disabled,
                    bool authored = false, bool local = false, bool capture = false,
                    const VkPipelineVertexInputStateCreateInfo* vertex_input = nullptr, bool depth_only = false,
                    bool points = false, SpatialStencil stencil = {}, bool stamp = false,
                    unsigned mesh_channels = 0, unsigned mesh_painted = 0, bool opaque_surface = false,
                    bool wireframe = false, bool disable_depth_test = false, int fog_mask = -1,
                    SpatialColorPolicy color_policy = {}, bool suppress_color = false, bool inverted_depth = false,
                    bool write_owners = false) {
    if (wireframe && !d.fill_mode_non_solid)
        throw std::invalid_argument("Vulkan wireframe requires fillModeNonSolid");
    const VkPipelineShaderStageCreateInfo stages[]{
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vert.handle,"main",nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,frag.handle,"main",nullptr}};
    auto vi = pick ? input(pick_bindings,pick_attributes) : input(bindings,attributes);
    if (!pick && !temporal && !shadow) { vi.vertexBindingDescriptionCount=3; vi.vertexAttributeDescriptionCount=5; }
    else if (!pick && !temporal) { vi.vertexBindingDescriptionCount=4; vi.vertexAttributeDescriptionCount=6; }
    if (local) {
        if (pick || capture) vi=input(authored_pick_bindings,authored_pick_attributes);
        else if (shadow && temporal) vi=input(authored_all_bindings,authored_all_attributes);
        else if (shadow) vi=input(authored_shadow_bindings,authored_shadow_attributes);
        else if (temporal) vi=input(authored_temporal_bindings,authored_temporal_attributes);
        else vi=input(authored_bindings,authored_attributes);
    }
    if (vertex_input) vi=*vertex_input;
    if (!pick && !local && !vertex_input) mesh_channels |= stock_color_input;
    MeshVertexInput mesh_input;
    mesh_input.apply(vi,mesh_channels,mesh_painted);
    const VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        nullptr,0,(capture || points)?VK_PRIMITIVE_TOPOLOGY_POINT_LIST:VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,VK_FALSE};
    const VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType=VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode=wireframe?VK_POLYGON_MODE_LINE:VK_POLYGON_MODE_FILL;
    rs.cullMode=outline?VK_CULL_MODE_FRONT_BIT:VK_CULL_MODE_NONE;
    rs.frontFace=authored?VK_FRONT_FACE_CLOCKWISE:VK_FRONT_FACE_COUNTER_CLOCKWISE;
    if (cull != ShaderCullMode::Disabled) rs.cullMode=cull==ShaderCullMode::Back?VK_CULL_MODE_BACK_BIT:VK_CULL_MODE_FRONT_BIT;
    rs.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO; ms.rasterizationSamples=samples;
    if (color_policy.sample_coverage()) {
        if (samples==VK_SAMPLE_COUNT_1_BIT) throw std::invalid_argument("Vulkan alpha-to-coverage requires MSAA");
        ms.alphaToCoverageEnable=VK_TRUE;
        if (color_policy.samples==SpatialAlphaToCoverage::CoverageAndOne) {
            if (!d.alpha_to_one) throw std::invalid_argument("Vulkan alpha_to_coverage_and_one requires alphaToOne");
            ms.alphaToOneEnable=VK_TRUE;
        }
    }
    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType=VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable=!capture && !disable_depth_test;
    ds.depthWriteEnable=ds.depthTestEnable && !blend;
    ds.depthCompareOp=inverted_depth?VK_COMPARE_OP_LESS:
        outline||strict?VK_COMPARE_OP_GREATER:VK_COMPARE_OP_GREATER_OR_EQUAL;
    if (stamp || stencil.op==SpatialStencilOp::Read) {
        ds.stencilTestEnable=VK_TRUE;
        ds.front=ds.back={VK_STENCIL_OP_KEEP,
            stamp && stencil.op==SpatialStencilOp::Write?VK_STENCIL_OP_REPLACE:VK_STENCIL_OP_KEEP,
            stamp && stencil.op==SpatialStencilOp::WriteDepthFail?VK_STENCIL_OP_REPLACE:VK_STENCIL_OP_KEEP,
            stamp?VK_COMPARE_OP_ALWAYS:stencil.compare==SpatialStencilCompare::Equal?VK_COMPARE_OP_EQUAL:VK_COMPARE_OP_NOT_EQUAL,
            stencil.mask,stamp?uint32_t(stencil.mask):0u,stencil.reference};
        if (stamp) ds.depthWriteEnable=VK_FALSE;
    }
    // The winning opaque sample records its policy; ordinary draws reset the bit.
    if (fog_mask>=0 && ds.depthWriteEnable) {
        ds.stencilTestEnable=VK_TRUE;
        ds.front=ds.back={VK_STENCIL_OP_KEEP,VK_STENCIL_OP_REPLACE,VK_STENCIL_OP_KEEP,
            VK_COMPARE_OP_ALWAYS,1u,1u,uint32_t(fog_mask)};
    }
    // The hardware coverage mask controls which cutout samples write depth.
    // Non-cutout alpha remains depth-read-only in the transparent queue.
    if (color_policy.sample_coverage()) ds.depthWriteEnable=ds.depthTestEnable && color_policy.cutout();
    VkPipelineColorBlendAttachmentState colors[3]{};
    colors[0].colorWriteMask=colors[1].colorWriteMask=colors[2].colorWriteMask=0xf;
    if (blend) colors[0]={VK_TRUE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,0xf};
    switch (color_policy.blend) {
        case SpatialBlend::Mix:
        case SpatialBlend::Premultiplied: break;
        case SpatialBlend::Add:
        case SpatialBlend::Subtract: {
            const auto op=color_policy.blend==SpatialBlend::Add?VK_BLEND_OP_ADD:VK_BLEND_OP_REVERSE_SUBTRACT;
            colors[0]={VK_TRUE,VK_BLEND_FACTOR_SRC_ALPHA,VK_BLEND_FACTOR_ONE,op,
                VK_BLEND_FACTOR_SRC_ALPHA,VK_BLEND_FACTOR_ONE,op,0xf};
            break;
        }
        case SpatialBlend::Multiply:
            colors[0]={VK_TRUE,VK_BLEND_FACTOR_DST_COLOR,VK_BLEND_FACTOR_ZERO,VK_BLEND_OP_ADD,
                VK_BLEND_FACTOR_DST_ALPHA,VK_BLEND_FACTOR_ZERO,VK_BLEND_OP_ADD,0xf};
            break;
    }
    if (color_policy.sample_coverage())
        colors[0]={VK_TRUE,VK_BLEND_FACTOR_SRC_ALPHA,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,
            VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ZERO,VK_BLEND_OP_ADD,0xf};
    if (stamp || suppress_color) colors[0].colorWriteMask=0;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount=depth_only?0u:opaque_surface?3u:(temporal||write_owners)?2u:1u;
    cb.pAttachments=depth_only?nullptr:colors;
    constexpr VkDynamicState state[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,state};
    const VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,&vi,&ia,nullptr,
        &vs,&rs,&ms,&ds,&cb,&dy,layout,pass,0,VK_NULL_HANDLE,-1};
    VkPipeline result = VK_NULL_HANDLE;
    const auto r=d.CreateGraphicsPipelines(d.device,VK_NULL_HANDLE,1,&pi,nullptr,&result);
    if (r != VK_SUCCESS && result) d.DestroyPipeline(d.device,result,nullptr);
    check(r,"create scene graphics pipeline");
    return result;
}

struct Texture {
    Image image;
    uint32_t levels = 0;
    std::uint64_t revision = 0;
    std::shared_ptr<const CanvasRgbaFrame> web_frame;
    Buffer web_upload;
    unsigned resident_first = TextureResidencyFrame::absent;
    std::uint64_t resident_bytes = 0;
};
constexpr uint32_t normal_texture_binding = 9;
constexpr uint32_t streaming_feedback_binding = 10;
struct MaterialDescriptor {
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkImageView base = VK_NULL_HANDLE, bake = VK_NULL_HANDLE, normal = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    bool authored = false;
    bool has_streaming_feedback=false;
    std::array<VkImageView,max_spatial_samplers> spatial_views{};
    std::array<VkSampler,max_spatial_samplers> spatial_samplers{};
};
struct AuthoredPipeline {
    std::shared_ptr<const ShaderBytecode> code;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipeline pick = VK_NULL_HANDLE;
    VkPipeline stencil_stamp = VK_NULL_HANDLE, pick_stamp = VK_NULL_HANDLE;
    VkPipeline alpha_depth = VK_NULL_HANDLE;
    SpatialStencil stencil{};
    VkPipeline points = VK_NULL_HANDLE, point_pick = VK_NULL_HANDLE;
    VkPipeline capture = VK_NULL_HANDLE;
    VkPipeline shadow_cutout = VK_NULL_HANDLE;
    VkPipeline particle = VK_NULL_HANDLE;
    VkPipeline local_pipeline = VK_NULL_HANDLE;
    std::array<VkPipeline,2> opaque_surface{};
    std::array<VkPipeline,2> msaa_owners{};
    VkPipeline local_shadow_cutout = VK_NULL_HANDLE;
};
struct ParticleBatch { uint32_t material, first, count; };
constexpr ParticleMaterialVertex particle_image_corner(float x,float y) {
    const std::array<float,2> uv{x+.5f,.5f-y};
    return {{x,y,0},{0,0,1,0},uv,uv};
}
std::array<ParticleMaterialVertex,3> particle_vertices_for(const ParticleDrawTriangle& triangle) {
    const auto vec=[](const auto& v) { return Vec3{v[0],v[1],v[2]}; };
    const auto& src=triangle.vertices;
    Vec3 face{};
    if (std::any_of(src.begin(),src.end(),[&](const auto& v) { return zero(vec(v.normal)); })) {
        float winding;
        face=face_normal({vec(src[0].position),vec(src[1].position),vec(src[2].position)},{},winding);
    }
    std::array<ParticleMaterialVertex,3> out;
    for (std::size_t i=0;i<out.size();++i) {
        const auto n=vec(src[i].normal);
        const bool fallback=zero(n);
        const auto resolved=fallback?face:n;
        out[i]={src[i].position,{resolved.x,resolved.y,resolved.z,float(fallback)},src[i].uv,src[i].uv2};
    }
    return out;
}
constexpr ParticleMaterialVertex particle_image_vertices[]{
    particle_image_corner(-.5f,-.5f),particle_image_corner(.5f,-.5f),particle_image_corner(.5f,.5f),
    particle_image_corner(-.5f,-.5f),particle_image_corner(.5f,.5f),particle_image_corner(-.5f,.5f)};
constexpr std::size_t cull_slot(ShaderCullMode cull) {
    return cull==ShaderCullMode::Back?1:cull==ShaderCullMode::Front?2:0;
}
using SamplerKey = std::tuple<SamplerWrap,SamplerWrap,SamplerMin,SamplerMag>;
void pack_flat(RenderScene&, const std::vector<Triangle>&, int width, int height, const CameraView*);
TextureMipRequirements spatial_mip_requirements(const RenderScene* scene) {
    TextureMipRequirements result;
    if (!scene) return result;
    validate_scene(*scene);
    for (const auto& m:scene->materials) {
        result.srgb |= m.base_texture >= 0 && m.base_sampler && sampler_uses_mips(m.base_sampler->min_filter);
        if (!m.shader) continue;
        for (const auto& policy:m.shader->code->spatial_samplers)
            if (sampler_uses_mips(spatial_sampler_state(policy).min_filter))
                (policy.srgb?result.srgb:result.data)=true;
    }
    return result;
}
bool needs_sample_coverage(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
        return m.shader && m.shader->code->spatial_color.sample_coverage();
    });
}
bool needs_alpha_to_one(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
        return m.shader && m.shader->code->spatial_color.samples==SpatialAlphaToCoverage::CoverageAndOne;
    });
}

class Renderer {
    RenderScene flat_scene_;
    const std::vector<Triangle>* flat_input_;
public:
    Renderer(const RenderScene* source, const RenderOptions& requested, const std::vector<Triangle>* flat_input, bool auto_clip)
        : flat_input_(flat_input), scene(source?*source:flat_scene_), options(checked(requested,flat_input!=nullptr)),
          gpu(options,spatial_mip_requirements(source),source&&bool(source->fog),source&&spatial_streaming_enabled(*source),
              source&&options.msaa_samples>1&&needs_alpha_to_one(*source),
              source&&options.msaa_samples>1&&needs_sample_coverage(*source)),
          scene_target(gpu), pick_target(gpu),
          samples(sample_count(options.msaa_samples)), flat_(flat_input!=nullptr), auto_clip_(auto_clip) {
        try { setup(); ++stats.context_creations; }
        catch (...) { destroy(); throw; }
    }
    ~Renderer() { destroy(); }
    void check_thread() const {
        if (std::this_thread::get_id() != thread) throw std::runtime_error("Vulkan render session used from another thread");
    }
    const RenderScene& scene;
    const RenderOptions options;
    Device gpu;
    RenderSessionStats stats{};
    std::unique_ptr<Effects> effects;
    std::unique_ptr<vk::CanvasPass> viewport_pass;
    Target scene_target, pick_target;
    bool last_valid = false;

    void render(int width, int height, const Camera& camera, bool final, const Rect* patch = nullptr) {
        check_thread();
        last_valid = false;
        active_msaa_owners=false;
        active_normal_view = VK_NULL_HANDLE;
        active_depth_view = VK_NULL_HANDLE;
        const auto extent = check_extent(width,height,options.msaa_samples);
        if (extent.width > gpu.properties.limits.maxFramebufferWidth || extent.height > gpu.properties.limits.maxFramebufferHeight)
            throw std::invalid_argument("frame size exceeds Vulkan framebuffer limits");
        effects->check_size(extent);
        const Camera fitted_camera{};
        const auto& actual_camera=auto_clip_?fitted_camera:camera;
        const CameraView view(actual_camera,{width,height});
        try {
            if (flat_) pack_flat(flat_scene_,*flat_input_,width,height,auto_clip_?nullptr:&view);
            validate_scene(scene,options.web_texture_frames);
            geometry.prepare(scene,view,options.temporal_aa,auto_clip_);
            geometry.filter_view(scene,view,options.camera_texture_capture);
            active_msaa_owners=std::any_of(geometry.view_runs.begin(),geometry.view_runs.end(),[&](const auto& run) {
                const auto& m=scene.materials[run.slot];
                return m.shader && m.shader->code->spatial_color.sample_coverage();
            });
            if (active_msaa_owners) {
                validate_msaa_owners(extent);
                if (!msaa_owners) msaa_owners.emplace(gpu,samples,bool(sky));
            } else if (msaa_owners) msaa_owners->reset_target();
            const bool wants_normal=normal_configured && std::any_of(geometry.view_runs.begin(),geometry.view_runs.end(),[&](const auto& run) {
                const auto& m=scene.materials[run.slot];
                return m.shader && m.shader->code->reads_normal_roughness();
            });
            const bool wants_skin=skin_configured && std::any_of(geometry.view_runs.begin(),geometry.view_runs.end(),[&](const auto& run) {
                const auto& m=scene.materials[run.slot];
                return !m.blend && m.shader && m.shader->code->spatial_skin_diffusion;
            });
            if (wants_normal||wants_skin) ensure_normal_surface(extent,wants_skin);
            else reset_normal_target();
            const bool need_sampled_depth=depth_configured || wants_skin || (wants_normal && samples!=VK_SAMPLE_COUNT_1_BIT);
            if (!same_size(extent,scene_target.extent) || !target_ready || scene_target.sampled_depth!=need_sampled_depth) {
                last_display = VK_NULL_HANDLE;
                target_ready = false;
                if (fog) fog->reset_target();
                if (depth_snapshot) depth_snapshot->forget_source();
                reset_normal_target();
                if (msaa_owners) msaa_owners->reset_target();
                scene_target.resize(main_pass,extent,samples,options.temporal_aa,false,bool(fog),
                    bool(screen)||options.author_linear_capture,need_sampled_depth,stencil_enabled||fog_mask_enabled);
                if (screen) screen->resize(extent,scene_color,screen_mips);
                if (fog) fog->resize(extent,scene_target.color.view,scene_target.depth);
                effects->resize(extent,scene_target.color.view,scene_target.motion.view);
                target_ready = true;
                ++stats.framebuffer_reallocations;
            }
            if (active_msaa_owners) msaa_owners->prepare(extent,scene_target.color.view,scene_target.depth.view);
            if (wants_normal||wants_skin) {
                const bool allocate=!normal_surface->view();
                normal_surface->prepare(extent,scene_target.color.view,scene_target.depth.view);
                active_normal_view=normal_surface->view();
                if (wants_skin) {
                    if (!skin) skin.emplace(gpu);
                    skin->prepare(extent,scene_target.color.view,active_normal_view,scene_target.depth.image,
                        fog_mask_enabled?stencil_depth_format:scene_depth);
                }
                stats.opaque_surface_allocations+=allocate;
                stats.opaque_surface_backings=1;
            }
            // Same view runs also feed MASK picking; an off-mask reader must
            // not allocate a snapshot or trigger an opaque-pass break.
            if (depth_configured && std::any_of(geometry.view_runs.begin(),geometry.view_runs.end(),[&](const auto& run) {
                const auto& material=scene.materials[run.slot];
                return material.shader && material.shader->code->reads_depth();
            })) {
                if (!depth_snapshot) depth_snapshot.emplace(gpu,samples);
                depth_snapshot->prepare(extent,scene_target.depth.view);
                active_depth_view=depth_snapshot->view();
            }
            submit_base_geometry();
            // Explicit particle draws always project world-space coordinates,
            // even when ordinary geometry has been projected on the CPU.
            auto uniforms = pack_scene_uniforms(scene,view,options.agx || view.exposure()!=1,
                geometry.world || particle_layout || authored_trails);
            uniforms.controls[2]=geometry.world;
            std::memcpy(scene_ubo.mapped,&uniforms,sizeof(uniforms));
            scene_ubo.flush();
            const bool local_candidate=local_shadow::eligible(scene,view,options.camera_texture_capture);
            if (local_candidate) local_shadow::validate_programs(scene,options.camera_texture_capture);
            bool material_ready=capture_vertex_geometry(view,local_candidate,false,false);
            if (has_shadow_vertex)
                material_ready |= capture_vertex_geometry(view,local_candidate,true,material_ready);
            const scene_effects::ShadowPositions shadow_positions{captured_shadow_positions,captured_caster_positions};
            local_shadow::Plan local_plan;
            if (local_candidate)
                local_plan.prepare(scene,view,shadow_positions,options.camera_texture_capture);
            const bool local_active=local_plan.active();
            if (local_active) prepare_local_shadow(local_plan,shadow_positions);
            if (active_normal_view) ensure_opaque_surface_pipelines(local_active);
            if (active_msaa_owners) ensure_owner_pipelines(local_active);
            geometry.sort_transparency(scene,view,captured_shadow_positions);
            if (particles) particles->prepare_collision(scene);
            if (particles && !geometry.transparent.empty() && particles->needs_centers(scene.particle_tick)) {
                begin();
                particles->simulate(cmd,scene.particles,scene.particle_tick,scene.shader_globals,scene.shader_time);
                particles->record_centers(cmd);
                finish();
                particles->commit();
                particles->centers_submitted(scene.particle_tick);
            }
            effects->begin_frame(scene,view,actual_camera,final,shadow_positions,options.camera_texture_capture);
            submit_effect_geometry();
            if (sky) sky->prepare(extent,scene,actual_camera,scene.shader_time);
            const auto* layers = options.viewport_layers;
            const bool compose = !options.camera_texture_capture && layers && (!layers->post.empty() || !layers->hud.empty());
            // A patch is a fresh render, not a load of the previous attachments.
            // Keep the full viewport for projection and derivatives; restrict only
            // the clears and rasterization when all consumers are pixel-local.
            const bool partial = patch && !final && !compose && !options.temporal_aa &&
                !options.camera_texture_capture && !options.author_linear_capture &&
                !options.directional_shadows && !local_active && !sky && !fog && !screen &&
                !active_normal_view && !active_msaa_owners &&
                !feedback_rows && !particles && !blitter;
            const Rect raster = partial ? *patch : full_rect(extent);
            // Depth readers in localDamage scenes can sample +/-2 pixels.
            // Render that extra opaque neighborhood even for unchanged pixels
            // on the edge of the patch; resume transparency only inside it.
            Rect opaque=raster;
            if (partial && active_depth_view) {
                opaque.x=std::max(0,raster.x-2);
                opaque.y=std::max(0,raster.y-2);
                opaque.width=std::min(width,raster.x+raster.width+2)-opaque.x;
                opaque.height=std::min(height,raster.y+raster.height+2)-opaque.y;
            }
            const int phases = final && options.temporal_aa ? Effects::temporal_phases : 1;
            last_display = VK_NULL_HANDLE;
            for (int phase=0;phase<phases;++phase) {
                begin();
                feedback_barrier(false);
                if (!phase) {
                    if (blitter) blitter->record(cmd,scene.shader_time,scene.shader_globals);
                    if (!material_ready) prepare_materials();
                    if (local_active) record_local_shadow(local_plan);
                }
                if (particles && !phase) particles->simulate(cmd,scene.particles,scene.particle_tick,scene.shader_globals,scene.shader_time);
                effects->begin_phase(cmd);
                if (options.directional_shadows) {
                    const bool cast = effects->begin_shadow(cmd);
                    if (cast && !geometry.runs.empty()) {
                        bind_streams();
                        if (!effects->shadow_caster_vertices().empty()) {
                            constexpr VkDeviceSize offset=0;
                            gpu.CmdBindVertexBuffers(cmd,3,1,&shadow_caster.buffer,&offset);
                        }
                        for (const auto& run : geometry.runs) {
                            const auto& m=scene.materials[run.slot];
                            if (m.blend || (options.camera_texture_capture && samples_camera_texture(scene,m))) continue;
                            const auto* authored=m.shader ? find_authored(m.shader->code) : nullptr;
                            if (m.shader && !authored)
                                throw std::invalid_argument("authored shader changed during Vulkan shadow rendering");
                            const auto cutout=authored ? authored->shadow_cutout : VK_NULL_HANDLE;
                            effects->shadow_bind(cmd,m.shader?m.shader->code->cull:ShaderCullMode::Disabled,cutout);
                            scene_effects::directional_caster_spans(scene,run.first,run.count,options.camera_texture_capture,
                                [&](auto first,auto count) { draw(cutout?layout:shadow_layout,run.slot,first,count); });
                        }
                    }
                    effects->end_shadow(cmd);
                }
                if (sky) sky->record(cmd);
                if (environment) environment->record(cmd);
                if ((!active_normal_view && !active_msaa_owners) || sky) {
                    begin_pass(main_pass,scene_target,options.temporal_aa,opaque);
                    if (sky) sky->draw(cmd);
                    if (active_normal_view || active_msaa_owners) gpu.CmdEndRenderPass(cmd);
                }
                if (active_normal_view) normal_surface->begin_opaque(cmd);
                if (active_msaa_owners) msaa_owners->begin_appearance(cmd);
                draw_main(local_active,bool(active_normal_view));
                if (particles && particle_layout) particles->draw_models_opaque(
                    [&](std::size_t emitter,VkDescriptorSet state,uint32_t first_slot,uint32_t amount) {
                        draw_particle_material(emitter,state,first_slot,amount,false,VK_NULL_HANDLE);
                    });
                const bool capture_screen=screen && std::any_of(geometry.transparent.begin(),geometry.transparent.end(),[&](const auto& item) {
                    const auto& material=scene.materials[scene.triangles[item.index].material];
                    return material.shader && material.shader->code->reads_screen();
                });
                if (capture_screen || active_depth_view || active_normal_view) {
                    gpu.CmdEndRenderPass(cmd);
                    if (wants_skin) skin->record(cmd,scene_target.depth.image,
                        fog_mask_enabled?VkImageAspectFlags(stencil_depth_aspects):VkImageAspectFlags(depth_aspect),view,bool(fog));
                    if (capture_screen)
                        screen->record_copy(cmd,scene_target.color.image,sampled_layout,sampled_layout,samples);
                    if (active_depth_view)
                        depth_snapshot->record(cmd,scene_target.depth.image,depth_aspect,render_area(opaque));
                    if (active_normal_view) normal_surface->record_resolve(cmd,scene_target.depth.image);
                    if (!(wants_skin && fog)) begin_pass(snapshot_resume_pass?snapshot_resume_pass:normal_resume_pass,
                        scene_target,options.temporal_aa,raster);
                }
                if (!(wants_skin && fog)) {
                    if (stencil_enabled && !geometry.view_runs.empty()) draw_stencil_writers(false);
                    if (alpha_depth_enabled) draw_alpha_depth();
                    if (!fog) draw_surface_layers(view,VK_NULL_HANDLE,local_active);
                    gpu.CmdEndRenderPass(cmd);
                }
                if (fog) {
                    const auto* sky_code=scene.sky?scene.sky->code.get():nullptr;
                    const bool affect_background=!sky_code || sky_code->metadata.count("disableFog")==0 ||
                        sky_code->metadata.at("disableFog")!="1";
                    const auto directional=[](const SceneLight& light) { return light.kind==SceneLightKind::Directional; };
                    const auto next=std::find_if(scene.additional_lights.begin(),scene.additional_lights.end(),directional);
                    fog->begin_composite(cmd,*scene.fog,view,directional(scene.light)?&scene.light:
                        next!=scene.additional_lights.end()?&*next:nullptr,scene.shader_globals,scene.shader_time,affect_background);
                    draw_surface_layers(view,fog->scene_set(),local_active);
                    gpu.CmdEndRenderPass(cmd);
                }
                effects->accumulate(cmd);
                const bool last_phase = phase == phases-1;
                if (last_phase) feedback_barrier(true);
                bool composed = false;
                if (last_phase && !options.author_linear_capture) {
                    last_display = effects->display(cmd,render_area(raster),view.exposure());
                    if (compose) {
                        if (!viewport_pass) viewport_pass = std::make_unique<vk::CanvasPass>(gpu);
                        last_display = viewport_pass->record(cmd, last_display, extent, layers->time, layers->post, layers->hud);
                        composed = true;
                    }
                }
                finish();
                if (composed) viewport_pass->commit();
                if (active_normal_view) ++stats.opaque_surface_captures;
                if (blitter && !phase) blitter->commit();
                if (last_phase) publish_feedback();
                if (particles && !phase) particles->commit();
                if (sky) sky->submitted();
                if (environment) stats.room_reflection_uploads+=environment->submitted();
                effects->phase_complete();
                staging.clear();
                retired_images.clear();
            }
            if (final) effects->reset_temporal_history();
            last_raster = raster;
            last_valid = true;
            ++stats.frames_rendered;
            if (geometry.world) ++stats.scene_gpu_projection_frames;
        } catch (...) {
            effects->reset_temporal_history();
            // Any early recording failure may have caught incomplete texture
            // transitions. Discard the recording before retiring those images.
            if (!poisoned && cmd) gpu.ResetCommandBuffer(cmd,0);
            if (!poisoned) {
                if (blitter) blitter->cancel();
                if (particles) particles->cancel();
                if (staged_web || !staging.empty() || !retired_images.empty()) invalidate();
                geometry = {};
            }
            throw;
        }
    }

    Frame read_color(Rect region) {
        if (!last_valid || !last_display) throw std::logic_error("no Vulkan color result to read");
        check_rect(region,scene_target.extent);
        Frame out{region.width,region.height,std::vector<Pixel>(pixel_count(region))};
        read(last_display,region,sizeof(Pixel),[&](const void* pixels) {
            std::memcpy(out.pixels.data(),pixels,out.pixels.size()*sizeof(Pixel));
        });
        return out;
    }
    std::vector<std::uint16_t> read_linear_bake() {
        if (!options.author_linear_capture || !options.agx || samples!=VK_SAMPLE_COUNT_1_BIT ||
            options.temporal_aa || !last_valid) throw std::logic_error("linear bake requires a completed single-sample HDR author capture");
        const auto size=scene_target.extent;
        const VkDeviceSize bytes=VkDeviceSize(size.width)*size.height*4*sizeof(std::uint16_t);
        if (download.size<bytes) download=gpu.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        begin();
        const auto image=scene_target.color.image;
        image_barrier(gpu,cmd,image,sampled_layout,copy_src,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferImageCopy region{0,0,0,{color_aspect,0,0,1},{0,0,0},{size.width,size.height,1}};
        gpu.CmdCopyImageToBuffer(cmd,image,copy_src,download.buffer,1,&region);
        image_barrier(gpu,cmd,image,copy_src,sampled_layout,VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_SHADER_READ_BIT);
        const VkBufferMemoryBarrier ready{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_HOST_READ_BIT,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,download.buffer,0,bytes};
        gpu.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&ready,0,nullptr);
        finish();
        download.invalidate();
        const auto* words=static_cast<const std::uint16_t*>(download.mapped);
        return {words,words+bytes/sizeof(std::uint16_t)};
    }
    void read_alpha(Rect region, std::vector<uint8_t>& out) {
        check_thread();
        if (!last_valid) throw std::logic_error("read Vulkan alpha immediately after render");
        check_rect(region,scene_target.extent);
        if (region.x < last_raster.x || region.y < last_raster.y ||
            region.x+region.width > last_raster.x+last_raster.width ||
            region.y+region.height > last_raster.y+last_raster.height)
            throw std::logic_error("Vulkan alpha read outside the last rendered patch");
        out.resize(pixel_count(region));
        begin();
        const auto image=effects->display_alpha(cmd,render_area(region));
        finish();
        read(image,region,1,[&](const void* p) { std::memcpy(out.data(),p,out.size()); });
    }
    void read_pick(Rect region, std::vector<uint32_t>& owners) {
        check_thread();
        if (flat_) throw std::logic_error("flat Vulkan sessions use geometric picking");
        if (!last_valid || geometry.pose.size()/3 != scene.triangles.size())
            throw std::logic_error("read Vulkan MASK ownership immediately after render before mutating the scene");
        check_rect(region,scene_target.extent);
        if (active_msaa_owners) {
            const auto rect=render_area(region);
            const bool resolve=msaa_owners->needs_resolve(rect);
            if (resolve) {
                msaa_owners->prepare_resolve([&](VkRenderPass pass,VkPipelineLayout target) {
                    const Shader vs(gpu,spirv::effects_fullscreen_vert,sizeof(spirv::effects_fullscreen_vert));
                    const Shader fs(gpu,spirv::effects_owner_resolve_frag,sizeof(spirv::effects_owner_resolve_frag));
                    const VkPipelineVertexInputStateCreateInfo no_attributes{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
                    return pipeline(gpu,target,pass,vs,fs,VK_SAMPLE_COUNT_1_BIT,false,false,
                        true,false,false,false,ShaderCullMode::Disabled,false,false,false,&no_attributes,
                        false,false,{},false,0,0,false,false,true);
                });
            }
            owners.resize(pixel_count(region));
            read(msaa_owners->result(),region,sizeof(uint32_t),[&](const void* data) {
                std::memcpy(owners.data(),data,owners.size()*sizeof(uint32_t));
            },[&] {
                if (resolve) msaa_owners->record_resolve(cmd,rect);
            });
            if (resolve) msaa_owners->mark_resolved(rect);
            return;
        }
        const auto extent=scene_target.extent;
        // Material descriptors still point to the last rendered view's
        // viewport snapshots. The pick attachment never supplies shader depth.
        if (!pick_pass) {
            pick_pass=render_pass(gpu,VK_SAMPLE_COUNT_1_BIT,false,true,false,false,false,stencil_enabled);
            const auto shaders=select_shaders(false,false,true);
            const Shader vs(gpu,shaders.vert,shaders.vert_bytes), fs(gpu,shaders.frag,shaders.frag_bytes);
            std::optional<Shader> stamp_fs;
            if (stencil_enabled) stamp_fs.emplace(gpu,spirv::scene_stencil_frag,sizeof(spirv::scene_stencil_frag));
            pick_pipeline[0]=pipeline(gpu,layout,pick_pass,vs,fs,VK_SAMPLE_COUNT_1_BIT,false,false,true,false,false,false);
            std::optional<Shader> points_vs;
            if (point_opaque) {
                points_vs.emplace(gpu,spirv::scene_pick_points_vert,sizeof(spirv::scene_pick_points_vert));
                point_pick=pipeline(gpu,layout,pick_pass,*points_vs,fs,VK_SAMPLE_COUNT_1_BIT,false,false,true,false,false,
                    false,ShaderCullMode::Disabled,false,false,false,nullptr,false,true);
            }
            if (std::any_of(scene.materials.begin(),scene.materials.end(),
                    [](const auto& m){return m.vertex_color_as_albedo;})) {
                const Shader cvs(gpu,spirv::scene_pick_color_vert,sizeof(spirv::scene_pick_color_vert));
                const Shader cfs(gpu,spirv::scene_pick_color_frag,sizeof(spirv::scene_pick_color_frag));
                const auto make=[&](const Shader& vertex,bool points) {
                    return pipeline(gpu,layout,pick_pass,vertex,cfs,VK_SAMPLE_COUNT_1_BIT,false,false,true,false,false,
                        false,ShaderCullMode::Disabled,false,false,false,nullptr,false,points,{},false,
                        stock_color_input,mesh_painted);
                };
                color_pick=make(cvs,false);
                if (points_vs) {
                    const Shader cpvs(gpu,spirv::scene_pick_color_points_vert,sizeof(spirv::scene_pick_color_points_vert));
                    color_point_pick=make(cpvs,true);
                }
            }
            for (auto& authored : authored_pipelines) {
                const auto& code=*authored.code;
                const auto cull=code.cull;
                const auto slot=cull_slot(cull);
                if (!code.spatial_wireframe && !code.uses_vertex && !code.needs_coverage_fragment()) {
                    if (!pick_pipeline[slot])
                        pick_pipeline[slot]=pipeline(gpu,layout,pick_pass,vs,fs,VK_SAMPLE_COUNT_1_BIT,false,false,true,false,false,false,cull,true);
                    authored.pick=pick_pipeline[slot];
                    authored.point_pick=authored.points?point_pick:VK_NULL_HANDLE;
                    continue;
                }
                const auto load_stage=[&](const char* name,std::optional<Shader>& shader) {
                    const auto* stage=code.find_stage(ShaderBackend::Vk,name);
                    if (!stage || stage->spirv.empty())
                        throw std::invalid_argument(std::string("missing Vulkan Godot ")+name+" stage");
                    shader.emplace(gpu,stage->spirv.data(),stage->spirv.size()*sizeof(stage->spirv.front()));
                };
                std::optional<Shader> local_vs,coverage_fs;
                if (code.uses_vertex) load_stage("pick_vertex",local_vs);
                if (code.needs_coverage_fragment()) load_stage("pick_fragment",coverage_fs);
                authored.pick=pipeline(gpu,layout,pick_pass,local_vs?*local_vs:vs,coverage_fs?*coverage_fs:fs,VK_SAMPLE_COUNT_1_BIT,
                    false,false,true,false,false,false,cull,true,code.uses_vertex,false,nullptr,false,false,authored.stencil,false,
                    code.vertex_channels,mesh_painted,false,code.spatial_wireframe);
                if (scene_stencil::writer(authored.stencil.op))
                    authored.pick_stamp=pipeline(gpu,layout,pick_pass,local_vs?*local_vs:vs,*stamp_fs,VK_SAMPLE_COUNT_1_BIT,
                        false,false,true,false,false,false,cull,true,code.uses_vertex,false,nullptr,false,false,authored.stencil,true,
                        code.vertex_channels,mesh_painted);
                if (authored.points)
                    authored.point_pick=pipeline(gpu,layout,pick_pass,local_vs?*local_vs:*points_vs,coverage_fs?*coverage_fs:fs,
                        VK_SAMPLE_COUNT_1_BIT,false,false,true,false,false,false,ShaderCullMode::Disabled,true,
                        code.uses_vertex,false,nullptr,false,true,{},false,code.vertex_channels,mesh_painted);
            }
            ++stats.program_links;
        }
        pick_target.resize(pick_pass,extent,VK_SAMPLE_COUNT_1_BIT,false,true,false,false,false,stencil_enabled);
        begin();
        begin_pass(pick_pass,pick_target,false,region);
        if (!geometry.view_runs.empty()) {
            bind_streams();
            VkPipeline current=VK_NULL_HANDLE;
            const auto pick_draw=[&](const auto& r) {
                const auto& m=scene.materials[r.slot];
                if (shadow_composite(m) || scene_stencil::visual_only(m)) return;
                const auto* authored=m.shader?find_authored(m.shader->code):nullptr;
                if (m.shader && !authored) throw std::invalid_argument("authored shader program changed during Vulkan session");
                const bool points=scene.triangles[r.first].point_count!=0;
                const auto p=m.vertex_color_as_albedo ? (points?color_point_pick:color_pick) :
                    points?(authored?authored->point_pick:point_pick):(authored?authored->pick:pick_pipeline[0]);
                if (p!=current) gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,current=p);
                draw(layout,r.slot,r.first,r.count);
            };
            if (stencil_enabled) {
                for (const auto& r:geometry.view_runs) if (!scene.materials[r.slot].blend) pick_draw(r);
                draw_stencil_writers(true);
                current=VK_NULL_HANDLE;
                for (const auto& r:geometry.view_runs) if (scene.materials[r.slot].blend) pick_draw(r);
            } else for (const auto& r:geometry.view_runs) pick_draw(r);
        }
        gpu.CmdEndRenderPass(cmd);
        finish();
        owners.resize(pixel_count(region));
        read(pick_target.color.image,region,sizeof(uint32_t),[&](const void* p) {
            std::memcpy(owners.data(),p,owners.size()*sizeof(uint32_t));
        });
    }
    VkExtent2D extent() const { return scene_target.extent; }
    void invalidate() {
        check_thread();
        last_valid = false;
        for (auto& m : descriptors) {
            m.base = VK_NULL_HANDLE; m.bake = VK_NULL_HANDLE; m.normal = VK_NULL_HANDLE;
            m.spatial_views.fill(VK_NULL_HANDLE);
        }
        staged_web=false;
        base.clear(); bake.clear(); dummy={}; staging.clear(); retired_images.clear();
        stats.resident_texture_backings=stats.resident_texture_bytes=0;
        staged_resident_changes=staged_resident_bytes=0;
        effects->reset_temporal_history();
    }

private:
    const VkSampleCountFlagBits samples;
    const bool flat_, auto_clip_;
    const std::thread::id thread=std::this_thread::get_id();
    Geometry geometry;
    Buffer pose,uv,ink,shadow,previous,local_vertices,scene_ubo,materials_ubo,download;
    Buffer shadow_caster;
    std::array<Buffer,mesh_channel_count> mesh_streams;
    unsigned mesh_painted=0;
    VkPipeline color_pick=VK_NULL_HANDLE,color_point_pick=VK_NULL_HANDLE;
    bool zero_ink=false,zero_shadow=false,zero_previous=false;
    VkDeviceSize material_stride=0, shader_offset=0;
    Texture dummy;
    std::vector<Texture> base,bake;
    std::vector<Buffer> staging;
    std::vector<Image> retired_images;
    std::uint64_t staged_resident_changes=0, staged_resident_bytes=0;
    bool staged_web=false;
    std::vector<MaterialDescriptor> descriptors;
    std::optional<StreamingFeedbackRows> feedback_rows;
    Buffer feedback_buffer;
    VkDeviceSize feedback_stride=0;
    std::map<SamplerKey,VkSampler> sampler_cache;
    VkCommandPool commands=VK_NULL_HANDLE;
    VkCommandBuffer cmd=VK_NULL_HANDLE;
    VkFence fence=VK_NULL_HANDLE;
    VkRenderPass main_pass=VK_NULL_HANDLE,pick_pass=VK_NULL_HANDLE;
    VkRenderPass snapshot_resume_pass=VK_NULL_HANDLE;
    std::optional<ScreenSnapshot> screen;
    bool screen_mips=false;
    bool depth_configured=false;
    bool stencil_enabled=false;
    bool fog_mask_enabled=false;
    int fog_mask(bool override=false) const { return fog_mask_enabled?int(override):-1; }
    std::optional<DepthSnapshot> depth_snapshot;
    VkImageView active_depth_view=VK_NULL_HANDLE;
    bool normal_configured=false;
    bool skin_configured=false;
    std::optional<SkinDiffusion> skin;
    std::optional<NormalRoughnessSnapshot> normal_surface;
    VkImageView active_normal_view=VK_NULL_HANDLE;
    VkRenderPass normal_resume_pass=VK_NULL_HANDLE;
    std::array<VkPipeline,2> opaque_surface_pipelines{};
    bool active_msaa_owners=false;
    std::optional<MsaaOwners> msaa_owners;
    std::array<std::array<VkPipeline,2>,2> owner_stock{}; // [local shadow][transparent]
    VkRenderPass shadow_capture_pass=VK_NULL_HANDLE;
    VkFramebuffer shadow_capture_fb=VK_NULL_HANDLE;
    VkExtent2D shadow_capture_size{};
    Image shadow_capture_image;
    Buffer shadow_capture_readback;
    std::vector<Vec3> captured_shadow_positions,captured_caster_positions;
    std::optional<std::uint64_t> shadow_capture_key,caster_capture_key;
    bool has_shadow_vertex=false;
    VkPipelineLayout layout=VK_NULL_HANDLE,shadow_layout=VK_NULL_HANDLE;
    VkDescriptorSetLayout material_layout=VK_NULL_HANDLE,empty_effects_layout=VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool=VK_NULL_HANDLE;
    uint32_t spatial_sampler_slots = 0;
    VkPipeline opaque=VK_NULL_HANDLE,outline=VK_NULL_HANDLE,blend=VK_NULL_HANDLE;
    VkPipeline point_opaque=VK_NULL_HANDLE,point_pick=VK_NULL_HANDLE;
    std::optional<LocalShadowPass> local_pass;
    VkPipelineLayout local_layout=VK_NULL_HANDLE;
    VkPipeline local_opaque=VK_NULL_HANDLE,local_outline=VK_NULL_HANDLE,local_blend=VK_NULL_HANDLE;
    std::array<VkPipeline,3> local_depth_pipelines{};
    bool local_scene_pipelines_ready=false;
    struct LocalCasterDraw { std::size_t slot,first,count; VkPipeline pipeline; };
    std::vector<LocalCasterDraw> local_casters;
    std::array<VkPipeline,3> pick_pipeline{};
    std::vector<AuthoredPipeline> authored_pipelines;
    std::unique_ptr<ParticlePass> particles;
    std::optional<AuthoredTrailGraphics> authored_trails;
    Buffer particle_vertices;
    std::vector<std::vector<ParticleBatch>> particle_batches;
    VkPipelineLayout particle_layout=VK_NULL_HANDLE;
    VkPipeline particle_opaque=VK_NULL_HANDLE,particle_blend=VK_NULL_HANDLE,particle_image=VK_NULL_HANDLE;
    std::unique_ptr<vulkan_sky::Pass> sky;
    std::unique_ptr<RoomEnvironment> environment;
    std::unique_ptr<FogPass> fog;
    std::unique_ptr<TextureBlitter> blitter;
    VkImage last_display=VK_NULL_HANDLE;
    Rect last_raster{};
    bool target_ready=false,poisoned=false;

    void setup() {
        unsigned mesh_channels=0;
        for (const auto& m:scene.materials) {
            if (m.vertex_color_as_albedo && !scene.mesh_channel(0).count) continue;
            mesh_channels|=material_mesh_channels(m);
        }
        for (unsigned lane=0;lane<mesh_channel_count;++lane) if (mesh_channels&(1u<<lane)) {
            const auto values=scene.mesh_channel(lane);
            const bool painted=values.count!=0;
            if (painted && values.count!=scene.triangles.size()*3)
                throw std::invalid_argument("invalid scene vertex channel length");
            if (painted) mesh_painted|=1u<<lane;
            auto& stream=mesh_streams[lane];
            const auto bytes=(painted?values.count:1)*mesh_channel_stride(lane);
            stream=gpu.buffer(bytes,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            const auto neutral=mesh_channel_default(lane);
            const SkinChannelValue no_skin{};
            const void* fallback=lane<float_mesh_channel_count ? static_cast<const void*>(&neutral) : &no_skin;
            std::memcpy(stream.mapped,painted?values.values:fallback,bytes);
            stream.flush();
        }
        if (source_uses_stencil()) {
            scene_stencil::validate_quality(true,options.msaa_samples,options.temporal_aa,options.directional_shadows);
            VkImageFormatProperties props{};
            const auto available=gpu.GetPhysicalDeviceImageFormatProperties(gpu.physical,stencil_depth_format,
                VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,depth_usage,0,&props);
            if (available==VK_ERROR_FORMAT_NOT_SUPPORTED)
                throw VulkanUnavailable(VulkanUnavailableReason::Capability,"Vulkan spatial stencil requires D32_SFLOAT_S8_UINT");
            check(available,"query spatial stencil attachment support");
            stencil_enabled=true;
        }
        validate_fragment_depth_scene(scene,options.temporal_aa);
        scene_stencil::validate_occlusion(scene);
        scene_stencil::validate_occlusion_quality(scene,options.temporal_aa);
        alpha_depth_enabled=scene_stencil::has_alpha_prepass(scene);
        if (scene.fog && options.temporal_aa)
            throw std::invalid_argument("fog shaders do not support temporal AA");
        fog_mask_enabled=scene.fog && std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
            return !m.blend && m.shader && m.shader->code->spatial_fog_override;
        });
        if (fog_mask_enabled) {
            if (stencil_enabled) throw std::invalid_argument("material fog cannot share the authored stencil pass");
            VkImageFormatProperties props{};
            const auto available=gpu.GetPhysicalDeviceImageFormatProperties(gpu.physical,stencil_depth_format,
                VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,depth_usage|VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,0,&props);
            if (available==VK_ERROR_FORMAT_NOT_SUPPORTED || (available==VK_SUCCESS && !(props.sampleCounts&samples)))
                throw VulkanUnavailable(VulkanUnavailableReason::Capability,
                    "Vulkan material fog requires a D32_SFLOAT_S8_UINT depth input attachment at the requested sample count");
            check(available,"query material fog depth attachment support");
        }
        for (const auto& material:scene.materials) if (material.shader && material.shader->code->reads_screen()) {
            if (scene.fog) throw std::invalid_argument("spatial hint_screen_texture does not support volume fog composition");
            if (!screen) screen.emplace(gpu);
            for (const auto& policy:material.shader->code->spatial_samplers)
                screen_mips |= policy.screen && sampler_uses_mips(spatial_sampler_state(policy).min_filter);
        }
        depth_configured=std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& material) {
            return material.shader && material.shader->code->reads_depth();
        });
        if (depth_configured && scene.fog)
            throw std::invalid_argument("spatial hint_depth_texture does not support volume fog composition");
        if (depth_configured) DepthSnapshot::require_support(gpu,scene_depth,samples);
        normal_configured=std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& material) {
            return material.shader && material.shader->code->reads_normal_roughness();
        });
        skin_configured=has_skin_diffusion(scene);
        if (skin_configured && (samples!=VK_SAMPLE_COUNT_1_BIT || options.temporal_aa ||
                normal_configured || depth_configured || stencil_enabled || !scene.particles.empty() ||
                std::any_of(scene.triangles.begin(),scene.triangles.end(),[](const auto& row){return row.point_count!=0;}) ||
                std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
                    const auto* code=m.shader?m.shader->code.get():nullptr;
                    return m.toon_outline || shadow_composite(m) ||
                        (code && (code->spatial_depth_prepass_alpha || code->spatial_wireframe ||
                            (code->spatial_skin_diffusion && m.blend)));
                })))
            throw std::invalid_argument("Vulkan skin diffusion needs single-sample opaque triangles without TAA or other opaque-buffer effects");
        const bool needs_capture=std::any_of(scene.materials.begin(),scene.materials.end(),[&](const auto& m) {
            return capture_shader_positions(m,options.directional_shadows);
        });
        if (options.directional_shadows) validate_displaced_shadow_programs(scene);
        const VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,
            VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,gpu.queue_family};
        check(gpu.CreateCommandPool(gpu.device,&ci,nullptr,&commands),"create command pool");
        const VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,commands,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
        check(gpu.AllocateCommandBuffers(gpu.device,&ai,&cmd),"allocate primary command buffer");
        const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,nullptr,0};
        check(gpu.CreateFence(gpu.device,&fi,nullptr,&fence),"create scene fence");
        constexpr VkDescriptorSetLayoutBinding bb[]{{0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {3,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {4,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
        const bool uses_shader=std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) { return bool(m.shader); });
        for (const auto& m:scene.materials) if (m.shader)
            spatial_sampler_slots=std::max(spatial_sampler_slots,uint32_t(m.shader->code->spatial_samplers.size()));
        if (spatial_streaming_enabled(scene)) {
            if (!options.texture_residency) throw std::invalid_argument("STREAMING_LOD needs retained residency");
            feedback_rows.emplace(scene);
            if (!feedback_rows->count()) throw std::invalid_argument("STREAMING_LOD has no writer materials");
            feedback_stride=std::max<VkDeviceSize>(sizeof(std::uint32_t),gpu.properties.limits.minStorageBufferOffsetAlignment);
            feedback_buffer=gpu.buffer(feedback_stride*feedback_rows->count(),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        }
        std::array<VkDescriptorSetLayoutBinding,std::size(bb)+max_spatial_samplers+2> layout_bindings{};
        std::copy(std::begin(bb),std::end(bb),layout_bindings.begin());
        constexpr uint32_t first_spatial_binding=uint32_t(std::size(bb));
        for (uint32_t j=0;j<spatial_sampler_slots;++j)
            layout_bindings[first_spatial_binding+j]={first_spatial_binding+j,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
        const auto standard_count=(uses_shader?first_spatial_binding:4u)+spatial_sampler_slots;
        layout_bindings[standard_count]={normal_texture_binding,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
        if (feedback_rows) layout_bindings[standard_count+1]={streaming_feedback_binding,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
        const VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,
            standard_count+1+uint32_t(bool(feedback_rows)),layout_bindings.data()};
        check(gpu.CreateDescriptorSetLayout(gpu.device,&di,nullptr,&material_layout),"create material descriptor layout");
        const VkPipelineLayoutCreateInfo si{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&material_layout,0,nullptr};
        check(gpu.CreatePipelineLayout(gpu.device,&si,nullptr,&shadow_layout),"create shadow pipeline layout");
        auto svi=input(shadow_bindings,shadow_attributes);
        MeshVertexInput shadow_mesh_input;
        shadow_mesh_input.apply(svi,mesh_painted&1u,mesh_painted);
        effects=std::make_unique<Effects>(gpu,samples,options.temporal_aa,options.directional_shadows,options.agx,
            shadow_layout,svi,uses_shader,(mesh_painted&1u)!=0);
        const bool split_snapshots=bool(screen)||depth_configured;
        main_pass=render_pass(gpu,samples,options.temporal_aa,false,bool(scene.fog),split_snapshots,false,stencil_enabled||fog_mask_enabled);
        if (split_snapshots) snapshot_resume_pass=render_pass(gpu,samples,options.temporal_aa,false,false,true,true);
        if (scene.fog) fog=std::make_unique<FogPass>(gpu,*scene.fog,samples,fog_mask_enabled?stencil_depth_format:scene_depth);
        const bool fog_blends=fog && std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) { return m.blend; });
        if (scene.sky) {
            const bool environment=scene.ambient || std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& material) {
                return material.shader && material.shader->code && material.shader->code->sky_environment;
            });
            sky=std::make_unique<vulkan_sky::Pass>(gpu,main_pass,samples,options.temporal_aa,*scene.sky,environment);
        }
        const auto effects_layout=effects->scene_layout();
        if (!scene.reflection_probes.empty()) {
            const auto sky_view=sky?sky->environment_view():VK_NULL_HANDLE;
            environment=std::make_unique<RoomEnvironment>(gpu);
            environment->init(scene,sky_view);
        }
        const auto environment_layout=scene_environment_layout();
        const bool particle_materials=std::any_of(scene.particles.begin(),scene.particles.end(),
            [](const auto& emitter) { return emitter.draw_mesh>=0 || emitter.draw_image>=0; });
        const bool trail_materials=std::any_of(scene.particles.begin(),scene.particles.end(),
            [](const auto& p){return p.trail && p.trail->material>=0;});
        if (trail_materials || (particle_materials && (!effects_layout || !environment_layout || !fog)) ||
            (environment_layout && !effects_layout) || (fog_blends && (!effects_layout || !environment_layout))) {
            const VkDescriptorSetLayoutCreateInfo empty{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            check(gpu.CreateDescriptorSetLayout(gpu.device,&empty,nullptr,&empty_effects_layout),"create empty scene layout");
        }
        const VkDescriptorSetLayout sets[]{material_layout,effects_layout?effects_layout:empty_effects_layout,
            environment_layout?environment_layout:empty_effects_layout,fog_blends?fog->scene_layout():VK_NULL_HANDLE};
        if (needs_capture) shadow_capture_pass=make_shadow_capture_pass(gpu);
        constexpr VkPushConstantRange constants{
            VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,shader_scene_push_size};
        const VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,
            fog_blends?4u:environment_layout?3u:effects_layout?2u:1u,sets,1,&constants};
        check(gpu.CreatePipelineLayout(gpu.device,&pi,nullptr,&layout),"create scene pipeline layout");
        if (!scene.particles.empty()) particles=std::make_unique<ParticlePass>(gpu,fog?fog->pass():main_pass,samples,
            scene,options,fog?fog->scene_layout():VK_NULL_HANDLE);
        if (!scene.texture_blits.empty()) blitter=std::make_unique<TextureBlitter>(gpu,scene);
        const bool builtin_environment=scene.ambient && environment_layout;
        const auto shaders=select_shaders(options.directional_shadows,options.temporal_aa,false,builtin_environment);
        const Shader vs(gpu,shaders.vert,shaders.vert_bytes), fs(gpu,shaders.frag,shaders.frag_bytes);
        const auto make=[&](bool hull,bool transparent,bool strict) { return pipeline(gpu,layout,main_pass,vs,fs,samples,
            options.directional_shadows,options.temporal_aa,false,hull,transparent,strict,ShaderCullMode::Disabled,
            false,false,false,nullptr,false,false,{},false,0,mesh_painted,false,false,false,fog_mask()); };
        opaque=make(false,false,auto_clip_);
        std::optional<Shader> points_vs;
        if (std::any_of(scene.triangles.begin(),scene.triangles.end(),[](const auto& row){return row.point_count!=0;})) {
            const auto load=[&](const auto& words) { points_vs.emplace(gpu,words,sizeof(words)); };
            if (options.directional_shadows) {
                if (options.temporal_aa) load(spirv::scene_shadow_temporal_points_vert);
                else load(spirv::scene_shadow_points_vert);
            } else if (options.temporal_aa) load(spirv::scene_temporal_points_vert);
            else load(spirv::scene_points_vert);
            point_opaque=pipeline(gpu,layout,main_pass,*points_vs,fs,samples,
                options.directional_shadows,options.temporal_aa,false,false,false,false,
                ShaderCullMode::Disabled,false,false,false,nullptr,false,true,{},false,0,mesh_painted,false,false,false,fog_mask());
        }
        if (!flat_) {
            outline=make(true,false,false);
            if (!fog) blend=make(false,true,false);
            else if (fog_blends) {
                const auto shadow=options.directional_shadows;
                const auto bytecode=[](const auto& arr) { return std::make_pair(static_cast<const std::uint32_t*>(arr),sizeof(arr)); };
                const auto fs_code = builtin_environment
                    ? (shadow ? bytecode(spirv::scene_shadow_fog_ambient_frag) : bytecode(spirv::scene_fog_ambient_frag))
                    : (shadow ? bytecode(spirv::scene_shadow_fog_frag) : bytecode(spirv::scene_fog_frag));
                const Shader fog_fs(gpu,fs_code.first,fs_code.second);
                blend=pipeline(gpu,layout,fog->pass(),vs,fog_fs,samples,shadow,false,false,false,true,false,
                    ShaderCullMode::Disabled,false,false,false,nullptr,false,false,{},false,0,mesh_painted);
            }
        }
        stats.program_links=1;
        const auto variant=unsigned(options.directional_shadows) | (unsigned(options.temporal_aa)<<1);
        std::optional<Shader> stamp_fs;
        if (stencil_enabled) stamp_fs.emplace(gpu,spirv::scene_stencil_frag,sizeof(spirv::scene_stencil_frag));
        for (const auto& material : scene.materials) if (material.shader) {
            const auto& code=material.shader->code;
            if (code && code->spatial_particle_trails) continue;
            const auto fragment_variant=variant+(environment_layout && code && code->sky_environment?4u:0u);
            const bool in_fog_pass=fog && code && (code->spatial_color.alpha_queue(code->uses_alpha) ||
                code->spatial_depth_test_disabled);
            const bool fog_alpha=in_fog_pass && !code->spatial_fog_override;
            const auto* fragment=code && code->mode==ShaderMode::Spatial
                ? code->find_stage(ShaderBackend::Vk,fog_alpha?"fog_fragment":"fragment",fog_alpha?variant:fragment_variant) : nullptr;
            if (!fragment || fragment->spirv.empty()) throw std::invalid_argument(fog_alpha
                ? "missing Vulkan translucent fog stage; rebuild the shader package" : "missing Vulkan Godot spatial stage");
            const auto appearance_pass=in_fog_pass?fog->pass():main_pass;
            if (find_authored(code)) continue;
            if (authored_pipelines.size()==max_scene_shaders) throw std::invalid_argument("too many scene shader programs");
            auto& entry=authored_pipelines.emplace_back();
            entry.code=code;
            has_shadow_vertex |= code->spatial_shadow_vertex;
            const bool uses_points=points_vs && std::any_of(scene.triangles.begin(),scene.triangles.end(),[&](const auto& row) {
                const auto& shader=scene.materials[row.material].shader;
                return row.point_count && shader && shader->code==code;
            });
            if (uses_points && code->spatial_point_size && !gpu.large_points)
                throw std::invalid_argument("Vulkan POINT_SIZE requires largePoints with a 64-pixel range");
            if (capture_shader_positions(material,options.directional_shadows)) ensure_capture_pipeline(entry);
            if (options.directional_shadows && code->uses_discard) {
                const auto* sv=code->find_stage(ShaderBackend::Vk,"shadow_vertex");
                const auto* sf=code->find_stage(ShaderBackend::Vk,"shadow_fragment");
                if (!sv || sv->spirv.empty() || !sf || sf->spirv.empty())
                    throw std::invalid_argument("missing Vulkan spatial discard shadow stages");
                auto inputs=code->uses_vertex ? input(local_cutout_shadow_bindings,local_cutout_shadow_attributes)
                    : input(shadow_bindings,cutout_shadow_attributes);
                MeshVertexInput mesh_input;
                mesh_input.apply(inputs,code->vertex_channels,mesh_painted);
                entry.shadow_cutout=effects->make_cutout_shadow_pipeline(layout,inputs,*sv,*sf,code->cull);
            }
            const auto& words=fragment->spirv;
            const Shader authored(gpu,words.data(),words.size()*sizeof(words.front()));
            const bool transparent=code->spatial_color.alpha_queue(code->uses_alpha) ||
                code->reads_screen() || code->reads_depth() || code->reads_normal_roughness() ||
                code->spatial_depth_test_disabled;
            const auto make_authored=[&](const Shader& vertex,bool local) {
                entry.stencil=scene_stencil::state(material);
                entry.pipeline=pipeline(gpu,layout,appearance_pass,vertex,authored,samples,options.directional_shadows,
                    options.temporal_aa,false,false,transparent,false,code->cull,true,local,false,nullptr,false,false,entry.stencil,false,
                    code->vertex_channels,mesh_painted,false,code->spatial_wireframe,code->spatial_depth_test_disabled,
                    fog_mask(code->spatial_fog_override),code->spatial_color,false,code->spatial_depth_test_inverted);
                if (scene_stencil::writer(entry.stencil.op))
                    entry.stencil_stamp=pipeline(gpu,layout,main_pass,vertex,*stamp_fs,samples,false,false,
                        false,false,false,false,code->cull,true,local,false,nullptr,false,false,entry.stencil,true,
                        code->vertex_channels,mesh_painted);
            };
            if (code->uses_vertex) {
                const auto* stage=code->find_stage(ShaderBackend::Vk,"vertex",variant);
                if (!stage || stage->spirv.empty()) throw std::invalid_argument(
                    "missing Vulkan Godot vertex variant for requested render quality; rebuild the shader package");
                const Shader local_vs(gpu,stage->spirv.data(),stage->spirv.size()*sizeof(stage->spirv.front()));
                make_authored(local_vs,true);
                if (uses_points) entry.points=pipeline(gpu,layout,main_pass,local_vs,authored,samples,
                    options.directional_shadows,options.temporal_aa,false,false,false,false,
                    ShaderCullMode::Disabled,true,true,false,nullptr,false,true,{},false,code->vertex_channels,mesh_painted,
                    false,false,false,fog_mask(code->spatial_fog_override));
            } else make_authored(vs,false);
            if (code->spatial_depth_prepass_alpha) {
                const auto* fragment_depth=code->find_stage(ShaderBackend::Vk,"alpha_depth_fragment");
                const auto* vertex_depth=code->uses_vertex?code->find_stage(ShaderBackend::Vk,"pick_vertex"):nullptr;
                if (!fragment_depth || (code->uses_vertex && !vertex_depth))
                    throw std::invalid_argument("missing Vulkan alpha depth prepass shader");
                const auto builtin_pick=select_shaders(false,false,true);
                const Shader depth_vs(gpu,vertex_depth?vertex_depth->spirv.data():builtin_pick.vert,
                    vertex_depth?vertex_depth->spirv.size()*sizeof(uint32_t):builtin_pick.vert_bytes);
                const Shader depth_fs(gpu,fragment_depth->spirv.data(),fragment_depth->spirv.size()*sizeof(uint32_t));
                entry.alpha_depth=pipeline(gpu,layout,main_pass,depth_vs,depth_fs,samples,false,false,true,
                    false,false,false,code->cull,true,code->uses_vertex,false,nullptr,false,false,{},false,
                    code->vertex_channels,mesh_painted,false,false,false,-1,{},true);
            }
            if (uses_points && !code->uses_vertex) entry.points=pipeline(gpu,layout,main_pass,*points_vs,authored,samples,
                options.directional_shadows,options.temporal_aa,false,false,false,false,
                ShaderCullMode::Disabled,true,false,false,nullptr,false,true,{},false,0,mesh_painted,false,false,false,
                fog_mask(code->spatial_fog_override));
            ++stats.program_links;
        }
        if (particle_materials) setup_particle_materials(effects_layout,environment_layout,fs,builtin_environment);
        if (trail_materials) {
            authored_trails.emplace(gpu);
            authored_trails->setup(scene,material_layout,empty_effects_layout,
                fog?fog->scene_layout():VK_NULL_HANDLE,particles->history_layout(),
                [&](VkPipelineLayout target,const ShaderStageArtifact& vertex,const ShaderStageArtifact& fragment,ShaderCullMode cull) {
                    const Shader tv(gpu,vertex.spirv.data(),vertex.spirv.size()*sizeof(std::uint32_t));
                    const Shader tf(gpu,fragment.spirv.data(),fragment.spirv.size()*sizeof(std::uint32_t));
                    const VkPipelineVertexInputStateCreateInfo no_vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
                    auto result=pipeline(gpu,target,fog?fog->pass():main_pass,tv,tf,samples,
                        false,false,false,false,true,false,cull,true,false,false,&no_vertices);
                    ++stats.program_links;
                    return result;
                });
        }
        scene_ubo=gpu.buffer(sizeof(SceneUniforms),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        const auto alignment=std::max<VkDeviceSize>(1,gpu.properties.limits.minUniformBufferOffsetAlignment);
        const auto aligned=[alignment](VkDeviceSize bytes) { return (bytes+alignment-1)/alignment*alignment; };
        shader_offset=uses_shader?aligned(sizeof(MaterialUniforms)):0;
        material_stride=uses_shader?aligned(shader_offset+sizeof(ShaderValues)):aligned(sizeof(MaterialUniforms));
    }
    void ensure_local_scene_pipelines() {
        if (local_scene_pipelines_ready) return;
        if (gpu.properties.limits.maxBoundDescriptorSets<=LocalShadowPass::set_index)
            throw std::invalid_argument("Vulkan local shadows require five bound descriptor sets");
        if (!local_pass) local_pass.emplace(gpu);
        local_pass->init();
        if (!empty_effects_layout) {
            const VkDescriptorSetLayoutCreateInfo empty{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            check(gpu.CreateDescriptorSetLayout(gpu.device,&empty,nullptr,&empty_effects_layout),"create empty scene layout");
        }
        const auto effects_set_layout=effects->scene_layout();
        const auto environment_layout=scene_environment_layout();
        const bool fog_blends=fog && blend;
        if (!local_layout) {
            const VkDescriptorSetLayout sets[]{material_layout,
                effects_set_layout?effects_set_layout:empty_effects_layout,
                environment_layout?environment_layout:empty_effects_layout,
                fog_blends?fog->scene_layout():empty_effects_layout,local_pass->layout()};
            constexpr VkPushConstantRange constants{
                VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,shader_scene_push_size};
            const VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,
                uint32_t(std::size(sets)),sets,1,&constants};
            check(gpu.CreatePipelineLayout(gpu.device,&info,nullptr,&local_layout),"create local shadow scene layout");
        }
        const auto shadow=options.directional_shadows, temporal=options.temporal_aa;
        const bool environment=scene.ambient && environment_layout;
        const auto code=select_local_shaders(shadow,temporal,environment);
        const Shader vs(gpu,code.vert,code.vert_bytes),fs(gpu,code.frag,code.frag_bytes);
        const auto make=[&](bool hull,bool transparent,bool strict) {
            return pipeline(gpu,local_layout,main_pass,vs,fs,samples,shadow,temporal,false,hull,transparent,strict,
                ShaderCullMode::Disabled,false,false,false,nullptr,false,false,{},false,0,mesh_painted,false,false,false,fog_mask());
        };
        if (!local_opaque) local_opaque=make(false,false,auto_clip_);
        if (!local_outline) local_outline=make(true,false,false);
        if (!local_blend) {
            if (!fog) local_blend=make(false,true,false);
            else if (fog_blends) {
                const auto bytecode=[](const auto& arr) { return std::make_pair(static_cast<const uint32_t*>(arr),sizeof(arr)); };
                const auto fog_code=environment
                    ? (shadow?bytecode(spirv::scene_shadow_local_fog_ambient_frag):bytecode(spirv::scene_local_fog_ambient_frag))
                    : (shadow?bytecode(spirv::scene_shadow_local_fog_frag):bytecode(spirv::scene_local_fog_frag));
                const Shader fog_fs(gpu,fog_code.first,fog_code.second);
                local_blend=pipeline(gpu,local_layout,fog->pass(),vs,fog_fs,samples,shadow,false,false,false,true,false,
                    ShaderCullMode::Disabled,false,false,false,nullptr,false,false,{},false,0,mesh_painted);
            }
        }
        // Authored variants are linked only for programs with receiving draws.
        ++stats.program_links;
        local_scene_pipelines_ready=true;
    }
    void ensure_local_receiver_pipeline(AuthoredPipeline& entry) {
        if (entry.local_pipeline) return;
        const auto& shader=*entry.code;
        const auto shadow=options.directional_shadows, temporal=options.temporal_aa;
        const auto variant=unsigned(shadow) | (unsigned(temporal)<<1);
        const bool in_fog_pass=fog && (shader.spatial_color.alpha_queue(shader.uses_alpha) ||
            shader.spatial_depth_test_disabled);
        const bool fog_alpha=in_fog_pass && !shader.spatial_fog_override;
        const bool has_environment=bool(scene_environment_layout());
        const auto fragment_variant=variant+8u+(!fog_alpha && has_environment && shader.sky_environment?4u:0u);
        const auto* stage=shader.find_stage(ShaderBackend::Vk,fog_alpha?"fog_fragment":"fragment",fragment_variant);
        if (!stage || stage->spirv.empty()) {
            // Legacy lit packages also use the generated GL scene-light host.
            // Do not silently render them unshadowed on a receiving draw.
            const auto* gl=shader.find_stage(ShaderBackend::Gl,"fragment");
            if (gl && gl->glsl.find("domiroSceneLightCount(")==std::string::npos) return;
            throw std::invalid_argument("missing Vulkan local shadow fragment variant; rebuild the shader package");
        }
        const Shader fs(gpu,stage->spirv.data(),stage->spirv.size()*sizeof(uint32_t));
        const auto appearance_pass=in_fog_pass?fog->pass():main_pass;
        const bool transparent=shader.spatial_color.alpha_queue(shader.uses_alpha) ||
            shader.reads_screen() || shader.reads_depth() || shader.reads_normal_roughness() ||
            shader.spatial_depth_test_disabled;
        const auto make=[&](const Shader& vs) {
            return pipeline(gpu,local_layout,appearance_pass,vs,fs,samples,shadow,temporal,
                false,false,transparent,false,shader.cull,true,shader.uses_vertex,false,nullptr,false,false,{},false,
                shader.vertex_channels,mesh_painted,false,shader.spatial_wireframe,shader.spatial_depth_test_disabled,
                fog_mask(shader.spatial_fog_override),shader.spatial_color);
        };
        if (shader.uses_vertex) {
            const auto* vertex=shader.find_stage(ShaderBackend::Vk,"vertex",variant);
            if (!vertex || vertex->spirv.empty())
                throw std::invalid_argument("missing Vulkan Godot vertex variant for local shadows; rebuild the shader package");
            const Shader vs(gpu,vertex->spirv.data(),vertex->spirv.size()*sizeof(uint32_t));
            entry.local_pipeline=make(vs);
        } else {
            const auto code=select_local_shaders(shadow,temporal,false);
            const Shader vs(gpu,code.vert,code.vert_bytes);
            entry.local_pipeline=make(vs);
        }
        ++stats.program_links;
    }
    VkPipeline local_caster_pipeline(const SceneMaterial& material) {
        auto* authored=material.shader?find_authored(material.shader->code):nullptr;
        if (material.shader && !authored)
            throw std::invalid_argument("authored shader changed during Vulkan local shadow rendering");
        const auto cull=authored?authored->code->cull:ShaderCullMode::Disabled;
        const auto make=[&](const Shader& vs,const Shader& fs,const VkPipelineVertexInputStateCreateInfo& vi) {
            // The local projection is not Y-flipped. VK CCW matches authored GL CW.
            return pipeline(gpu,local_layout,local_pass->render_pass(),vs,fs,VK_SAMPLE_COUNT_1_BIT,
                false,false,false,false,false,false,cull,false,false,false,&vi,true);
        };
        const bool discard=authored && authored->code->uses_discard;
        const bool displaced_mask=authored && authored->code->uses_vertex && material.alpha_cutoff && material.base_texture>=0;
        if (discard || displaced_mask) {
            if (!authored->local_shadow_cutout) {
                const auto* vs=authored->code->find_stage(ShaderBackend::Vk,"shadow_vertex",1);
                const auto* fs=discard?authored->code->find_stage(ShaderBackend::Vk,"shadow_fragment"):nullptr;
                if (!vs || vs->spirv.empty() || (discard && (!fs || fs->spirv.empty())))
                    throw std::invalid_argument("missing Vulkan local shadow cutout stages; rebuild the shader package");
                const Shader vertex(gpu,vs->spirv.data(),vs->spirv.size()*sizeof(uint32_t)),
                    fragment(gpu,fs?fs->spirv.data():spirv::shadow_frag,fs?fs->spirv.size()*sizeof(uint32_t):sizeof(spirv::shadow_frag));
                auto vi=authored->code->uses_vertex ? input(local_atlas_displaced_bindings,local_atlas_displaced_attributes)
                    : input(local_atlas_bindings,local_atlas_cutout_attributes);
                MeshVertexInput mesh_input;
                mesh_input.apply(vi,authored->code->vertex_channels,mesh_painted);
                authored->local_shadow_cutout=make(vertex,fragment,vi);
            }
            return authored->local_shadow_cutout;
        }
        auto& p=local_depth_pipelines[cull_slot(cull)];
        if (!p) {
            const bool color=(mesh_painted&1u)!=0;
            const Shader vertex(gpu,color?spirv::shadow_local_color_vert:spirv::shadow_local_vert,
                color?sizeof(spirv::shadow_local_color_vert):sizeof(spirv::shadow_local_vert)),
                fragment(gpu,color?spirv::shadow_color_frag:spirv::shadow_frag,
                color?sizeof(spirv::shadow_color_frag):sizeof(spirv::shadow_frag));
            auto vi=input(local_atlas_bindings,local_atlas_attributes);
            MeshVertexInput mesh_input;
            mesh_input.apply(vi,color?1u:0u,mesh_painted);
            p=make(vertex,fragment,vi);
        }
        return p;
    }
    void prepare_local_shadow(const local_shadow::Plan& plan,scene_effects::ShadowPositions geometry_positions) {
        ensure_local_scene_pipelines();
        for (const auto& run:geometry.view_runs) {
            const auto& material=scene.materials[run.slot];
            if (!material.shader) continue;
            auto* authored=find_authored(material.shader->code);
            if (!authored) throw std::invalid_argument("authored shader program changed during Vulkan session");
            if (!authored->local_pipeline && std::any_of(scene.triangles.begin()+run.first,
                    scene.triangles.begin()+run.first+run.count,[](const auto& tri) { return tri.receives_shadow; }))
                ensure_local_receiver_pipeline(*authored);
        }
        if (local_pass->prepare(plan)) ++stats.framebuffer_reallocations;
        local_casters.clear();
        auto* positions=local_pass->map_positions(geometry.pose.size());
        for (const auto& run:geometry.runs) {
            VkPipeline p=VK_NULL_HANDLE;
            local_shadow::caster_spans(scene,options.camera_texture_capture,run.first,run.count,[&](auto first,auto count) {
                if (!p) p=local_caster_pipeline(scene.materials[run.slot]);
                local_casters.push_back({run.slot,first,count,p});
                for (auto i=first;i<first+count;++i) for (std::size_t corner=0;corner<3;++corner)
                    positions[i*3+corner]=geometry_positions.point(scene,i,corner,true);
            });
        }
        local_pass->flush_positions();
    }
    void record_local_shadow(const local_shadow::Plan& plan) {
        local_pass->begin(cmd);
        local_pass->bind_set(cmd,local_layout);
        local_pass->bind_positions(cmd,local_atlas_position_binding.binding);
        constexpr VkDeviceSize offset=0;
        gpu.CmdBindVertexBuffers(cmd,1,1,&uv.buffer,&offset);
        if (!geometry.local.empty()) gpu.CmdBindVertexBuffers(cmd,5,1,&local_vertices.buffer,&offset);
        bind_mesh_streams();
        VkPipeline current=VK_NULL_HANDLE;
        for (std::size_t i=0;i<plan.faces.size();++i) {
            local_pass->face(cmd,local_layout,plan,i);
            for (const auto& caster:local_casters) {
                if (caster.pipeline!=current)
                    gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,current=caster.pipeline);
                draw(local_layout,caster.slot,caster.first,caster.count);
            }
        }
        local_pass->end(cmd);
    }
    void setup_particle_materials(VkDescriptorSetLayout effects_layout,VkDescriptorSetLayout environment_layout,
                                  const Shader& scene_fs,bool builtin_environment) {
        if (gpu.properties.limits.maxBoundDescriptorSets<=particle_state_set)
            throw std::invalid_argument("Vulkan particle materials require five bound descriptor sets");
        const VkDescriptorSetLayout sets[]{material_layout,effects_layout?effects_layout:empty_effects_layout,
            environment_layout?environment_layout:empty_effects_layout,fog?fog->scene_layout():empty_effects_layout,
            particles->state_layout()};
        constexpr VkPushConstantRange constants{VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(ParticleMaterialDraw)};
        const VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,
            uint32_t(std::size(sets)),sets,1,&constants};
        check(gpu.CreatePipelineLayout(gpu.device,&info,nullptr,&particle_layout),"create particle material pipeline layout");

        if (scene.particle_draw_meshes.size()>max_particle_draw_meshes)
            throw std::invalid_argument("too many Vulkan particle draw meshes");
        std::array<bool,max_particle_draw_meshes> used_meshes{};
        bool has_image=false;
        for (const auto& emitter:scene.particles) {
            if (emitter.draw_mesh>=0) {
                const auto mesh=std::size_t(emitter.draw_mesh);
                if (mesh>=scene.particle_draw_meshes.size() || emitter.draw_image>=0)
                    throw std::invalid_argument("invalid Vulkan particle draw mesh");
                used_meshes[mesh]=true;
            } else if (emitter.draw_image>=0) {
                const auto slot=std::size_t(emitter.draw_image);
                if (slot>=scene.materials.size() || scene.materials[slot].base_texture<0 || scene.materials[slot].shader)
                    throw std::invalid_argument("invalid Vulkan particle image material");
                has_image=true;
            }
        }
        std::size_t triangles=0;
        for (std::size_t i=0;i<scene.particle_draw_meshes.size();++i) if (used_meshes[i]) {
            const auto count=scene.particle_draw_meshes[i].triangles.size();
            if (!count || count>max_particle_mesh_triangles || count>max_particle_draw_triangles-triangles)
                throw std::invalid_argument("invalid Vulkan particle draw triangle count");
            triangles+=count;
        }
        const auto vertex_count=3*triangles+(has_image?std::size(particle_image_vertices):0);
        particle_vertices=gpu.buffer(vertex_count*sizeof(ParticleMaterialVertex),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        auto* output=static_cast<char*>(particle_vertices.mapped);
        uint32_t first=0;
        if (has_image) {
            std::memcpy(output,particle_image_vertices,sizeof(particle_image_vertices));
            first=uint32_t(std::size(particle_image_vertices));
        }
        particle_batches.resize(scene.particle_draw_meshes.size());
        std::vector<const ParticleDrawTriangle*> ordered;
        const Shader vs(gpu,spirv::particle_model_vert,sizeof(spirv::particle_model_vert));
        const auto vi=input(particle_model_bindings,particle_model_attributes);
        const auto make=[&](const Shader& fs,bool blend,ShaderCullMode cull=ShaderCullMode::Disabled,bool authored=false,
                            bool fog_override=false) {
            const auto handle=pipeline(gpu,particle_layout,fog && blend?fog->pass():main_pass,vs,fs,samples,
                false,false,false,false,blend,false,cull,authored,false,false,&vi,false,false,{},false,0,0,false,false,false,
                fog_mask(fog_override));
            ++stats.program_links;
            return handle;
        };
        if (has_image) {
            const Shader fs(gpu,fog?spirv::particle_image_fog_frag:spirv::particle_image_frag,
                fog?sizeof(spirv::particle_image_fog_frag):sizeof(spirv::particle_image_frag));
            particle_image=make(fs,true);
        }
        const auto prepare=[&](const SceneMaterial& material) {
            if (material.toon_outline || material.toon_interior_ink || uses_shader_vertex(material))
                throw std::invalid_argument("Vulkan particle models require materials without a vertex stage, outline or ink");
            if (material.shader) {
                const auto& code=material.shader->code;
                if (code->reads_screen() || code->reads_depth() || code->reads_normal_roughness())
                    throw std::invalid_argument("Vulkan particle model materials do not support viewport textures");
                auto found=std::find_if(authored_pipelines.begin(),authored_pipelines.end(),
                    [&](const auto& entry) { return entry.code==code; });
                if (found==authored_pipelines.end()) throw std::logic_error("missing Vulkan particle material program");
                if (found->particle) return;
                const bool fog_alpha=fog && material.blend && !code->spatial_fog_override;
                const unsigned variant=!fog_alpha && environment_layout && code->sky_environment?4u:0u;
                const auto name=code->spatial_fragment_model
                    ? (fog_alpha?"particle_fog_fragment":"particle_fragment") : (fog_alpha?"fog_fragment":"fragment");
                const auto* stage=code->find_stage(ShaderBackend::Vk,name,variant);
                if (!stage || stage->spirv.empty())
                    throw std::invalid_argument("missing Vulkan particle material fragment stage; rebuild the shader package");
                const auto& words=stage->spirv;
                const Shader fs(gpu,words.data(),words.size()*sizeof(words.front()));
                found->particle=make(fs,material.blend,code->cull,true,code->spatial_fog_override);
            } else if (!material.blend && !particle_opaque) {
                particle_opaque=make(scene_fs,false);
            } else if (material.blend && !particle_blend) {
                if (!fog) particle_blend=make(scene_fs,true);
                else {
                    const Shader fs(gpu,builtin_environment?spirv::scene_fog_ambient_frag:spirv::scene_fog_frag,
                        builtin_environment?sizeof(spirv::scene_fog_ambient_frag):sizeof(spirv::scene_fog_frag));
                    particle_blend=make(fs,true);
                }
            }
        };
        for (std::size_t i=0;i<particle_batches.size();++i) if (used_meshes[i]) {
            const auto& mesh=scene.particle_draw_meshes[i];
            ordered.clear();
            for (const auto& triangle:mesh.triangles) ordered.push_back(&triangle);
            std::stable_sort(ordered.begin(),ordered.end(),[](auto a,auto b) { return a->material<b->material; });
            auto& batches=particle_batches[i];
            for (const auto* triangle:ordered) {
                const auto slot=triangle->material;
                if (slot>=scene.materials.size()) throw std::invalid_argument("invalid Vulkan particle model material index");
                if (batches.empty() || batches.back().material!=slot) {
                    prepare(scene.materials[slot]);
                    batches.push_back({slot,first,0});
                }
                const auto vertices=particle_vertices_for(*triangle);
                std::memcpy(output+first*sizeof(ParticleMaterialVertex),vertices.data(),sizeof(vertices));
                batches.back().count+=3;
                first+=3;
            }
        }
        particle_vertices.flush();
    }

    void draw_particle_material(std::size_t index,VkDescriptorSet state,uint32_t first_slot,uint32_t amount,
                                bool blend_pass,VkDescriptorSet medium) {
        const auto& emitter=scene.particles[index];
        const auto pass=blend_pass?DrawPass::Blend:DrawPass::Opaque;
        bool bound=false;
        const auto submit=[&](VkPipeline pipeline,uint32_t slot,uint32_t first,uint32_t count,float size) {
            if (!pipeline) throw std::logic_error("Vulkan particle material pipeline changed during a render session");
            const auto material_offset=uint32_t(material_stride*slot);
            const auto set=descriptors[slot].set;
            gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,particle_layout,0,1,&set,1,&material_offset);
            if (!bound) {
                constexpr VkDeviceSize offset=0;
                gpu.CmdBindVertexBuffers(cmd,0,1,&particle_vertices.buffer,&offset);
                if (environment) environment->bind(cmd,particle_layout);
                if (medium) gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,particle_layout,3,1,&medium,0,nullptr);
                gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,particle_layout,particle_state_set,1,&state,0,nullptr);
                const ParticleMaterialDraw args{pass,size};
                gpu.CmdPushConstants(cmd,particle_layout,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(args),&args);
                bound=true;
            }
            gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
            gpu.CmdDraw(cmd,count,amount,first,first_slot);
        };
        if (emitter.draw_image>=0) {
            if (blend_pass) submit(particle_image,uint32_t(emitter.draw_image),0,
                uint32_t(std::size(particle_image_vertices)),emitter.size);
        } else if (emitter.draw_mesh>=0) {
            for (const auto& batch:particle_batches.at(std::size_t(emitter.draw_mesh))) {
                const auto& material=scene.materials.at(batch.material);
                if (material.blend!=blend_pass) continue;
                const auto* authored=material.shader?find_authored(material.shader->code):nullptr;
                submit(material.shader?(authored?authored->particle:VK_NULL_HANDLE):blend_pass?particle_blend:particle_opaque,
                    batch.material,batch.first,batch.count,1.f);
            }
        }
    }
    void destroy() noexcept {
        gpu.DeviceWaitIdle(gpu.device);
        sky.reset();
        for (const auto p : {particle_opaque,particle_blend,particle_image})
            if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
        for (const auto& entry : authored_pipelines)
            if (entry.particle) gpu.DestroyPipeline(gpu.device,entry.particle,nullptr);
        if (particle_layout) gpu.DestroyPipelineLayout(gpu.device,particle_layout,nullptr);
        authored_trails.reset();
        particles.reset();
        blitter.reset();
        for (const auto& entry:authored_pipelines)
            if (entry.shadow_cutout) gpu.DestroyPipeline(gpu.device,entry.shadow_cutout,nullptr);
        effects.reset();
        if (fog) fog->reset_target();
        depth_snapshot.reset();
        reset_normal_target();
        if (msaa_owners) msaa_owners->reset_target();
        scene_target.reset(); pick_target.reset();
        if (shadow_capture_fb) gpu.DestroyFramebuffer(gpu.device,shadow_capture_fb,nullptr);
        for (const auto p : {opaque,outline,blend,point_opaque,point_pick,color_pick,color_point_pick})
            if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
        for (const auto p : {local_opaque,local_outline,local_blend}) if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
        for (const auto p : local_depth_pipelines) if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
        for (const auto p : opaque_surface_pipelines) if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
        for (const auto& pair:owner_stock) for (const auto p:pair) if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
        for (const auto p : pick_pipeline) if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
        for (const auto& entry : authored_pipelines) {
            if (entry.pick && (entry.code->needs_coverage_fragment() || entry.code->uses_vertex || entry.code->spatial_wireframe))
                gpu.DestroyPipeline(gpu.device,entry.pick,nullptr);
            if (entry.capture) gpu.DestroyPipeline(gpu.device,entry.capture,nullptr);
            if (entry.pipeline) gpu.DestroyPipeline(gpu.device,entry.pipeline,nullptr);
            if (entry.points) gpu.DestroyPipeline(gpu.device,entry.points,nullptr);
            if (entry.point_pick && entry.point_pick!=point_pick) gpu.DestroyPipeline(gpu.device,entry.point_pick,nullptr);
            if (entry.local_pipeline) gpu.DestroyPipeline(gpu.device,entry.local_pipeline,nullptr);
            for (const auto p : entry.opaque_surface) if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
            for (const auto p : entry.msaa_owners) if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
            if (entry.local_shadow_cutout) gpu.DestroyPipeline(gpu.device,entry.local_shadow_cutout,nullptr);
            for (const auto p:{entry.stencil_stamp,entry.pick_stamp,entry.alpha_depth}) if (p) gpu.DestroyPipeline(gpu.device,p,nullptr);
        }
        skin.reset();
        normal_surface.reset();
        msaa_owners.reset();
        fog.reset();
        for (const auto p : {main_pass,pick_pass,snapshot_resume_pass,normal_resume_pass,shadow_capture_pass})
            if (p) gpu.DestroyRenderPass(gpu.device,p,nullptr);
        for (const auto p : {layout,shadow_layout,local_layout}) if (p) gpu.DestroyPipelineLayout(gpu.device,p,nullptr);
        local_pass.reset();
        if (descriptor_pool) gpu.DestroyDescriptorPool(gpu.device,descriptor_pool,nullptr);
        if (material_layout) gpu.DestroyDescriptorSetLayout(gpu.device,material_layout,nullptr);
        if (empty_effects_layout) gpu.DestroyDescriptorSetLayout(gpu.device,empty_effects_layout,nullptr);
        for (const auto& s : sampler_cache) gpu.DestroySampler(gpu.device,s.second,nullptr);
        if (fence) gpu.DestroyFence(gpu.device,fence,nullptr);
        if (commands) gpu.DestroyCommandPool(gpu.device,commands,nullptr);
    }
    void begin() {
        if (poisoned) throw std::runtime_error("Vulkan session cannot be reused after a queue failure");
        check(gpu.ResetCommandBuffer(cmd,0),"reset command buffer");
        const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
        check(gpu.BeginCommandBuffer(cmd,&bi),"begin command buffer");
    }
    void finish() {
        check(gpu.EndCommandBuffer(cmd),"end command buffer");
        check(gpu.ResetFences(gpu.device,1,&fence),"reset scene fence");
        const VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cmd,0,nullptr};
        poisoned=true;
        check(gpu.QueueSubmit(gpu.queue,1,&si,fence),"submit scene commands");
        check(gpu.WaitForFences(gpu.device,1,&fence,VK_TRUE,UINT64_MAX),"wait for scene fence");
        poisoned=false;
        staged_web=false;
        stats.resident_texture_changes+=std::exchange(staged_resident_changes,0);
        stats.resident_texture_uploaded_bytes+=std::exchange(staged_resident_bytes,0);
    }
    void feedback_barrier(bool to_host) {
        if (!feedback_rows) return;
        if (!to_host) gpu.CmdFillBuffer(cmd,feedback_buffer.buffer,0,VK_WHOLE_SIZE,0);
        const VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,
            to_host?VK_ACCESS_SHADER_WRITE_BIT:VK_ACCESS_TRANSFER_WRITE_BIT,
            VkAccessFlags(to_host?VK_ACCESS_HOST_READ_BIT:VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT),
            VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,feedback_buffer.buffer,0,VK_WHOLE_SIZE};
        gpu.CmdPipelineBarrier(cmd,to_host?VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT:VK_PIPELINE_STAGE_TRANSFER_BIT,
            to_host?VK_PIPELINE_STAGE_HOST_BIT:VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,1,&barrier,0,nullptr);
    }
    void publish_feedback() {
        if (!feedback_rows) return;
        feedback_buffer.invalidate();
        for (unsigned row=0;row<feedback_rows->count();++row) {
            std::uint32_t encoded;
            std::memcpy(&encoded,static_cast<char*>(feedback_buffer.mapped)+feedback_stride*row,sizeof(encoded));
            feedback_rows->publish(scene,*options.texture_residency,row,encoded);
        }
    }
    void begin_pass(VkRenderPass pass, const Target& target, bool taa, Rect region) {
        VkClearValue clears[3]{};
        clears[1].depthStencil={0,0};
        const auto rect=render_area(region);
        const VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,target.fb,rect,taa?3u:2u,clears};
        gpu.CmdBeginRenderPass(cmd,&bi,VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport vp{0,0,float(target.extent.width),float(target.extent.height),0,1};
        gpu.CmdSetViewport(cmd,0,1,&vp);
        gpu.CmdSetScissor(cmd,0,1,&rect);
    }
    void bind_streams() {
        const VkBuffer bb[]{pose.buffer,uv.buffer,ink.buffer,shadow.buffer,previous.buffer};
        constexpr VkDeviceSize offsets[5]{};
        gpu.CmdBindVertexBuffers(cmd,0,options.temporal_aa?5:options.directional_shadows?4:3,bb,offsets);
        if (!geometry.local.empty()) gpu.CmdBindVertexBuffers(cmd,5,1,&local_vertices.buffer,offsets);
        bind_mesh_streams();
    }
    void bind_mesh_streams() {
        constexpr VkDeviceSize offset=0;
        for (std::uint32_t lane=0;lane<mesh_channel_count;++lane) if (mesh_streams[lane].buffer)
            gpu.CmdBindVertexBuffers(cmd,6+lane,1,&mesh_streams[lane].buffer,&offset);
    }
    void draw(VkPipelineLayout target, size_t slot, size_t first, size_t count) {
        const uint32_t offset=uint32_t(material_stride*slot);
        const auto set=descriptors[slot].set;
        gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,target,0,1,&set,1,&offset);
        if ((target==layout || target==local_layout) && uses_shader_model(scene.materials[slot])) {
            const auto& occurrence=shader_scene_model(scene,scene.triangles[first]);
            const auto model=shader_model_matrix(occurrence);
            gpu.CmdPushConstants(cmd,target,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,shader_model_offset,shader_model_size,model.data());
            const auto& shader=scene.materials[slot].shader;
            if (shader && shader->code->spatial_instance_custom)
                gpu.CmdPushConstants(cmd,target,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,
                    shader_instance_custom_offset,sizeof(MeshChannelValue),occurrence.instance_custom.data());
        }
        gpu.CmdDraw(cmd,uint32_t(draw_vertex_count(scene.triangles,first,count)),1,uint32_t(first*3),0);
    }
    AuthoredPipeline* find_authored(const std::shared_ptr<const ShaderBytecode>& code) {
        const auto p=std::find_if(authored_pipelines.begin(),authored_pipelines.end(),[&](const auto& entry) { return entry.code==code; });
        return p==authored_pipelines.end()?nullptr:&*p;
    }
    VkDescriptorSetLayout scene_environment_layout() const {
        return environment?environment->layout:(sky?sky->environment_layout():VK_NULL_HANDLE);
    }
    void bind_scene_sets(VkPipelineLayout target,VkDescriptorSet medium=VK_NULL_HANDLE) {
        if (const auto set=effects->scene_set())
            gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,target,1,1,&set,0,nullptr);
        if (environment) environment->bind(cmd,target);
        else if (sky) {
            if (const auto set=sky->environment_set())
                gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,target,2,1,&set,0,nullptr);
        }
        if (medium) gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,target,3,1,&medium,0,nullptr);
        if (target==local_layout) local_pass->bind_set(cmd,target);
    }
    void draw_scene_span(VkPipelineLayout target,std::size_t slot,std::size_t first,std::size_t count) {
        if (!scene.reflection_probes.empty()) {
            const auto& m=scene.materials[slot];
            if (m.shader && m.shader->code->sky_environment)
                environment->bind(cmd,target,room_reflection_slot(scene,scene.triangles[first]));
        }
        if (target!=local_layout) {
            draw(target,slot,first,count);
            return;
        }
        local_shadow::receiver_spans(scene,first,count,[&](auto start,auto size,bool receives) {
            const std::int32_t receiver=receives;
            gpu.CmdPushConstants(cmd,target,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,
                LocalShadowPass::receiver_offset,sizeof(receiver),&receiver);
            draw(target,slot,start,size);
        });
    }
    bool source_uses_stencil() const {
        scene_stencil::validate(scene);
        return scene_stencil::enabled(scene);
    }
    bool alpha_depth_enabled=false;
    void draw_alpha_depth() {
        bind_streams();
        bind_scene_sets(layout,VK_NULL_HANDLE);
        const auto pass=DrawPass::Opaque;
        gpu.CmdPushConstants(cmd,layout,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(pass),&pass);
        VkPipeline current=VK_NULL_HANDLE;
        for (const auto& run:geometry.view_runs) {
            const auto& m=scene.materials[run.slot];
            if (!scene_stencil::alpha_prepass(m)) continue;
            const auto* authored=find_authored(m.shader->code);
            if (!authored || !authored->alpha_depth) throw std::invalid_argument("authored alpha depth program changed during Vulkan session");
            if (authored->alpha_depth!=current)
                gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,current=authored->alpha_depth);
            draw(layout,run.slot,run.first,run.count);
        }
    }
    void draw_stencil_writers(bool pick) {
        // Source draw order is deterministic, including overlaps of distinct reference values.
        // Neither the underlying opaque depth nor the visible color/owner is modified.
        bind_streams();
        const auto pass=pick?DrawPass::MaskPick:DrawPass::Opaque;
        gpu.CmdPushConstants(cmd,layout,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(pass),&pass);
        VkPipeline current=VK_NULL_HANDLE;
        for (const auto& run:geometry.view_runs) {
            const auto& m=scene.materials[run.slot];
            if (!scene_stencil::writer(scene_stencil::state(m).op)) continue;
            const auto* authored=find_authored(m.shader->code);
            if (!authored) throw std::invalid_argument("authored stencil program changed during Vulkan session");
            const auto selected=pick?authored->pick_stamp:authored->stencil_stamp;
            if (selected!=current) gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,current=selected);
            draw(layout,run.slot,run.first,run.count);
        }
    }
    void reset_normal_target() noexcept {
        if (skin) skin->reset();
        if (!normal_surface || !normal_surface->view()) return;
        // Descriptor cache compares native handles; a released view's handle
        // can be recycled for the next active camera, so invalidate it first.
        const auto old=normal_surface->view();
        for (auto& material:descriptors)
            for (auto& view:material.spatial_views)
                if (view==old) view=VK_NULL_HANDLE;
        normal_surface->reset_target();
        stats.opaque_surface_backings=0;
    }
    void ensure_normal_surface(VkExtent2D extent,bool skin_active) {
        if (samples!=VK_SAMPLE_COUNT_1_BIT &&
            uint64_t(extent.width)*extent.height*(20u*unsigned(samples)+12u)>256u*1024*1024)
            throw std::invalid_argument("Vulkan multisample normal/roughness attachments exceed 256 MiB");
        if (normal_surface) return;
        if (options.temporal_aa || (fog&&!skin_active) || particles || point_opaque || stencil_enabled ||
            std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
                return m.toon_outline || shadow_composite(m);
            }))
            throw std::invalid_argument("Vulkan normal/roughness does not support TAA, fog, particles, points, stencil, outlines, or shadow-only receivers");
        if (!snapshot_resume_pass && !normal_resume_pass)
            normal_resume_pass=render_pass(gpu,samples,false,false,false,false,true);
        normal_surface.emplace(gpu,samples,bool(sky),skin_active&&fog_mask_enabled);
    }
    void validate_msaa_owners(VkExtent2D extent) const {
        if (samples==VK_SAMPLE_COUNT_1_BIT)
            throw std::invalid_argument("Vulkan alpha-to-coverage requires MSAA");
        if (options.temporal_aa || fog || stencil_enabled || alpha_depth_enabled || particles ||
            screen || depth_configured || normal_configured || skin_configured || point_opaque ||
            std::any_of(geometry.view_runs.begin(),geometry.view_runs.end(),[&](const auto& run) {
                const auto& m=scene.materials[run.slot];
                const auto* code=m.shader?m.shader->code.get():nullptr;
                return m.toon_outline || shadow_composite(m) || scene_stencil::visual_only(m) ||
                    (code && (code->spatial_fragment_depth || code->spatial_depth_test_inverted ||
                        code->spatial_depth_test_disabled));
            }))
            throw std::invalid_argument("Vulkan alpha-to-coverage ownership requires ordinary triangle depth and excludes TAA, fog, stencil, viewport reads, particles, points, outlines and shadow-only receivers");
        if (uint64_t(extent.width)*extent.height*(20u*unsigned(samples)+8u)>256u*1024*1024)
            throw std::invalid_argument("Vulkan multisample ownership attachments exceed 256 MiB");
    }
    void ensure_owner_pipelines(bool local_active) {
        const auto pass=msaa_owners->pass();
        const bool shadow=options.directional_shadows;
        const bool has_environment=bool(scene_environment_layout());
        const auto target=local_active?local_layout:layout;
        auto& stock=owner_stock[local_active];
        const auto builtin=select_owner_shaders(shadow,has_environment && scene.ambient,local_active);
        std::optional<Shader> builtin_vs;
        const auto stock_vertex=[&]() -> const Shader& {
            if (!builtin_vs) builtin_vs.emplace(gpu,builtin.vert,builtin.vert_bytes);
            return *builtin_vs;
        };
        if (!stock[0] || !stock[1]) {
            const Shader fs(gpu,builtin.frag,builtin.frag_bytes);
            for (unsigned blend=0;blend<stock.size();++blend) if (!stock[blend]) {
                stock[blend]=pipeline(gpu,target,pass,stock_vertex(),fs,samples,shadow,false,false,false,
                    bool(blend),!blend && auto_clip_,ShaderCullMode::Disabled,false,false,false,nullptr,
                    false,false,{},false,0,mesh_painted,false,false,false,-1,{},false,false,true);
                ++stats.program_links;
            }
        }
        for (const auto& run:geometry.view_runs) {
            const auto& material=scene.materials[run.slot];
            if (!material.shader) continue;
            auto* entry=find_authored(material.shader->code);
            if (!entry) throw std::invalid_argument("authored shader program changed during Vulkan session");
            const bool use_local=local_active && entry->local_pipeline;
            auto& handle=entry->msaa_owners[use_local];
            if (handle) continue;
            const auto& code=*entry->code;
            const auto vertex_variant=unsigned(shadow);
            const auto fragment_variant=vertex_variant+(has_environment && code.sky_environment?4u:0u)+(use_local?8u:0u);
            const auto* fragment=code.find_stage(ShaderBackend::Vk,"owner_fragment",fragment_variant);
            if (!fragment || fragment->spirv.empty())
                throw std::invalid_argument("missing Vulkan MSAA owner fragment; rebuild the shader package");
            const Shader fs(gpu,fragment->spirv.data(),fragment->spirv.size()*sizeof(uint32_t));
            const auto make=[&](const Shader& vs) {
                return pipeline(gpu,use_local?local_layout:layout,pass,vs,fs,samples,shadow,false,false,false,
                    code.spatial_color.alpha_queue(code.uses_alpha),false,code.cull,true,code.uses_vertex,false,nullptr,
                    false,false,{},false,code.vertex_channels,mesh_painted,false,code.spatial_wireframe,false,-1,
                    code.spatial_color,false,false,true);
            };
            if (code.uses_vertex) {
                const auto* vertex=code.find_stage(ShaderBackend::Vk,"owner_vertex",vertex_variant);
                if (!vertex || vertex->spirv.empty())
                    throw std::invalid_argument("missing Vulkan MSAA owner vertex; rebuild the shader package");
                const Shader vs(gpu,vertex->spirv.data(),vertex->spirv.size()*sizeof(uint32_t));
                handle=make(vs);
            } else handle=make(stock_vertex());
            ++stats.program_links;
        }
    }
    void ensure_opaque_surface_pipelines(bool local_active) {
        const auto pass=normal_surface->pass();
        const bool shadow=options.directional_shadows;
        const bool has_environment=bool(scene_environment_layout());
        const auto target=local_active?local_layout:layout;
        auto& stock=opaque_surface_pipelines[local_active];
        if (!stock) {
            const auto code=select_opaque_surface_shaders(shadow,has_environment && scene.ambient,local_active);
            const Shader vs(gpu,code.vert,code.vert_bytes),fs(gpu,code.frag,code.frag_bytes);
            stock=pipeline(gpu,target,pass,vs,fs,samples,shadow,false,false,false,false,auto_clip_,
                ShaderCullMode::Disabled,false,false,false,nullptr,false,false,{},false,0,mesh_painted,true,false,false,fog_mask());
            ++stats.program_links;
        }
        for (const auto& run:geometry.view_runs) {
            const auto& m=scene.materials[run.slot];
            if (m.blend || !m.shader) continue;
            auto* entry=find_authored(m.shader->code);
            if (!entry) throw std::invalid_argument("authored shader program changed during Vulkan session");
            const bool use_local=local_active && entry->local_pipeline;
            auto& handle=entry->opaque_surface[use_local];
            if (handle) continue;
            const auto& code=*entry->code;
            const auto variant=unsigned(shadow);
            const auto fragment_variant=variant+(has_environment && code.sky_environment?4u:0u)+(use_local?8u:0u);
            const auto* fragment=code.find_stage(ShaderBackend::Vk,code.spatial_skin_diffusion?"skin_diffusion":"opaque_surface",fragment_variant);
            if (!fragment || fragment->spirv.empty())
                throw std::invalid_argument("missing Vulkan opaque normal/roughness producer; rebuild the shader package");
            const Shader fs(gpu,fragment->spirv.data(),fragment->spirv.size()*sizeof(std::uint32_t));
            const auto make=[&](const Shader& vs) {
                return pipeline(gpu,use_local?local_layout:layout,pass,vs,fs,samples,shadow,false,false,false,false,false,
                    code.cull,true,code.uses_vertex,false,nullptr,false,false,{},false,code.vertex_channels,mesh_painted,
                    true,false,false,fog_mask(code.spatial_fog_override));
            };
            if (code.uses_vertex) {
                const auto* vertex=code.find_stage(ShaderBackend::Vk,"vertex",variant);
                if (!vertex || vertex->spirv.empty())
                    throw std::invalid_argument("missing Vulkan opaque normal/roughness vertex variant; rebuild the shader package");
                const Shader vs(gpu,vertex->spirv.data(),vertex->spirv.size()*sizeof(std::uint32_t));
                handle=make(vs);
            } else {
                const auto builtin=select_shaders(shadow,false,false);
                const Shader vs(gpu,builtin.vert,builtin.vert_bytes);
                handle=make(vs);
            }
            ++stats.program_links;
        }
    }
    void draw_main(bool local_active,bool write_normal) {
        if (geometry.view_runs.empty()) return;
        if (local_active && point_opaque)
            throw std::invalid_argument("point meshes cannot be combined with Vulkan local-light shadows");
        bind_streams();
        const auto target=local_active?local_layout:layout;
        const auto stock=active_msaa_owners?owner_stock[local_active][0]:
            write_normal?opaque_surface_pipelines[local_active]:(local_active?local_opaque:opaque);
        bind_scene_sets(target);
        const auto state=[&](VkPipeline p, DrawPass pass) {
            gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,p);
            gpu.CmdPushConstants(cmd,target,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(pass),&pass);
        };
        state(stock,flat_?DrawPass::Flat:DrawPass::Opaque);
        auto current=stock;
        for (const auto& run : geometry.view_runs) {
            const auto& material=scene.materials[run.slot];
            if (material.blend) continue;
            const bool points=scene.triangles[run.first].point_count!=0;
            auto selected=points?point_opaque:stock;
            if (material.shader) {
                const auto* authored=find_authored(material.shader->code);
                if (!authored) throw std::invalid_argument("authored shader program changed during Vulkan session");
                const bool local_shading=local_active && authored->local_pipeline;
                selected=active_msaa_owners?authored->msaa_owners[local_shading]:
                    write_normal?authored->opaque_surface[local_shading]:
                    points?authored->points:(local_shading?authored->local_pipeline:authored->pipeline);
            }
            if (selected!=current) gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,current=selected);
            draw_scene_span(target,run.slot,run.first,run.count);
        }
        if (geometry.outlined && !active_msaa_owners) {
            state(local_active?local_outline:outline,DrawPass::Outline);
            for (const auto& run : geometry.view_runs)
                if (scene.materials[run.slot].toon_outline) draw_scene_span(target,run.slot,run.first,run.count);
        }
    }
    void draw_surface_layers(const CameraView& view,VkDescriptorSet medium,bool local_active) {
        const auto explicit_draw=[&](std::size_t emitter,VkDescriptorSet state,uint32_t first_slot,uint32_t amount) {
            draw_particle_material(emitter,state,first_slot,amount,true,medium);
        };
        const auto trail_draw=[&](const ParticleTrail& trail,VkDescriptorSet history,uint32_t tick,uint32_t first,uint32_t amount) {
            const auto slot=static_cast<std::size_t>(trail.material);
            authored_trails->draw(cmd,*scene.materials[slot].shader->code,trail,descriptors[slot].set,
                uint32_t(material_stride*slot),medium,history,tick,first,amount,int(DrawPass::Blend));
        };
        if (geometry.transparent.empty()) {
            if (particles) particles->draw(cmd,view,medium,explicit_draw,trail_draw);
            return;
        }
        const auto meshes=[&](std::size_t first,std::size_t end) { draw_transparent(first,end,medium,local_active); };
        if (particles) particles->draw_mixed(cmd,view,medium,geometry.transparent,meshes,explicit_draw,trail_draw);
        else meshes(0,geometry.transparent.size());
    }
    void draw_transparent(std::size_t first,std::size_t end,VkDescriptorSet medium,bool local_active) {
        // Interleaved particle models and images bind their own vertex stream.
        if (particle_layout) bind_streams();
        const auto target=local_active?local_layout:layout;
        const auto stock=active_msaa_owners?owner_stock[local_active][1]:(local_active?local_blend:blend);
        bind_scene_sets(target,medium);
        const auto pass=DrawPass::Blend;
        gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,stock);
        gpu.CmdPushConstants(cmd,target,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(pass),&pass);
        auto current=stock;
        for (auto n=first;n<end;++n) {
            const auto& item=geometry.transparent[n];
            const auto slot=scene.triangles[item.index].material;
            const auto& m=scene.materials[slot];
            const auto* authored=m.shader?find_authored(m.shader->code):nullptr;
            if (m.shader && !authored) throw std::invalid_argument("authored shader program changed during Vulkan session");
            const bool local_shading=authored && local_active && authored->local_pipeline;
            const auto selected=!authored?stock:active_msaa_owners?authored->msaa_owners[local_shading]:
                local_shading?authored->local_pipeline:authored->pipeline;
            if (selected!=current) gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,current=selected);
            draw_scene_span(target,slot,item.index,1);
        }
    }
    template<class V> void upload(Buffer& buffer, const V* data, size_t count, Dirty dirty, std::uint64_t* counter=nullptr) {
        if (!count) return;
        if (buffer.size < count*sizeof(V)) {
            buffer=gpu.buffer(count*sizeof(V),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            dirty={0,count};
            if (counter) ++stats.vertex_buffer_reallocations;
        }
        if (!dirty.end) return;
        std::memcpy(static_cast<char*>(buffer.mapped)+dirty.first*sizeof(V),data+dirty.first,(dirty.end-dirty.first)*sizeof(V));
        buffer.flush();
        if (counter) ++*counter;
    }
    void ensure_capture_pipeline(AuthoredPipeline& entry) {
        if (entry.capture) return;
        const auto* stage=entry.code->find_stage(ShaderBackend::Vk,"vertex",4);
        if (!stage || stage->spirv.empty())
            throw std::invalid_argument("missing Vulkan authored vertex capture stage; rebuild the shader package");
        if (!shadow_capture_pass) shadow_capture_pass=make_shadow_capture_pass(gpu);
        const auto& capture=stage->spirv;
        const Shader cv(gpu,capture.data(),capture.size()*sizeof(capture.front())),
            cf(gpu,spirv::shadow_capture_frag,sizeof(spirv::shadow_capture_frag));
        entry.capture=pipeline(gpu,layout,shadow_capture_pass,cv,cf,VK_SAMPLE_COUNT_1_BIT,false,false,
            false,false,false,false,ShaderCullMode::Disabled,true,true,true,nullptr,false,false,{},false,
            entry.code->vertex_channels,mesh_painted);
    }
    bool capture_vertex_geometry(const CameraView& view,bool local_candidate,bool caster,bool material_ready) {
        auto& captured=caster?captured_caster_positions:captured_shadow_positions;
        auto& cache=caster?caster_capture_key:shadow_capture_key;
        if (geometry.local.empty() || (!shadow_capture_pass && !local_candidate)) {
            if (caster) { captured.clear(); cache.reset(); }
            return false;
        }
        const bool directional=options.directional_shadows &&
            scene_effects::directional_shadow_requested(scene,view,options.camera_texture_capture);
        const auto captures=[&](const auto& run) {
            const auto& material=scene.materials[run.slot];
            const bool camera_capture=options.camera_texture_capture;
            if (camera_capture && samples_camera_texture(scene,material)) return false;
            if (caster) {
                if (!material.shader || !material.shader->code->spatial_shadow_vertex || (!directional && !local_candidate))
                    return false;
                return std::any_of(scene.triangles.begin()+run.first,scene.triangles.begin()+run.first+run.count,
                    [&](const auto& tri) {
                        return (directional && scene_effects::casts_shadow(scene,tri,camera_capture)) ||
                               (local_candidate && local_shadow::casts(scene,tri,camera_capture));
                    });
            }
            if (capture_shader_positions(material,directional)) return true;
            if (!local_candidate || !uses_shader_vertex(material)) return false;
            return std::any_of(scene.triangles.begin()+run.first,scene.triangles.begin()+run.first+run.count,
                [&](const auto& tri) {
                    return local_shadow::casts(scene,tri,camera_capture) || (tri.receives_shadow &&
                        (tri.render_layers & view.cull_mask()) && local_shadow::visible(scene,tri,camera_capture));
                });
        };
        std::size_t capture_begin=geometry.pose.size(),capture_end=0;
        scene_effects::TemporalFingerprint spans;
        for (const auto& run:geometry.runs) if (captures(run)) {
            capture_begin=std::min(capture_begin,std::size_t(run.first)*3);
            capture_end=(run.first+run.count)*3;
            spans.add(run.first);
            spans.add(run.count);
        }
        if (!capture_end) {
            if (caster) { captured.clear(); cache.reset(); }
            return false;
        }
        if (!shadow_capture_pass) shadow_capture_pass=make_shadow_capture_pass(gpu);
        spans.add(scene_effects::authored_vertex_capture_key(scene,view,directional || local_candidate));
        const auto key=spans.value;
        if (cache==key) return false;
        cache.reset();
        const auto count=geometry.pose.size();
        if (count>scene_effects::max_authored_capture_vertices)
            throw std::invalid_argument("scene exceeds authored vertex capture limit");
        const auto width=std::uint32_t(std::min<std::size_t>(capture_end,1024));
        const VkExtent2D size{width,std::uint32_t((capture_end+width-1)/width)};
        if (!shadow_capture_fb || !same_size(size,shadow_capture_size)) {
            if (shadow_capture_fb) gpu.DestroyFramebuffer(gpu.device,std::exchange(shadow_capture_fb,VK_NULL_HANDLE),nullptr);
            shadow_capture_image=gpu.image(size,shadow_capture_format,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,color_aspect);
            const VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,shadow_capture_pass,
                1,&shadow_capture_image.view,size.width,size.height,1};
            check(gpu.CreateFramebuffer(gpu.device,&fi,nullptr,&shadow_capture_fb),"create authored shadow capture framebuffer");
            shadow_capture_size=size;
            ++stats.framebuffer_reallocations;
        }
        // Keep the shader's absolute vertex addresses. An isolated blended
        // draw near the end of an opaque mesh need not transfer its prefix.
        const auto first_row=std::uint32_t(capture_begin/width);
        const auto rows=size.height-first_row;
        const VkDeviceSize bytes=VkDeviceSize(width)*rows*sizeof(Float4);
        if (shadow_capture_readback.size<bytes) shadow_capture_readback=gpu.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        begin();
        if (!material_ready) prepare_materials();
        const VkClearValue clear{};
        const VkRect2D rect{{0,0},size};
        const VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,shadow_capture_pass,
            shadow_capture_fb,rect,1,&clear};
        gpu.CmdBeginRenderPass(cmd,&bi,VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0,0,float(size.width),float(size.height),0,1};
        gpu.CmdSetViewport(cmd,0,1,&viewport);
        gpu.CmdSetScissor(cmd,0,1,&rect);
        const std::int32_t args[]{caster?1:0,std::int32_t(size.width),std::int32_t(size.height)};
        gpu.CmdPushConstants(cmd,layout,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(args),args);
        constexpr VkDeviceSize offset=0;
        gpu.CmdBindVertexBuffers(cmd,1,1,&uv.buffer,&offset);
        gpu.CmdBindVertexBuffers(cmd,5,1,&local_vertices.buffer,&offset);
        bind_mesh_streams();
        VkPipeline current=VK_NULL_HANDLE;
        for (const auto& run:geometry.runs) {
            if (!captures(run)) continue;
            const auto& material=scene.materials[run.slot];
            auto* authored=find_authored(material.shader->code);
            if (!authored) throw std::invalid_argument("missing Vulkan authored vertex capture pipeline");
            ensure_capture_pipeline(*authored);
            if (authored->capture!=current) gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,current=authored->capture);
            draw(layout,run.slot,run.first,run.count);
        }
        gpu.CmdEndRenderPass(cmd);
        const VkBufferImageCopy copy{0,0,0,{color_aspect,0,0,1},{0,std::int32_t(first_row),0},{width,rows,1}};
        gpu.CmdCopyImageToBuffer(cmd,shadow_capture_image.image,copy_src,shadow_capture_readback.buffer,1,&copy);
        const VkBufferMemoryBarrier ready{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_HOST_READ_BIT,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,shadow_capture_readback.buffer,0,bytes};
        gpu.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&ready,0,nullptr);
        finish();
        staging.clear();
        retired_images.clear();
        shadow_capture_readback.invalidate();
        captured.resize(count);
        const auto* pixels=static_cast<const Float4*>(shadow_capture_readback.mapped);
        for (const auto& run:geometry.runs) if (captures(run)) {
            for (std::size_t i=run.first*3;i<(run.first+run.count)*3;++i) {
                const auto& p=pixels[i-std::size_t(first_row)*width];
                const Vec3 value{p[0],p[1],p[2]};
                if (p[3]!=1 || !finite(value))
                    throw std::invalid_argument("authored vertex capture was incomplete or non-finite");
                captured[i]=value;
            }
        }
        cache=key;
        return true;
    }

    void submit_base_geometry() {
        const auto n=geometry.pose.size();
        if (!n) return;
        upload(pose,geometry.pose.data(),n,geometry.pose_dirty,&stats.scene_pose_uploads);
        upload(uv,geometry.uv.data(),n,geometry.uv_dirty,&stats.scene_uv_uploads);
        upload(local_vertices,geometry.local.data(),geometry.local.size(),geometry.local_dirty);
        if (geometry.ink.empty()) upload_zero<Float4>(ink,n,zero_ink);
        else { upload(ink,geometry.ink.data(),n,{0,n}); zero_ink=false; }
    }
    void submit_effect_geometry() {
        const auto n=geometry.pose.size();
        if (!n) return;
        if (options.temporal_aa || options.directional_shadows) {
            const auto& sh=effects->shadow_vertices();
            if (sh.empty()) upload_zero<scene_effects::Clip>(shadow,n,zero_shadow);
            else { upload(shadow,sh.data(),n,{0,n}); zero_shadow=false; }
            const auto& casters=effects->shadow_caster_vertices();
            if (!casters.empty()) upload(shadow_caster,casters.data(),n,{0,n});
        }
        if (options.temporal_aa) {
            const auto& prev=effects->previous_clip();
            static_assert(sizeof(Effects::TemporalTriangleClip)==3*sizeof(Float4));
            if (prev.empty()) upload_zero<Float4>(previous,n,zero_previous);
            else { upload(previous,prev.data(),prev.size(),{0,prev.size()}); zero_previous=false; }
        }
    }
    template<class V> void upload_zero(Buffer& buf,size_t count,bool& is_zero) {
        const auto bytes=count*sizeof(V);
        if (buf.size < bytes) { buf=gpu.buffer(bytes,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT); is_zero=false; }
        if (is_zero) return;
        std::memset(buf.mapped,0,static_cast<size_t>(buf.size)); buf.flush(); is_zero=true;
    }
    VkSampler sampler(const BaseSampler& spec) {
        const SamplerKey key{spec.wrap_s,spec.wrap_t,spec.min_filter,spec.mag_filter};
        auto [found,new_key]=sampler_cache.try_emplace(key,VK_NULL_HANDLE);
        if (new_key || !found->second) {
            const auto ci=material_sampler_info(spec);
            check(gpu.CreateSampler(gpu.device,&ci,nullptr,&found->second),"create scene sampler");
            ++stats.sampler_creations;
        }
        return found->second;
    }
    void load_texture(Texture& target,const Pixel* pixels,VkExtent2D extent,VkFormat format,bool mips,
                      std::uint64_t revision = 0,const std::shared_ptr<const CanvasRgbaFrame>* web=nullptr) {
        const auto bytes=VkDeviceSize(extent.width)*extent.height*sizeof(Pixel);
        if (web && target.web_upload.buffer && target.web_upload.size!=bytes)
            throw std::invalid_argument("invalidate textures before changing web texture storage");
        uint32_t mip_levels=1;
        if (mips) for (auto length=std::max(extent.width,extent.height);length>1;length/=2) ++mip_levels;
        const bool retained=target.image.image && target.levels>=mip_levels;
        if (retained && (web ? target.web_frame==*web : target.revision==revision)) return;
        WebDamage damage{0,0,extent.width,extent.height};
        if (retained && web && *web && target.web_frame) {
            damage=web_damage(*target.web_frame,**web);
            if (!damage.width) { target.web_frame=*web; return; }
        }
        if (retained) mip_levels=target.levels;
        if (mip_levels>1) {
            VkFormatProperties features{};
            gpu.GetPhysicalDeviceFormatProperties(gpu.physical,format,&features);
            constexpr auto needs=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if ((features.optimalTilingFeatures&needs)!=needs) throw std::runtime_error("Vulkan image format does not support linear mipmap blits");
        }
        const bool upgrade=target.image.image!=VK_NULL_HANDLE;
        if (!retained) {
            if (upgrade) retired_images.push_back(std::move(target.image));
            target.image=gpu.image(extent,format,VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,
                color_aspect,VK_SAMPLE_COUNT_1_BIT,mip_levels);
        }
        if (web) {
            // The previous submission is fenced. Keep the mapped transfer buffer
            // with the web image; a null frame clears its full declared extent.
            staged_web=true;
            if (!target.web_upload.buffer) target.web_upload=gpu.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            if (!upgrade || target.web_frame!=*web) {
                if (!*web) std::memset(target.web_upload.mapped,0,static_cast<size_t>(bytes));
                else {
                    auto* dst=static_cast<std::uint8_t*>(target.web_upload.mapped);
                    const auto* src=(*web)->rgba8.data();
                    const auto rows=damage.width==extent.width ? damage.height : 1u;
                    for (auto y=damage.y;y<damage.y+damage.height;y+=rows) {
                        const auto offset=4*(extent.width*y+damage.x);
                        std::memcpy(dst+offset,src+offset,4*damage.width*rows);
                    }
                }
                target.web_upload.flush();
            }
        } else {
            staging.emplace_back(gpu.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT));
            std::memcpy(staging.back().mapped,pixels,static_cast<size_t>(bytes));
            staging.back().flush();
        }
        auto& upload=web ? target.web_upload : staging.back();
        const auto image=target.image.image;
        image_barrier(gpu,cmd,image,retained?sampled_layout:VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            retained?VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT:VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,retained?VK_ACCESS_SHADER_READ_BIT:0,VK_ACCESS_TRANSFER_WRITE_BIT,0,mip_levels);
        const VkBufferImageCopy region{4ull*(extent.width*damage.y+damage.x),extent.width,0,
            {color_aspect,0,0,1},{int(damage.x),int(damage.y),0},{damage.width,damage.height,1}};
        gpu.CmdCopyBufferToImage(cmd,upload.buffer,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region);
        int w=int(extent.width),h=int(extent.height);
        for (uint32_t level=1;level<mip_levels;++level) {
            image_barrier(gpu,cmd,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,copy_src,VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,level-1);
            const int nw=std::max(w/2,1),nh=std::max(h/2,1);
            const VkImageBlit blit{{color_aspect,level-1,0,1},{{0,0,0},{w,h,1}},
                {color_aspect,level,0,1},{{0,0,0},{nw,nh,1}}};
            gpu.CmdBlitImage(cmd,image,copy_src,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_LINEAR);
            image_barrier(gpu,cmd,image,copy_src,sampled_layout,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,level-1);
            w=nw; h=nh;
        }
        image_barrier(gpu,cmd,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,sampled_layout,VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,mip_levels-1);
        target.levels=mip_levels;
        target.revision=revision;
        if (web) target.web_frame=*web;
        if (&target!=&dummy) {
            if (!upgrade || retained) ++stats.texture_uploads;
            if (mip_levels>1) ++stats.texture_mipmap_generations;
        }
    }
    void prepare_resident_textures() {
        const auto* plan=options.texture_residency;
        if (!plan) return;
        base.resize(scene.textures.size());
        bool changed=false;
        for (std::size_t slot=0;slot<base.size();++slot) {
            if (!scene.textures[slot].camera_resident) continue;
            auto& target=base[slot];
            const auto first=plan->mip(slot);
            if (first==target.resident_first) continue;
            if (first==TextureResidencyFrame::absent) {
                retired_images.emplace_back(std::move(target.image));
                --stats.resident_texture_backings;
                stats.resident_texture_bytes-=target.resident_bytes;
                target={};
            } else {
                const auto count=plan->count(slot);
                std::array<VkBufferImageCopy,12> copies{};
                if (first>=count || count>copies.size()) throw std::logic_error("invalid Vulkan resident mip suffix");
                VkDeviceSize bytes=0;
                for (auto level=first;level<count;++level) {
                    const auto mip=plan->level(slot,level);
                    copies[level-first]={bytes,0,0,{color_aspect,level-first,0,1},{0,0,0},
                        {uint32_t(mip.width),uint32_t(mip.height),1}};
                    bytes+=VkDeviceSize(mip.width)*mip.height*sizeof(Pixel);
                }
                const auto levels=count-first;
                const auto ext=copies.front().imageExtent;
                // Allocate an image with genuinely smaller level zero and
                // fewer levels, not merely a restricted sampler or subview.
                auto next=gpu.image({ext.width,ext.height},base_texture_format,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,color_aspect,VK_SAMPLE_COUNT_1_BIT,levels);
                auto& upload=staging.emplace_back(gpu.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT));
                for (auto level=first;level<count;++level) {
                    const auto mip=plan->level(slot,level);
                    std::memcpy(static_cast<char*>(upload.mapped)+copies[level-first].bufferOffset,mip.pixels,
                        std::size_t(mip.width)*mip.height*sizeof(Pixel));
                }
                upload.flush();
                if (target.image.image) retired_images.emplace_back(std::move(target.image));
                else ++stats.resident_texture_backings;
                target.image=std::move(next);
                image_barrier(gpu,cmd,target.image.image,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,VK_ACCESS_TRANSFER_WRITE_BIT,0,levels);
                gpu.CmdCopyBufferToImage(cmd,upload.buffer,target.image.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,levels,copies.data());
                image_barrier(gpu,cmd,target.image.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,sampled_layout,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,0,levels);
                stats.resident_texture_bytes+=bytes;
                stats.resident_texture_bytes-=target.resident_bytes;
                target.levels=levels;
                target.resident_first=first;
                target.resident_bytes=bytes;
                staged_resident_bytes+=bytes;
            }
            ++staged_resident_changes;
            changed=true;
        }
        if (changed) for (std::size_t i=0;i<std::min(descriptors.size(),scene.materials.size());++i) {
            const auto slot=std::size_t(scene.materials[i].base_texture);
            if (slot<scene.textures.size() && scene.textures[slot].camera_resident) descriptors[i].base=VK_NULL_HANDLE;
        }
    }
    void descriptor_capacity(size_t n) {
        if (n<=descriptors.size()) return;
        if (descriptor_pool) gpu.DestroyDescriptorPool(gpu.device,std::exchange(descriptor_pool,VK_NULL_HANDLE),nullptr);
        descriptors.clear();
        if (n*material_stride>UINT32_MAX) throw std::runtime_error("Vulkan material buffer offsets exceed 32 bits");
        materials_ubo=gpu.buffer(n*material_stride,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        const auto count=uint32_t(n);
        const VkDescriptorPoolSize size[]{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,count*(shader_offset?2u:1u)},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,count},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,(3u+spatial_sampler_slots)*count},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,count}};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,count,
            feedback_rows?4u:3u,size};
        check(gpu.CreateDescriptorPool(gpu.device,&pi,nullptr,&descriptor_pool),"allocate material descriptor pool");
        const std::vector<VkDescriptorSetLayout> layouts(n,material_layout);
        std::vector<VkDescriptorSet> sets(n);
        const VkDescriptorSetAllocateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,descriptor_pool,count,layouts.data()};
        check(gpu.AllocateDescriptorSets(gpu.device,&di,sets.data()),"allocate material descriptors");
        descriptors.resize(n);
        for (size_t i=0;i<n;++i) descriptors[i].set=sets[i];
    }
    void prepare_materials() {
        prepare_resident_textures();
        if (geometry.runs.empty() && !particle_layout && !authored_trails) return;
        descriptor_capacity(scene.materials.size());
        const Pixel white{255,255,255,255};
        load_texture(dummy,&white,{1,1},bake_texture_format,false);
        const auto inherited=inherited_sampler(options.texture_filter);
        base.resize(scene.textures.size()); bake.resize(scene.textures.size());
        const auto blit_view=[&](int index,bool color = false) { return blitter?blitter->target_view(index,color):VK_NULL_HANDLE; };
        const auto use=[&](int index,std::vector<Texture>& images,VkFormat format,bool mips) {
            if (index<0 || blit_view(index)) return;
            const auto& src=scene.textures[size_t(index)];
            if (src.camera_resident) return; // The separately prepared sRGB base chain is the only backing.
            if (!src.web_id.empty()) {
                const auto& frame=web_texture_frame(options.web_texture_frames,size_t(index));
                const auto rgba=format==base_texture_format ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
                load_texture(images[size_t(index)],nullptr,{uint32_t(src.width),uint32_t(src.height)},rgba,mips,0,&frame);
                return;
            }
            const Pixel* pixels=src.pixels.data();
            std::uint64_t revision=0;
            if (src.camera_capture) {
                if (!options.camera_texture_frames) throw std::logic_error("camera texture sampled outside its consuming render session");
                const auto& feed=options.camera_texture_frames->get(index);
                pixels=feed.frame->pixels.data();
                revision=feed.revision;
            }
            load_texture(images[size_t(index)],pixels,{uint32_t(src.width),uint32_t(src.height)},format,mips,revision);
        };
        // Upgrade all requested mip chains before writing any descriptor that
        // uses their views. A base slot may be shared by unlike samplers.
        for (const auto& m : scene.materials) {
            if (options.camera_texture_capture && samples_camera_texture(scene,m)) continue;
            use(m.base_texture,base,base_texture_format,sampler_uses_mips(m.base_sampler.value_or(inherited).min_filter));
            use(m.lightmap,bake,bake_texture_format,sampler_uses_mips(inherited.min_filter));
            use(m.normal_texture,bake,bake_texture_format,sampler_uses_mips(inherited.min_filter));
            if (m.shader) {
                const auto& bindings=m.shader->code->spatial_samplers;
                for (std::size_t j=0;j<bindings.size();++j) {
                    const auto& policy=bindings[j];
                    if (policy.screen || policy.depth || policy.normal_roughness) continue;
                    use(m.shader->spatial_textures[j],policy.srgb?base:bake,policy.srgb?base_texture_format:bake_texture_format,
                        sampler_uses_mips(spatial_sampler_state(policy).min_filter));
                }
            }
        }
        const auto bake_sampler=sampler(inherited);
        const VkDescriptorBufferInfo scene_info{scene_ubo.buffer,0,sizeof(SceneUniforms)};
        const VkDescriptorBufferInfo material_info{materials_ubo.buffer,0,sizeof(MaterialUniforms)};
        for (size_t i=0;i<scene.materials.size();++i) {
            const auto& m=scene.materials[i];
            if (options.camera_texture_capture && samples_camera_texture(scene,m)) continue;
            const auto uniforms=pack_material_uniforms(m,(mesh_painted&1u)!=0);
            std::memcpy(static_cast<char*>(materials_ubo.mapped)+i*material_stride,&uniforms,sizeof(uniforms));
            if (m.shader) {
                if (!m.shader->code->spatial_particle_trails && !find_authored(m.shader->code))
                    throw std::invalid_argument("authored shader program changed during Vulkan session");
                const auto values=pack_shader_values(*m.shader,&scene.shader_globals);
                std::memcpy(static_cast<char*>(materials_ubo.mapped)+i*material_stride+shader_offset,&values,sizeof(values));
            }
            auto& desc=descriptors[i];
            if (feedback_rows && !desc.has_streaming_feedback) {
                const auto row=feedback_rows->row(i);
                if (row!=StreamingFeedbackRows::absent) {
                    const VkDescriptorBufferInfo info{feedback_buffer.buffer,feedback_stride*row,sizeof(std::uint32_t)};
                    const VkWriteDescriptorSet binding{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,
                        streaming_feedback_binding,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&info,nullptr};
                    gpu.UpdateDescriptorSets(gpu.device,1,&binding,0,nullptr);
                    desc.has_streaming_feedback=true;
                }
            }
            if (m.shader) {
                const auto& bindings=m.shader->code->spatial_samplers;
                for (uint32_t j=0;j<bindings.size();++j) {
                    const auto& policy=bindings[j];
                    if ((policy.depth && !active_depth_view) || (policy.normal_roughness && !active_normal_view)) continue;
                    const auto index=m.shader->spatial_textures[j];
                    auto shader_view=policy.normal_roughness?active_normal_view:policy.depth?active_depth_view:policy.screen?screen->view():
                        (policy.srgb?base:bake)[size_t(index)].image.view;
                    if (!shader_view && index>=0 && scene.textures[index].streaming_feedback) shader_view=dummy.image.view;
                    const auto shader_sampler=sampler(spatial_sampler_state(policy));
                    if (shader_view==desc.spatial_views[j] && shader_sampler==desc.spatial_samplers[j]) continue;
                    const VkDescriptorImageInfo image{shader_sampler,shader_view,sampled_layout};
                    const VkWriteDescriptorSet binding{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,5+j,0,1,
                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&image,nullptr,nullptr};
                    gpu.UpdateDescriptorSets(gpu.device,1,&binding,0,nullptr);
                    desc.spatial_views[j]=shader_view;
                    desc.spatial_samplers[j]=shader_sampler;
                }
            }
            const auto view=[&](int index,const std::vector<Texture>& images) {
                if (index<0) return dummy.image.view;
                if (auto target=blit_view(index,&images==&base)) return target;
                if (scene.textures[size_t(index)].camera_resident && !images[size_t(index)].image.view) return dummy.image.view;
                return images[size_t(index)].image.view;
            };
            const auto base_view=view(m.base_texture,base);
            const auto bake_view=view(m.lightmap,bake);
            const auto normal_view=view(m.normal_texture,bake);
            const auto base_sampler=sampler(m.base_sampler.value_or(inherited));
            if (base_view==desc.base && bake_view==desc.bake && normal_view==desc.normal &&
                base_sampler==desc.sampler && bool(m.shader)==desc.authored) continue;
            const VkDescriptorImageInfo a{base_sampler,base_view,sampled_layout},b{bake_sampler,bake_view,sampled_layout},
                normal_map{bake_sampler,normal_view,sampled_layout};
            const VkWriteDescriptorSet write[]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,0,0,1,
                    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&scene_info,nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,1,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,nullptr,&material_info,nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,2,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&a,nullptr,nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,3,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&b,nullptr,nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,normal_texture_binding,0,1,
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&normal_map,nullptr,nullptr}};
            gpu.UpdateDescriptorSets(gpu.device,uint32_t(std::size(write)),write,0,nullptr);
            // Material layouts share the widest sampler list. Lavapipe 22
            // visits even the unused bindings while lowering a draw.
            const auto used=m.shader?uint32_t(m.shader->code->spatial_samplers.size()):0u;
            for (auto j=used;j<spatial_sampler_slots;++j) {
                if (desc.spatial_views[j]==dummy.image.view) continue;
                const VkDescriptorImageInfo fallback{bake_sampler,dummy.image.view,sampled_layout};
                const VkWriteDescriptorSet binding{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,5+j,0,1,
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&fallback,nullptr,nullptr};
                gpu.UpdateDescriptorSets(gpu.device,1,&binding,0,nullptr);
                desc.spatial_views[j]=dummy.image.view;
                desc.spatial_samplers[j]=bake_sampler;
            }
            if (m.shader) {
                const VkDescriptorBufferInfo values{materials_ubo.buffer,i*material_stride+shader_offset,sizeof(ShaderValues)};
                const VkWriteDescriptorSet binding{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc.set,4,0,1,
                    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&values,nullptr};
                gpu.UpdateDescriptorSets(gpu.device,1,&binding,0,nullptr);
            }
            desc.authored=bool(m.shader);
            desc.base=base_view; desc.bake=bake_view; desc.normal=normal_view; desc.sampler=base_sampler;
        }
        materials_ubo.flush();
    }
    static size_t pixel_count(Rect r) { return size_t(r.width)*r.height; }
    struct NoReadPreparation { void operator()() const noexcept {} };
    template<class Copy,class Prepare=NoReadPreparation>
    void read(VkImage image,Rect region,size_t stride,Copy&& copy,Prepare&& prepare={}) {
        const auto size=VkDeviceSize(pixel_count(region))*stride;
        if (download.size<size) download=gpu.buffer(size,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        ScopedRenderReadback observed(options.readback_observer);
        begin();
        prepare();
        const VkBufferImageCopy box{0,0,0,{color_aspect,0,0,1},{region.x,region.y,0},
            {uint32_t(region.width),uint32_t(region.height),1}};
        gpu.CmdCopyImageToBuffer(cmd,image,copy_src,download.buffer,1,&box);
        const VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_HOST_READ_BIT,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,download.buffer,0,size};
        gpu.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&barrier,0,nullptr);
        finish();
        download.invalidate();
        copy(download.mapped);
    }
};

void pack_flat(RenderScene& scene,const std::vector<Triangle>& triangles,int width,int height,const CameraView* view) {
    if (triangles.size()>max_scene_triangles) throw std::invalid_argument("too many Vulkan flat triangles");
    if (scene.materials.empty()) scene.materials.emplace_back();
    scene.triangles.clear();
    if (triangles.empty()) return;
    std::array<double,3> lo{triangles[0][0].x,triangles[0][0].y,triangles[0][0].z},hi=lo;
    for (const auto& t : triangles) for (const auto& p : t) {
        if (!finite(p)) throw std::invalid_argument("non-finite triangle position");
        const double coords[]{p.x,p.y,p.z};
        for (size_t i=0;i<3;++i) { lo[i]=std::min(lo[i],coords[i]); hi[i]=std::max(hi[i],coords[i]); }
    }
    const auto fit=std::max((hi[0]-lo[0])/width,(hi[1]-lo[1])/height);
    if (!view && fit==0) return;
    const double scale[]{fit?1.8/(fit*width):0,fit?1.8/(fit*height):0,hi[2]==lo[2]?0:1.8/(hi[2]-lo[2])};
    scene.triangles.reserve(triangles.size());
    for (const auto& t : triangles) {
        float winding=0;
        const auto normal=face_normal(t,view?view->to_camera(t[0]):Vec3{0,0,1},winding);
        if (zero(normal) || (!view && normal.z==0)) continue;
        SceneTriangle tri{};
        for (size_t j=0;j<3;++j) {
            const auto p=t[j];
            const Vec3 position=view?p:Vec3{float((p.x-(lo[0]+hi[0])*0.5)*scale[0]),
                float((p.y-(lo[1]+hi[1])*0.5)*scale[1]),float((p.z-(lo[2]+hi[2])*0.5)*scale[2])};
            tri.vertices[j]={position,normal,{},{}};
        }
        scene.triangles.push_back(tri);
    }
}
Frame render_flat(const std::vector<Triangle>& input,int width,int height,const RenderOptions& options,
                  const Camera* camera,RenderDevice* actual) {
    VulkanRenderSession session(input,options,!camera);
    const Camera fallback{};
    auto out=session.render_final(width,height,camera?*camera:fallback);
    if (actual) *actual=session.device();
    return out;
}
} // namespace

struct VulkanRenderSession::Impl : Renderer {
    Impl(const RenderScene& scene,const RenderOptions& options) : Renderer(&scene,options,nullptr,false) {}
    Impl(const std::vector<Triangle>& triangles,const RenderOptions& options,bool auto_frame)
        : Renderer(nullptr,options,&triangles,auto_frame) {}
};
VulkanRenderSession::VulkanRenderSession(const RenderScene& scene,const RenderOptions& options) {
    if (!options.texture_residency && has_camera_resident_textures(scene))
        throw std::invalid_argument("camera-resident textures require a neutral RenderSession");
    impl_=std::make_unique<Impl>(scene,options);
}
VulkanRenderSession::VulkanRenderSession(const std::vector<Triangle>& triangles,const RenderOptions& options,bool auto_frame)
    : impl_(std::make_unique<Impl>(triangles,options,auto_frame)) {}
VulkanRenderSession::~VulkanRenderSession()=default;
const RenderDevice& VulkanRenderSession::device() const { impl_->check_thread(); return impl_->gpu.info; }
const RenderSessionStats& VulkanRenderSession::stats() const { impl_->check_thread(); return impl_->stats; }
Frame VulkanRenderSession::render(int width,int height,const Camera& camera) {
    return render_region(width,height,camera,{0,0,width,height});
}
Frame VulkanRenderSession::render_region(int width,int height,const Camera& camera,VulkanRenderRect region) {
    check_rect(region,check_extent(width,height,impl_->options.msaa_samples));
    impl_->render(width,height,camera,false);
    return impl_->read_color(region);
}
Frame VulkanRenderSession::render_patch(int width,int height,const Camera& camera,VulkanRenderRect region) {
    check_rect(region,check_extent(width,height,impl_->options.msaa_samples));
    impl_->render(width,height,camera,false,&region);
    return impl_->read_color(region);
}
Frame VulkanRenderSession::render_final(int width,int height,const Camera& camera) {
    impl_->render(width,height,camera,true);
    return impl_->read_color({0,0,width,height});
}
std::vector<std::uint16_t> VulkanRenderSession::bake_linear_rgba16(int side,const Camera& camera) {
    if (!impl_->options.author_linear_capture || side<16 || side>512)
        throw std::invalid_argument("invalid author cube face capture");
    impl_->render(side,side,camera,true);
    return impl_->read_linear_bake();
}
void VulkanRenderSession::read_alpha(VulkanRenderRect region,std::vector<uint8_t>& alpha) { impl_->read_alpha(region,alpha); }
void VulkanRenderSession::read_mask_pick(std::vector<uint32_t>& owners) { impl_->read_pick(full_rect(impl_->extent()),owners); }
void VulkanRenderSession::read_mask_pick_region(VulkanRenderRect region,std::vector<uint32_t>& owners) { impl_->read_pick(region,owners); }
void VulkanRenderSession::invalidate_textures() { impl_->invalidate(); }
bool VulkanRenderSession::temporal_pending() const { impl_->check_thread(); return impl_->effects->temporal_pending(); }
void VulkanRenderSession::reset_temporal_history() { impl_->check_thread(); impl_->effects->reset_temporal_history(); }
RenderDevice query_vulkan_device(const RenderOptions& options) { return vk::Device(checked(options,false)).info; }
Frame render_vulkan(const std::vector<Triangle>& scene,int width,int height,const RenderOptions& options,RenderDevice* actual) {
    return render_flat(scene,width,height,options,nullptr,actual);
}
Frame render_vulkan(const std::vector<Triangle>& scene,int width,int height,const RenderOptions& options,const Camera& camera,RenderDevice* actual) {
    return render_flat(scene,width,height,options,&camera,actual);
}
Frame render_vulkan(const RenderScene& scene,int width,int height,const RenderOptions& options,const Camera& camera,RenderDevice* actual) {
    VulkanRenderSession session(scene,options);
    auto out=session.render_final(width,height,camera);
    if (actual) *actual=session.device();
    return out;
}
} // namespace domiro
