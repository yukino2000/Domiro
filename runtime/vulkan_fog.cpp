// SPDX-License-Identifier: MIT
#include "vulkan_fog.hpp"
#include "shaders/effects_fullscreen_vert.inc"
#include "shaders/fog_composite_frag.inc"
#include "shaders/fog_composite_ms_frag.inc"

#include <algorithm>
#include <cstring>
#include <map>
#include <limits>
#include <utility>

namespace domiro::vk {
namespace {
constexpr auto sample_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr auto depth_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
constexpr auto color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto lighting_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
constexpr auto volume_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
constexpr auto fog_extent_limit = 64.0;
constexpr std::uint32_t depth_slices = 64;

using Float4 = std::array<float,4>;
struct ViewBlock {
    Float4 eye_near, right_half_x, up_half_y, forward_perspective, far_time_frame;
    std::array<std::int32_t,4> grid;
    Float4 illumination_background, frame_reciprocal;
};
struct VolumeBlock { Float4 position_shape, size; ShaderValues values; Float4 rotation; };
static_assert(sizeof(ViewBlock)==128 && offsetof(VolumeBlock,rotation)==288 && sizeof(VolumeBlock)==304);

VkDescriptorSetLayout set_layout(Device& d, bool compose) {
    const auto stage = VkShaderStageFlags(compose ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_COMPUTE_BIT);
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,stage,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,stage,nullptr},
        {2,compose ? VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,stage,nullptr},
    };
    const VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
    VkDescriptorSetLayout out{};
    check(d.CreateDescriptorSetLayout(d.device,&info,nullptr,&out),"create fog descriptor layout");
    return out;
}

VkPipelineLayout pipeline_layout(Device& d, VkDescriptorSetLayout set) {
    const VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&set,0,nullptr};
    VkPipelineLayout out{};
    check(d.CreatePipelineLayout(d.device,&info,nullptr,&out),"create fog pipeline layout");
    return out;
}

VkRenderPass make_pass(Device& d,VkSampleCountFlagBits samples,VkFormat depthFormat) {
    const bool mask=depthFormat!=scene_depth;
    const VkAttachmentDescription attachments[]{
        {0,scene_color,samples,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,sample_layout,sample_layout},
        {0,depthFormat,samples,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_DONT_CARE,
            mask?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE,depth_layout,depth_layout},
    };
    const VkAttachmentReference color{0,color_layout}, depth{1,depth_layout};
    const VkSubpassDescription subpass{0,VK_PIPELINE_BIND_POINT_GRAPHICS,1,&depth,1,&color,nullptr,&depth,0,nullptr};
    constexpr auto depth_tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    constexpr auto color_output=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkSubpassDependency dependencies[]{
        {VK_SUBPASS_EXTERNAL,0,color_output | depth_tests,color_output | depth_tests | lighting_stage,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,VK_DEPENDENCY_BY_REGION_BIT},
        {0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,lighting_stage,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,0},
    };
    const VkInputAttachmentAspectReference depth_aspect{0,0,VK_IMAGE_ASPECT_DEPTH_BIT};
    const VkRenderPassInputAttachmentAspectCreateInfo aspects{
        VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO,nullptr,1,&depth_aspect};
    const VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,mask?&aspects:nullptr,0,2,attachments,1,&subpass,2,dependencies};
    VkRenderPass out{};
    check(d.CreateRenderPass(d.device,&info,nullptr,&out),"create fog composite render pass");
    return out;
}

struct Module {
    Device& d;
    VkShaderModule handle;
    Module(Device& device,const uint32_t* words,std::size_t size) : d(device),handle(d.shader(words,size)) {}
    ~Module() { d.DestroyShaderModule(d.device,handle,nullptr); }
    Module(const Module&) = delete;
    VkPipelineShaderStageCreateInfo stage(VkShaderStageFlagBits kind) const {
        return {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,kind,handle,"main",nullptr};
    }
};

