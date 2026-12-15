// SPDX-License-Identifier: MIT
#pragma once
#include "scene.hpp"
#include "vulkan_device.hpp"

namespace domiro::vk {
class AuthoredTrailGraphics {
    Device& gpu;
    VkPipelineLayout layout{};
    struct Entry { const ShaderBytecode* code; VkPipeline pipeline; };
    std::vector<Entry> pipelines;
    struct Push { int pass; float width; std::uint32_t tick, history; };
    static_assert(sizeof(Push)==16);
    static constexpr auto stages=VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT;
public:
    explicit AuthoredTrailGraphics(Device& gpu):gpu(gpu){}
    ~AuthoredTrailGraphics() {
        for (const auto& p:pipelines) if (p.pipeline) gpu.DestroyPipeline(gpu.device,p.pipeline,nullptr);
        if (layout) gpu.DestroyPipelineLayout(gpu.device,layout,nullptr);
    }
    AuthoredTrailGraphics(const AuthoredTrailGraphics&)=delete;
    AuthoredTrailGraphics& operator=(const AuthoredTrailGraphics&)=delete;
    explicit operator bool() const noexcept { return layout!=VK_NULL_HANDLE; }
    template<class Build>
    void setup(const RenderScene& scene,VkDescriptorSetLayout material,VkDescriptorSetLayout empty,
               VkDescriptorSetLayout fog,VkDescriptorSetLayout history,Build&& build) {
        for (const auto& e:scene.particles) {
            if (!e.trail || e.trail->material<0) continue;
            const auto& m=scene.materials.at(e.trail->material);
            if (!m.shader || !m.shader->code->spatial_particle_trails)
                throw std::invalid_argument("invalid Vulkan particle trail material");
            const auto* code=m.shader->code.get();
            if (std::any_of(pipelines.begin(),pipelines.end(),[&](const auto& p){return p.code==code;})) continue;
            if (!layout) {
                if (gpu.properties.limits.maxBoundDescriptorSets<5)
                    throw std::invalid_argument("Vulkan authored particle trails require five descriptor sets");
                const VkDescriptorSetLayout sets[]{material,empty,empty,fog?fog:empty,history};
                constexpr VkPushConstantRange push{stages,0,sizeof(Push)};
                const VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,5,sets,1,&push};
                check(gpu.CreatePipelineLayout(gpu.device,&info,nullptr,&layout),"create authored particle trail layout");
            }
            const auto* vert=code->find_stage(ShaderBackend::Vk,"trail_vertex");
            const auto* frag=code->find_stage(ShaderBackend::Vk,"trail_fragment",fog?1u:0u);
            if (!vert || !frag) throw std::invalid_argument("missing Vulkan authored particle trail stages");
            pipelines.push_back({code,VK_NULL_HANDLE});
            pipelines.back().pipeline=build(layout,*vert,*frag,code->cull);
        }
    }
    void draw(VkCommandBuffer cmd,const ShaderBytecode& code,const ParticleTrail& trail,VkDescriptorSet material,
              std::uint32_t offset,VkDescriptorSet medium,VkDescriptorSet history,std::uint32_t tick,
              std::uint32_t first,std::uint32_t amount,int pass) {
        const auto found=std::find_if(pipelines.begin(),pipelines.end(),[&](const auto& p){return p.code==&code;});
        if (found==pipelines.end()) throw std::logic_error("particle trail program changed during Vulkan session");
        gpu.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,found->pipeline);
        gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&material,1,&offset);
        if (medium) gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,3,1,&medium,0,nullptr);
        gpu.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,4,1,&history,0,nullptr);
        const Push args{pass,trail.width,tick,trail.ticks};
        gpu.CmdPushConstants(cmd,layout,stages,0,sizeof(args),&args);
        gpu.CmdDraw(cmd,(trail.ticks-1)*6,amount,0,first);
    }
};
}
