// SPDX-License-Identifier: MIT
#pragma once

#include "scene_particles.hpp"
#include "vulkan_device.hpp"
#include "shaders/particle_trail_comp.inc"
#include <cstring>

namespace domiro::vk {
class ParticleTrailRecords {
    static constexpr VkDeviceSize history_stride = 48;
    struct Slot {
        Buffer history;
        VkDescriptorSet set{};
        std::uint32_t amount = 0;
        ParticleTrail trail{};
    };
    Device& d;
    std::array<Slot,max_particle_emitters> slots;
    VkDescriptorSetLayout bindings{};
    VkDescriptorPool pool{};
    VkPipelineLayout compute_layout{}, draw_layout_{};
    VkPipeline compute{};
    void destroy() noexcept {
        if (compute) d.DestroyPipeline(d.device,compute,nullptr);
        if (draw_layout_) d.DestroyPipelineLayout(d.device,draw_layout_,nullptr);
        if (compute_layout) d.DestroyPipelineLayout(d.device,compute_layout,nullptr);
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (bindings) d.DestroyDescriptorSetLayout(d.device,bindings,nullptr);
    }
public:
    struct View {
        std::array<float,16> matrix;
        std::array<float,4> params, forward;
    };
    static_assert(sizeof(View)==96);
    ParticleTrailRecords(Device& d,std::uint32_t count,VkDescriptorSetLayout fog,bool default_draw) : d(d) {
        try {
            const VkDescriptorSetLayoutBinding fields[]{
                {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT|VK_SHADER_STAGE_VERTEX_BIT,nullptr},
                {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT|VK_SHADER_STAGE_VERTEX_BIT,nullptr}};
            const VkDescriptorSetLayoutCreateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,2,fields};
            check(d.CreateDescriptorSetLayout(d.device,&ds,nullptr,&bindings),"create particle trail descriptor layout");
            const VkDescriptorPoolSize storage{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,count*2};
            const VkDescriptorPoolCreateInfo ps{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,count,1,&storage};
            check(d.CreateDescriptorPool(d.device,&ps,nullptr,&pool),"create particle trail descriptor pool");
            const VkDescriptorSetLayout sets[]{bindings,fog};
            const auto layout = [&](VkPipelineLayout& dst,VkShaderStageFlags stage,std::uint32_t size,std::uint32_t set_count) {
                const VkPushConstantRange push{stage,0,size};
                const VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,set_count,sets,1,&push};
                check(d.CreatePipelineLayout(d.device,&info,nullptr,&dst),"create particle trail pipeline layout");
            };
            layout(compute_layout,VK_SHADER_STAGE_COMPUTE_BIT,16,1);
            if (default_draw) layout(draw_layout_,VK_SHADER_STAGE_VERTEX_BIT,sizeof(View),fog?2:1);
            using namespace vulkan_scene::spirv;
            const auto shader = d.shader(particle_trail_comp,sizeof(particle_trail_comp));
            const VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,
                VK_SHADER_STAGE_COMPUTE_BIT,shader,"main",nullptr};
            const VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,nullptr,0,stage,compute_layout,VK_NULL_HANDLE,-1};
            const auto status = d.CreateComputePipelines(d.device,VK_NULL_HANDLE,1,&info,nullptr,&compute);
            d.DestroyShaderModule(d.device,shader,nullptr);
            check(status,"create particle trail recorder");
        } catch (...) { destroy(); throw; }
    }
    ~ParticleTrailRecords() { destroy(); }
    ParticleTrailRecords(const ParticleTrailRecords&) = delete;
    ParticleTrailRecords& operator=(const ParticleTrailRecords&) = delete;
    VkPipelineLayout draw_layout() const { return draw_layout_; }
    VkDescriptorSetLayout history_layout() const { return bindings; }
    VkDescriptorSet history_set(std::size_t i) const { return slots[i].set; }
    const ParticleTrail& config(std::size_t i) const { return slots[i].trail; }
    bool enabled(std::size_t i) const { return slots[i].set != VK_NULL_HANDLE; }
    void add(std::size_t index,std::uint32_t amount,const ParticleTrail& trail,const Buffer& state) {
        auto& slot=slots[index];
        if (trail.ticks < 2 || trail.ticks > max_particle_trail_ticks || !(trail.width>=.001f && trail.width<=100.f))
            throw std::invalid_argument("invalid particle trail configuration");
        const auto bytes=VkDeviceSize(amount)*trail.ticks*history_stride;
        if (bytes > d.properties.limits.maxStorageBufferRange)
            throw std::invalid_argument("particle trail exceeds Vulkan storage range");
        slot.history=d.buffer(bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,false);
        slot.amount=amount;
        slot.trail=trail;
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&bindings};
        check(d.AllocateDescriptorSets(d.device,&ai,&slot.set),"allocate particle trail set");
        const VkDescriptorBufferInfo src{state.buffer,0,state.size},dst{slot.history.buffer,0,slot.history.size};
        const VkWriteDescriptorSet writes[]{
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,slot.set,0,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&src,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,slot.set,1,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&dst,nullptr}};
        d.UpdateDescriptorSets(d.device,2,writes,0,nullptr);
    }
    void record(VkCommandBuffer cmd,std::size_t index,std::uint32_t tick,const Buffer& state) {
        const auto& slot=slots[index];
        if (!slot.set) return;
        const VkBufferMemoryBarrier barriers[]{
            {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,
                VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,state.buffer,0,state.size},
            {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_WRITE_BIT,
                VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,slot.history.buffer,0,slot.history.size}};
        d.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,2,barriers,0,nullptr);
        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,compute);
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,compute_layout,0,1,&slot.set,0,nullptr);
        const std::array<std::uint32_t,4> args{tick,slot.amount,slot.trail.ticks,0};
        d.CmdPushConstants(cmd,compute_layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(args),args.data());
        d.CmdDispatch(cmd,(slot.amount+63)/64,1,1);
    }
    void ready_to_draw(VkCommandBuffer cmd,std::size_t index) {
        const auto& slot=slots[index];
        if (!slot.set) return;
        const VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,
            VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,slot.history.buffer,0,slot.history.size};
        d.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,0,0,nullptr,1,&barrier,0,nullptr);
    }
    void draw(VkCommandBuffer cmd,std::size_t index,VkPipeline graphics,VkDescriptorSet fog,View view,
              std::uint32_t tick,std::uint32_t first,std::uint32_t count) {
        const auto& slot=slots[index];
        if (!slot.set || tick == 0) return;
        view.params[0]=slot.trail.width;
        static_assert(sizeof(float)==sizeof(std::uint32_t));
        std::memcpy(&view.params[1],&tick,sizeof(tick));
        std::memcpy(&view.params[2],&slot.trail.ticks,sizeof(slot.trail.ticks));
        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,graphics);
        const VkDescriptorSet sets[]{slot.set,fog};
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,draw_layout_,0,fog?2:1,sets,0,nullptr);
        d.CmdPushConstants(cmd,draw_layout_,VK_SHADER_STAGE_VERTEX_BIT,0,sizeof(view),&view);
        d.CmdDraw(cmd,(slot.trail.ticks-1)*6,count,0,first);
    }
};
} // namespace domiro::vk