VkPipeline compose_pipeline(Device& d, VkRenderPass pass, VkPipelineLayout layout,VkSampleCountFlagBits samples,bool mask) {
    using namespace vulkan_scene::spirv;
    const Module vert(d,effects_fullscreen_vert,sizeof(effects_fullscreen_vert));
    const bool multisampled=samples!=VK_SAMPLE_COUNT_1_BIT;
    const Module frag(d,multisampled?fog_composite_ms_frag:fog_composite_frag,
                        multisampled?sizeof(fog_composite_ms_frag):sizeof(fog_composite_frag));
    const VkPipelineShaderStageCreateInfo stages[]{vert.stage(VK_SHADER_STAGE_VERTEX_BIT),frag.stage(VK_SHADER_STAGE_FRAGMENT_BIT)};
    VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.scissorCount=viewport.viewportCount=1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode=VK_POLYGON_MODE_FILL;
    raster.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo multi{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineDepthStencilStateCreateInfo depth_state{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    if (mask) {
        depth_state.stencilTestEnable=VK_TRUE;
        depth_state.front=depth_state.back={VK_STENCIL_OP_KEEP,VK_STENCIL_OP_KEEP,VK_STENCIL_OP_KEEP,
            VK_COMPARE_OP_EQUAL,1u,0u,0u};
    }
    multi.rasterizationSamples=samples;
    multi.sampleShadingEnable=multisampled?VK_TRUE:VK_FALSE;
    multi.minSampleShading=1.f;
    constexpr auto components=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
    const VkPipelineColorBlendAttachmentState blend_state{VK_TRUE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        VK_BLEND_OP_ADD,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,components};
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount=1;
    blend.pAttachments=&blend_state;
    constexpr VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dynamics{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,states};
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount=2;
    info.pStages=stages;
    info.pVertexInputState=&vertex;
    info.pInputAssemblyState=&assembly;
    info.pViewportState=&viewport;
    info.pRasterizationState=&raster;
    info.pDepthStencilState=&depth_state;
    info.pMultisampleState=&multi;
    info.pColorBlendState=&blend;
    info.pDynamicState=&dynamics;
    info.layout=layout;
    info.renderPass=pass;
    VkPipeline out{};
    check(d.CreateGraphicsPipelines(d.device,VK_NULL_HANDLE,1,&info,nullptr,&out),"create fog composite pipeline");
    return out;
}

void field_barrier(Device& d, VkCommandBuffer cmd, VkBuffer field,
                   VkPipelineStageFlags from, VkPipelineStageFlags to, VkAccessFlags writes, VkAccessFlags next) {
    const VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,writes,next,
        VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,field,0,VK_WHOLE_SIZE};
    d.CmdPipelineBarrier(cmd,from,to,0,0,nullptr,1,&barrier,0,nullptr);
}
} // namespace

struct FogPass::Impl {
    struct Slot {
        std::shared_ptr<const ShaderBytecode> code;
        VkDescriptorSet set{};
        Buffer values;
    };
    Device& d;
    std::vector<Slot> volumes;
    std::map<const ShaderBytecode*,VkPipeline> programs;
    VkDescriptorSetLayout volume_set_layout{}, compose_set_layout{};
    VkDescriptorPool pool{};
    VkDescriptorSet compose_set{};
    VkPipelineLayout volume_layout{}, compose_layout{};
    VkRenderPass pass{};
    VkFramebuffer fb{};
    VkPipeline composite{};
    VkExtent2D extent{};
    std::array<std::int32_t,4> grid{};
    Buffer camera, cells;

    explicit Impl(Device& device) : d(device) {}
    ~Impl() {
        reset_target();
        for (const auto& [key,pipeline] : programs) if (pipeline) d.DestroyPipeline(d.device,pipeline,nullptr);
        if (composite) d.DestroyPipeline(d.device,composite,nullptr);
        if (pass) d.DestroyRenderPass(d.device,pass,nullptr);
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (compose_layout) d.DestroyPipelineLayout(d.device,compose_layout,nullptr);
        if (volume_layout) d.DestroyPipelineLayout(d.device,volume_layout,nullptr);
        if (compose_set_layout) d.DestroyDescriptorSetLayout(d.device,compose_set_layout,nullptr);
        if (volume_set_layout) d.DestroyDescriptorSetLayout(d.device,volume_set_layout,nullptr);
    }
    VkDescriptorSet allocate(VkDescriptorSetLayout layout) {
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&layout};
        VkDescriptorSet set{};
        check(d.AllocateDescriptorSets(d.device,&ai,&set),"allocate fog descriptor set");
        return set;
    }
    void init(const FogScene& scene,VkSampleCountFlagBits samples,VkFormat depthFormat_) {
        depthFormat=depthFormat_;
        if (scene.volumes.empty() || scene.volumes.size()>max_fog_volumes) throw std::invalid_argument("invalid Vulkan fog volume count");
        if (!(d.queue_flags & VK_QUEUE_COMPUTE_BIT))
            throw std::runtime_error("Vulkan fog requires a compute-capable graphics queue");
        const auto count=static_cast<std::uint32_t>(scene.volumes.size());
        camera=d.buffer(sizeof(ViewBlock),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        volume_set_layout=set_layout(d,false);
        compose_set_layout=set_layout(d,true);
        volume_layout=pipeline_layout(d,volume_set_layout);
        compose_layout=pipeline_layout(d,compose_set_layout);
        const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,2*count+1},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,count+1},{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,1}};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,count+1,3,sizes};
        check(d.CreateDescriptorPool(d.device,&pi,nullptr,&pool),"create fog descriptor pool");
        compose_set=allocate(compose_set_layout);
        pass=make_pass(d,samples,depthFormat);
        composite=compose_pipeline(d,pass,compose_layout,samples,depthFormat!=scene_depth);
        volumes.reserve(count);
        for (const auto& volume : scene.volumes) {
            const auto& code=volume.shader.code;
            if (!code || code->mode!=ShaderMode::Fog) throw std::invalid_argument("fog volume has no fog shader");
            const auto* stage=fog_compute_stage(*code);
            if (!stage || stage->spirv.empty()) throw std::invalid_argument("Vulkan fog compute stage unavailable");
            auto [it,fresh]=programs.try_emplace(code.get(),VK_NULL_HANDLE);
            if (fresh) {
                const auto& words=stage->spirv;
                const Module module(d,words.data(),words.size()*sizeof(words.front()));
                const VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,nullptr,0,
                    module.stage(VK_SHADER_STAGE_COMPUTE_BIT),volume_layout,VK_NULL_HANDLE,-1};
                check(d.CreateComputePipelines(d.device,VK_NULL_HANDLE,1,&info,nullptr,&it->second),"create fog volume compute pipeline");
            }
            volumes.push_back({code,allocate(volume_set_layout),d.buffer(sizeof(VolumeBlock),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)});
        }
    }
    void reset_target() noexcept {
        if (fb) d.DestroyFramebuffer(d.device,std::exchange(fb,VK_NULL_HANDLE),nullptr);
        if (inputDepth) d.DestroyImageView(d.device,std::exchange(inputDepth,VK_NULL_HANDLE),nullptr);
        extent={};
    }
    VkFormat depthFormat=scene_depth;
    VkImageView inputDepth=VK_NULL_HANDLE;
    void resize(VkExtent2D size, VkImageView sceneColor, const Image& sceneDepth) {
        reset_target();
        if (!size.width || !size.height || !sceneColor || !sceneDepth.view) throw std::invalid_argument("invalid fog target");
        grid={int(std::clamp((size.width+7)/8,16u,96u)),int(std::clamp((size.height+7)/8,16u,96u)),depth_slices,0};
        const auto bytes=VkDeviceSize(grid[0])*grid[1]*grid[2]*sizeof(Float4)*2;
        if (bytes>d.properties.limits.maxStorageBufferRange) throw std::runtime_error("Vulkan fog field exceeds device storage range");
        if (cells.size<bytes) cells=d.buffer(bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT,false);
        const VkImageView attachments[]{sceneColor,sceneDepth.view};
        const VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,2,attachments,size.width,size.height,1};
        check(d.CreateFramebuffer(d.device,&fi,nullptr,&fb),"create fog composite framebuffer");
        const VkDescriptorBufferInfo vi{camera.buffer,0,sizeof(ViewBlock)}, ci{cells.buffer,0,bytes};
        if (depthFormat!=scene_depth) {
            const VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,sceneDepth.image,
                VK_IMAGE_VIEW_TYPE_2D,depthFormat,{}, {VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1}};
            check(d.CreateImageView(d.device,&vi,nullptr,&inputDepth),"create material fog depth input view");
        }
        const VkDescriptorImageInfo depth{VK_NULL_HANDLE,inputDepth?inputDepth:sceneDepth.view,depth_layout};
        const auto write=[&](VkDescriptorSet set, const VkDescriptorBufferInfo* uniforms, const VkDescriptorImageInfo* image) {
            const VkWriteDescriptorSet writes[]{
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&vi,nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,1,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&ci,nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,2,0,1,image?VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
                    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,image,uniforms,nullptr},
            };
            d.UpdateDescriptorSets(d.device,3,writes,0,nullptr);
        };
        write(compose_set,nullptr,&depth);
        for (const auto& slot : volumes) {
            const VkDescriptorBufferInfo ui{slot.values.buffer,0,sizeof(VolumeBlock)};
            write(slot.set,&ui,nullptr);
        }
        extent=size;
    }
    void begin_composite(VkCommandBuffer cmd, const FogScene& scene, const CameraView& view, const SceneLight* directional,
                         const std::vector<ShaderUniform>& globals, float time, bool affectBackground) {
        if (!fb || scene.volumes.size()!=volumes.size()) throw std::logic_error("Vulkan fog volume inventory changed during session");
        const auto rows=view.projection_rows();
        const auto near_clip=view.near_distance(), far_clip=view.far_distance();
        std::array<float,20> r{};
        for (std::size_t i=0;i<r.size();++i) {
            if (std::abs(rows[i])>std::numeric_limits<float>::max()) throw std::invalid_argument("fog camera outside renderer range");
            r[i]=float(rows[i]);
        }
        const auto intensity=directional ? std::clamp(directional->intensity*0.25f,0.0f,16.0f) : 0.f;
        const auto color=directional ? directional->color : Vec3{};
        const auto fog_far=std::max(near_clip,std::min(far_clip,fog_extent_limit));
        const ViewBlock constants{{r[0],r[1],r[2],float(near_clip)},{r[4],r[5],r[6],r[7]},
            {r[8],r[9],r[10],r[11]},{r[12],r[13],r[14],r[15]},
            {float(fog_far),time,r[16],r[17]},grid,
            {0.2f+intensity*color.x,0.2f+intensity*color.y,0.2f+intensity*color.z,affectBackground ? 1.0f : 0.0f},
            {1.0f/float(extent.width),1.0f/float(extent.height),0,0}};
        std::memcpy(camera.mapped,&constants,sizeof(constants));
        camera.flush();
        for (std::size_t i=0;i<volumes.size();++i) {
            const auto& volume=scene.volumes[i];
            const auto& slot=volumes[i];
            if (slot.code!=volume.shader.code) throw std::logic_error("Vulkan fog program changed during session");
            const auto& p=volume.position;
            const auto& s=volume.size;
            const VolumeBlock block{{p[0],p[1],p[2],float(volume.shape)},{s[0],s[1],s[2],0},
                pack_shader_values(volume.shader,&globals),volume.rotation};
            std::memcpy(slot.values.mapped,&block,sizeof(block));
            slot.values.flush();
        }
        const auto shader_rw=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        d.CmdFillBuffer(cmd,cells.buffer,0,VK_WHOLE_SIZE,0);
        field_barrier(d,cmd,cells.buffer,VK_PIPELINE_STAGE_TRANSFER_BIT,volume_stage,VK_ACCESS_TRANSFER_WRITE_BIT,shader_rw);
        for (const auto& slot : volumes) {
            d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,programs.at(slot.code.get()));
            d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,volume_layout,0,1,&slot.set,0,nullptr);
            d.CmdDispatch(cmd,(grid[0]+3)/4,(grid[1]+3)/4,(grid[2]+3)/4);
            const bool last=&slot==&volumes.back();
            field_barrier(d,cmd,cells.buffer,volume_stage,last?lighting_stage:volume_stage,VK_ACCESS_SHADER_WRITE_BIT,
                last?VK_ACCESS_SHADER_READ_BIT:shader_rw);
        }
        const VkRect2D rect{{0,0},extent};
        const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,fb,rect,0,nullptr};
        const VkViewport viewport{0,0,float(extent.width),float(extent.height),0,1};
        d.CmdBeginRenderPass(cmd,&begin,VK_SUBPASS_CONTENTS_INLINE);
        d.CmdSetViewport(cmd,0,1,&viewport);
        d.CmdSetScissor(cmd,0,1,&rect);
        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,composite);
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,compose_layout,0,1,&compose_set,0,nullptr);
        d.CmdDraw(cmd,3,1,0,0);
    }
};

FogPass::FogPass(Device& device,const FogScene& scene,VkSampleCountFlagBits samples,VkFormat depthFormat)
    : impl_(std::make_unique<Impl>(device)) { impl_->init(scene,samples,depthFormat); }
FogPass::~FogPass()=default;
void FogPass::reset_target() noexcept { impl_->reset_target(); }
void FogPass::resize(VkExtent2D extent,VkImageView color,const Image& depth) { impl_->resize(extent,color,depth); }
VkRenderPass FogPass::pass() const noexcept { return impl_->pass; }
VkDescriptorSetLayout FogPass::scene_layout() const noexcept { return impl_->compose_set_layout; }
VkDescriptorSet FogPass::scene_set() const noexcept { return impl_->compose_set; }
void FogPass::begin_composite(VkCommandBuffer command,const FogScene& scene,const CameraView& view,const SceneLight* directional,
                              const std::vector<ShaderUniform>& globals,float time,bool affectBackground) {
    impl_->begin_composite(command,scene,view,directional,globals,time,affectBackground);
}
} // namespace domiro::vk
