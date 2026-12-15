// SPDX-License-Identifier: MIT
#pragma once

#include "camera.hpp"
#include "scene_particles.hpp"
#include "vulkan_device.hpp"
#include "vulkan_particle_collision.hpp"
#include "shaders/particle_instance_frag.inc"
#include "shaders/particle_instance_fog_frag.inc"
#include "shaders/particle_instance_vert.inc"
#include "shaders/particle_trail_vert.inc"
#include "vulkan_particle_trails.hpp"
#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>
#include <set>

namespace domiro::vk {
class ParticlePass {
    static constexpr VkDeviceSize stride = 224; // std430 Particle in the compute and instance stages.
    static constexpr VkDeviceSize emission_header = 16, emission_stride = 112; // std430 Emission.
    struct Step {
        std::array<std::uint32_t, 4> step;
        std::array<float, 4> position;
        std::array<std::uint32_t, 4> seed;
        std::array<std::array<float,4>,3> joint_axes{};
    };
    struct View { std::array<float, 16> matrix; std::array<float, 4> size; };
    static_assert(sizeof(Step) == 96 && sizeof(View) == 80);
    using Float4 = std::array<float,4>;
    struct FieldInput {
        Float4 position_shape, axis_x, axis_y, axis_z, half_extents;
    };
    struct Fields {
        Float4 settings;
        std::array<FieldInput,max_particle_colliders> colliders;
        std::array<FieldInput,max_particle_attractors> attractors;
        std::array<Float4,3> emitter_axes;
        Float4 emitter_ratio;
    };
    static_assert(sizeof(FieldInput) == 80 && sizeof(Fields) == 80 + 80 * (max_particle_colliders + max_particle_attractors));
    struct Instance {
        std::string id;
        std::shared_ptr<const ShaderBytecode> code;
        std::uint32_t amount = 0, next = 0, recorded_next = 0;
        std::uint32_t model_mask = 0;
        float size = 0;
        bool explicit_draw = false, model_draw = false;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkPipeline compute = VK_NULL_HANDLE;
        Buffer state, values, fields;
        Buffer center_readback;
        std::vector<VkBufferCopy> center_regions;
        ShaderValues uploaded{};
        bool values_ready = false;
    };
    Device& d;
    std::vector<Instance> instances;
    ParticleGraph graph;
    ParticleModelCollision model_collision;
    std::array<Buffer,max_particle_emitters> queues{};
    Buffer no_queue;
    VkDescriptorSetLayout bindings = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkPipelineLayout compute_layout = VK_NULL_HANDLE, draw_layout = VK_NULL_HANDLE;
    VkPipeline graphics = VK_NULL_HANDLE;
    std::unique_ptr<ParticleTrailRecords> trails;
    VkPipeline trail_graphics{};
    VkDescriptorSetLayout fog_layout;
    struct SortedSlot { double depth; std::uint32_t emitter, index; };
    std::vector<SortedSlot> sorted_slots;
    std::optional<std::uint32_t> captured_tick;
    struct Module {
        Device& d;
        VkShaderModule handle;
        Module(Device& d, const std::uint32_t* words, std::size_t bytes) : d(d), handle(d.shader(words, bytes)) {}
        ~Module() { d.DestroyShaderModule(d.device, handle, nullptr); }
    };

public:
    ParticlePass(Device& device, VkRenderPass pass, VkSampleCountFlagBits samples,
                 const RenderScene& scene, const RenderOptions& options,
                 VkDescriptorSetLayout fog_set_layout = VK_NULL_HANDLE) : d(device), fog_layout(fog_set_layout) {
        const auto& emitters=scene.particles;
        if (emitters.empty() || emitters.size() > max_particle_emitters) throw std::invalid_argument("invalid particle emitter count");
        if (options.temporal_aa || options.directional_shadows)
            throw std::invalid_argument("particles do not support temporal AA or directional shadows");
        const auto& limits = d.properties.limits;
        if (!(d.queue_flags & VK_QUEUE_COMPUTE_BIT) || limits.maxComputeWorkGroupInvocations < 64 ||
            limits.maxComputeWorkGroupSize[0] < 64 || limits.maxStorageBufferRange < stride * max_particles_per_emitter)
            throw std::runtime_error("Vulkan device lacks the graphics/compute capability required by particles");
        std::set<std::string_view> ids;
        for (const auto& p : emitters) {
            validate_particle_emitter(p);
            if (!ids.emplace(p.id).second) throw std::invalid_argument("duplicate particle emitter id");
            if (p.program.code->mode != ShaderMode::Particles || !p.program.code->find_stage(
                ShaderBackend::Vk,"compute",particle_compute_variant(*p.program.code)))
                throw std::invalid_argument("particle emitter requires an authorized particles compute program");
        }
        graph = particle_graph(emitters);
        try {
            const bool legacy_quads=std::any_of(emitters.begin(),emitters.end(),
                [](const auto& e){return e.draw_mesh<0 && e.draw_image<0;});
            setup(static_cast<std::uint32_t>(emitters.size()),legacy_quads);
            const auto trail_count=static_cast<std::uint32_t>(std::count_if(emitters.begin(),emitters.end(),
                [](const auto& e){return e.trail.has_value();}));
            if (trail_count) {
                const bool default_draw=std::any_of(emitters.begin(),emitters.end(),
                    [](const auto& e){return e.trail && e.trail->material<0;});
                trails=std::make_unique<ParticleTrailRecords>(d,trail_count,fog_layout,default_draw);
                if (default_draw) trail_graphics=make_graphics(pass,samples,true);
            }
            if (legacy_quads) graphics = make_graphics(pass,samples);
            instances.reserve(emitters.size());
            no_queue = d.buffer(emission_header,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,false);
            for (std::size_t i=0; i<emitters.size(); ++i) if (graph.incoming[i])
                queues[i] = d.buffer(emission_header + emission_stride*emitters[i].amount,
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT,false);
            model_collision.init(d,scene);
            for (std::size_t i=0; i<emitters.size(); ++i) {
                init(emitters[i],i);
                for (std::size_t j=0;j<scene.particle_collision_models.size();++j) {
                    const auto& m=scene.particle_collision_models[j];
                    if (std::any_of(emitters[i].model_colliders.begin(),emitters[i].model_colliders.end(),
                        [&](const auto& c){return c.instance==m.instance;})) instances.back().model_mask|=1u<<j;
                }
            }
        } catch (...) { destroy(); throw; }
    }
    ~ParticlePass() { destroy(); }
    ParticlePass(const ParticlePass&) = delete;
    ParticlePass& operator=(const ParticlePass&) = delete;

    void prepare_collision(const RenderScene& scene) {
        if (!scene.particle_collision_models.empty() &&
            std::any_of(instances.begin(),instances.end(),[&](const auto& s){return s.next<=scene.particle_tick;}))
            model_collision.prepare(scene);
    }

    void simulate(VkCommandBuffer cmd, const std::vector<ParticleEmitter>& emitters, std::uint32_t tick,
                  const std::vector<ShaderUniform>& globals,float shader_time) {
        if (tick == std::numeric_limits<std::uint32_t>::max())
            throw std::invalid_argument("particle tick exceeds renderer range");
        if (instances.size() != emitters.size()) throw std::logic_error("particle inventory changed during a render session");
        for (std::size_t i = 0; i < instances.size(); ++i) {
            auto& slot = instances[i];
            const auto& e = emitters[i];
            if (slot.code != e.program.code || slot.id != e.id || slot.amount != e.amount)
                throw std::logic_error("particle program or emitter inventory changed during a render session");
            if (e.source && !e.source_frame)
                throw std::invalid_argument("particle source needs a committed Player pose");
            const int target = graph.target[i];
            if ((target < 0 && !e.sub_emitter.empty()) ||
                (target >= 0 && e.sub_emitter != instances[target].id) || (graph.incoming[i] && e.emitting))
                throw std::logic_error("particle subEmitter graph changed during a render session");
            // A redraw at the same or an older tick never advances or resets state.
            if (slot.next > tick) continue;
            const auto values = pack_shader_values(e.program,&globals);
            if (!slot.values_ready || values != slot.uploaded) {
                std::memcpy(slot.values.mapped, values.data(), sizeof(values));
                slot.values.flush();
                slot.uploaded = values;
                slot.values_ready = true;
            }
        }
        if (graph.linked) {
            if (instances.front().next <= tick) simulate_linked(cmd,emitters,tick,shader_time);
            return;
        }
        for (std::size_t i=0; i<instances.size(); ++i) {
            auto& slot = instances[i];
            if (slot.next > tick) continue;
            d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,slot.compute);
            d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,compute_layout,0,1,&slot.set,0,nullptr);
            for (auto current=slot.next; current<=tick; ++current) {
                if (current != 0) {
                    sync(cmd,slot,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT,
                        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
                }
                dispatch(cmd,emitters[i],current,0,0,slot.model_mask,particle_time(shader_time,tick-current));
                if (trails && trails->enabled(i)) {
                    trails->record(cmd,i,current,slot.state);
                    if (current < tick) {
                        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,slot.compute);
                        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,compute_layout,0,1,&slot.set,0,nullptr);
                    }
                }
            }
            sync(cmd,slot,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
            if (trails) trails->ready_to_draw(cmd,i);
            slot.recorded_next = tick+1;
        }
    }

    // Only the renderer knows whether this command buffer reached its fence.
    // Keep the host cursor aligned with the persistent device storage on abort.
    void commit() noexcept {
        for (auto& slot : instances) if (slot.recorded_next) {
            slot.next = slot.recorded_next;
            slot.recorded_next = 0;
        }
    }
    void cancel() noexcept {
        for (auto& slot : instances) slot.recorded_next = 0;
    }

    bool needs_centers(std::uint32_t tick) const { return captured_tick!=tick; }
    // Only mixed mesh/particle draws need host sort keys. Copy the center and active lane,
    // not the complete simulation pool. Reuse both the regions and data on redraw.
    void record_centers(VkCommandBuffer cmd) {
        for (auto& slot:instances) {
            if (!slot.center_readback.size) {
                slot.center_readback=d.buffer(32u*slot.amount,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
                slot.center_regions.resize(slot.amount);
                for (std::uint32_t i=0;i<slot.amount;++i) slot.center_regions[i]={stride*i+48,32u*i,32};
            }
            sync(cmd,slot,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
            d.CmdCopyBuffer(cmd,slot.state.buffer,slot.center_readback.buffer,slot.amount,slot.center_regions.data());
        }
        const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        d.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&ready,0,nullptr,0,nullptr);
    }
    void centers_submitted(std::uint32_t tick) {
        for (auto& slot:instances) slot.center_readback.invalidate();
        captured_tick=tick;
    }
private:
    static View project_view(const CameraView& camera) {
        const auto p = camera.projection_rows();
        // Vulkan framebuffer Y is down; map CameraView's reversed Z [-w,w] onto [0,w].
        const std::array<double,3> x{p[4]/p[7],p[5]/p[7],p[6]/p[7]},y{-p[8]/p[11],-p[9]/p[11],-p[10]/p[11]},
            z{p[12]*(p[16]+p[15])*.5,p[13]*(p[16]+p[15])*.5,p[14]*(p[16]+p[15])*.5},
            w{p[12]*p[15],p[13]*p[15],p[14]*p[15]};
        const auto translate = [&p](auto row) { return -(row[0]*p[0]+row[1]*p[1]+row[2]*p[2]); };
        const std::array<double,16> matrix{{x[0],y[0],z[0],w[0],x[1],y[1],z[1],w[1],x[2],y[2],z[2],w[2],
            translate(x),translate(y),translate(z)+(p[17]+1-p[15])*.5,translate(w)+1-p[15]}};
        View args{};
        std::transform(matrix.begin(),matrix.end(),args.matrix.begin(),[](double v) {
            if (!(std::abs(v)<=std::numeric_limits<float>::max())) throw std::invalid_argument("particle camera exceeds Vulkan projection range");
            return static_cast<float>(v);
        });
        return args;
    }
public:
    VkDescriptorSetLayout state_layout() const noexcept { return bindings; }
    VkDescriptorSetLayout history_layout() const noexcept { return trails ? trails->history_layout() : VK_NULL_HANDLE; }
    template<class ExplicitDraw> void draw_models_opaque(ExplicitDraw&& draw_explicit) {
        for (std::size_t i=0; i<instances.size(); ++i) {
            const auto& slot=instances[i];
            if (slot.model_draw && (slot.next || slot.recorded_next)) draw_explicit(i,slot.set,0,slot.amount);
        }
    }
    template<class ExplicitDraw,class TrailDraw>
    void draw(VkCommandBuffer cmd,const CameraView& camera,VkDescriptorSet medium,ExplicitDraw&& draw_explicit,TrailDraw&& trail_draw) {
        for (std::size_t i=0;i<instances.size();++i) {
            const auto& slot=instances[i];
            if (slot.next || slot.recorded_next)
                draw_slot(cmd,camera,medium,i,0,slot.amount,draw_explicit,trail_draw);
        }
    }
    template<class MeshItems,class DrawMeshes,class ExplicitDraw,class TrailDraw>
    void draw_mixed(VkCommandBuffer cmd,const CameraView& camera,VkDescriptorSet medium,
                    const MeshItems& meshes,DrawMeshes&& draw_meshes,ExplicitDraw&& draw_explicit,TrailDraw&& trail_draw) {
        sorted_slots.clear();
        for (std::uint32_t e=0;e<instances.size();++e) {
            const auto& slot=instances[e];
            const auto* rows=static_cast<const float*>(slot.center_readback.mapped);
            for (std::uint32_t i=0;i<slot.amount;++i) {
                const auto* p=rows+8*i;
                if (p[7]!=1.f || !std::isfinite(p[3]) || p[3]==0.f) continue;
                const auto depth=camera.view_depth({p[0]/p[3],p[1]/p[3],p[2]/p[3]});
                if (std::isfinite(depth)) sorted_slots.push_back({depth,e,i});
            }
        }
        std::sort(sorted_slots.begin(),sorted_slots.end(),[](auto a,auto b){
            if (a.depth!=b.depth) return a.depth>b.depth;
            return a.emitter!=b.emitter ? a.emitter<b.emitter : a.index<b.index;
        });
        std::size_t m=0;
        for (std::size_t p=0;p<sorted_slots.size();) {
            const auto first=m;
            const auto& start=sorted_slots[p];
            while (m<meshes.size() && meshes[m].depth>=start.depth) ++m;
            if (first!=m) draw_meshes(first,m);
            std::size_t end=p+1;
            while (end<sorted_slots.size() && sorted_slots[end].emitter==start.emitter &&
                   sorted_slots[end].index==start.index+(end-p) &&
                   (m==meshes.size() || sorted_slots[end].depth>meshes[m].depth)) ++end;
            draw_slot(cmd,camera,medium,start.emitter,start.index,static_cast<std::uint32_t>(end-p),draw_explicit,trail_draw);
            p=end;
        }
        if (m<meshes.size()) draw_meshes(m,meshes.size());
    }

private:
    template<class ExplicitDraw,class TrailDraw>
    void draw_slot(VkCommandBuffer cmd,const CameraView& camera,VkDescriptorSet medium,std::size_t index,
                   std::uint32_t first,std::uint32_t count,ExplicitDraw& draw_explicit,TrailDraw& trail_draw) {
        const auto& slot=instances[index];
        if (trails && trails->enabled(index)) {
            const auto newest=std::max(slot.next,slot.recorded_next)-1;
            const auto& trail=trails->config(index);
            if (trail.material>=0) {
                if (newest) trail_draw(trail,trails->history_set(index),newest,first,count);
            } else {
                const auto p=camera.projection_rows();
                trails->draw(cmd,index,trail_graphics,medium,{project_view(camera).matrix,{},
                    {float(p[12]),float(p[13]),float(p[14]),0}},newest,first,count);
            }
        }
        if (slot.explicit_draw) {
            draw_explicit(index,slot.set,first,count);
            return;
        }
        auto args=project_view(camera);
        args.size[0]=slot.size;
        d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,graphics);
        const VkDescriptorSet sets[]{slot.set,medium};
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,draw_layout,0,medium?2:1,sets,0,nullptr);
        d.CmdPushConstants(cmd,draw_layout,VK_SHADER_STAGE_VERTEX_BIT,0,sizeof(args),&args);
        d.CmdDraw(cmd,6,count,0,first);
    }

    static float particle_time(float sampled,std::uint32_t steps_back) {
        if (!steps_back) return sampled;
        auto value=std::fmod(double(sampled)-double(steps_back)/particle_hz,3600.0);
        return static_cast<float>(value < 0 ? value + 3600.0 : value);
    }

    void dispatch(VkCommandBuffer cmd, const ParticleEmitter& e, std::uint32_t tick,
                  std::uint32_t capacity, std::uint32_t incoming, std::uint32_t model_mask, float time) {
        const auto* frame = e.source_frame ? &*e.source_frame : nullptr;
        const bool emitting = e.emitting && (!frame || frame->active);
        const auto origin = frame ? frame->origin : e.position;
        const std::uint32_t flags = static_cast<unsigned>(emitting) | (static_cast<unsigned>(e.one_shot)<<1) |
                                    (static_cast<unsigned>(tick == 0)<<2) | (static_cast<unsigned>(frame!=nullptr)<<3);
        Step args{{tick,e.lifetime_ticks,e.amount,flags},{origin.x,origin.y,origin.z,time},
                  {e.seed,capacity,incoming,model_mask}};
        if (frame) {
            for (unsigned i=0;i<3;++i) std::copy_n(frame->axes[i].begin(),3,args.joint_axes[i].begin());
            args.joint_axes[0][3]=frame->velocity.x;
            args.joint_axes[1][3]=frame->velocity.y;
            args.joint_axes[2][3]=frame->velocity.z;
        }
        d.CmdPushConstants(cmd,compute_layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(args),&args);
        d.CmdDispatch(cmd,(e.amount+63)/64,1,1);
    }

    void simulate_linked(VkCommandBuffer cmd, const std::vector<ParticleEmitter>& emitters, std::uint32_t tick,float shader_time) {
        constexpr auto compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto vertex = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
        constexpr auto shader_read_write = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        const auto memory = [&](VkPipelineStageFlags src, VkPipelineStageFlags dst, VkAccessFlags from, VkAccessFlags to) {
            const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,from,to};
            d.CmdPipelineBarrier(cmd,src,dst,0,1,&barrier,0,nullptr,0,nullptr);
        };
        for (auto current=instances.front().next; current<=tick; ++current) {
            const auto time=particle_time(shader_time,tick-current);
            if (current != 0) memory(compute|vertex,compute|transfer,shader_read_write,shader_read_write|VK_ACCESS_TRANSFER_WRITE_BIT);
            // Reset only counters. All producers write bounded records this tick.
            for (std::size_t i=0; i<instances.size(); ++i) if (graph.incoming[i])
                d.CmdFillBuffer(cmd,queues[i].buffer,0,sizeof(std::int32_t),0);
            memory(transfer,compute,VK_ACCESS_TRANSFER_WRITE_BIT,shader_read_write);
            for (std::size_t rank=0; rank<instances.size(); ++rank) {
                const auto i = graph.order[rank];
                auto& slot = instances[i];
                const auto target = graph.target[i];
                d.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,slot.compute);
                d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,compute_layout,0,1,&slot.set,0,nullptr);
                dispatch(cmd,emitters[i],current,target < 0 ? 0 : instances[target].amount,graph.incoming[i] != 0,slot.model_mask,time);
                if (trails) trails->record(cmd,i,current,slot.state);
                // Serialize all producers targeting a queue before consumers read records.
                if (target >= 0) memory(compute,compute,VK_ACCESS_SHADER_WRITE_BIT,shader_read_write);
            }
        }
        memory(compute,vertex,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
        if (trails) for (std::size_t i=0;i<instances.size();++i) trails->ready_to_draw(cmd,i);
        for (auto& slot : instances) slot.recorded_next = tick+1;
    }

    void sync(VkCommandBuffer cmd, const Instance& i, VkPipelineStageFlags src, VkPipelineStageFlags dst,
              VkAccessFlags from, VkAccessFlags to) {
        const VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,from,to,
            VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,i.state.buffer,0,i.state.size};
        d.CmdPipelineBarrier(cmd,src,dst,0,0,nullptr,1,&barrier,0,nullptr);
    }
    void setup(std::uint32_t count,bool legacy_quads) {
        const VkDescriptorSetLayoutBinding fields[]{
            {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT|VK_SHADER_STAGE_VERTEX_BIT,nullptr},
            {1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
            {2,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
            {3,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
            {4,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
            {5,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
        const VkDescriptorSetLayoutCreateInfo descriptor{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,6,fields};
        check(d.CreateDescriptorSetLayout(d.device,&descriptor,nullptr,&bindings),"create particle descriptor layout");
        const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4*count},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,2*count}};
        const VkDescriptorPoolCreateInfo desc_pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,count,2,sizes};
        check(d.CreateDescriptorPool(d.device,&desc_pool,nullptr,&pool),"create particle descriptor pool");
        const auto layout = [&](VkPipelineLayout& result,VkShaderStageFlags stage,std::uint32_t bytes) {
            const VkPushConstantRange push{stage,0,bytes};
            const VkDescriptorSetLayout sets[]{bindings,fog_layout};
            const VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,
                stage==VK_SHADER_STAGE_VERTEX_BIT && fog_layout ? 2u : 1u,sets,1,&push};
            check(d.CreatePipelineLayout(d.device,&info,nullptr,&result),"create particle pipeline layout");
        };
        layout(compute_layout,VK_SHADER_STAGE_COMPUTE_BIT,sizeof(Step));
        if (legacy_quads) layout(draw_layout,VK_SHADER_STAGE_VERTEX_BIT,sizeof(View));
    }
    static FieldInput field_input(const ParticleFieldBounds& bounds) {
        const auto [x,y,z,w] = bounds.rotation;
        const float s = 2.f / (x*x + y*y + z*z + w*w);
        return {
            {bounds.position.x,bounds.position.y,bounds.position.z,bounds.shape == ParticleFieldBounds::Shape::Box ? 1.f : 0.f},
            {1.f-s*(y*y+z*z), s*(x*y+w*z), s*(x*z-w*y),0.f},
            {s*(x*y-w*z), 1.f-s*(x*x+z*z), s*(y*z+w*x),0.f},
            {s*(x*z+w*y), s*(y*z-w*x), 1.f-s*(x*x+y*y),0.f},
            {bounds.half_extents.x,bounds.half_extents.y,bounds.half_extents.z,0.f}
        };
    }
    static void upload_fields(Buffer& buffer, const ParticleEmitter& emitter) {
        Fields block{};
        block.settings = {static_cast<float>(emitter.colliders.size()),
            emitter.collision_radius.value_or(default_particle_collision_radius),static_cast<float>(emitter.attractors.size()),0.f};
        for (std::size_t index=0; index<emitter.colliders.size(); ++index)
            block.colliders[index] = field_input(emitter.colliders[index]);
        for (std::size_t index=0; index<emitter.attractors.size(); ++index) {
            const auto& a = emitter.attractors[index];
            auto& field = block.attractors[index];
            field = field_input(a.bounds);
            field.axis_x[3] = a.strength;
            field.axis_y[3] = a.attenuation;
            field.axis_z[3] = a.directionality;
        }
        const auto params=emitter.params.value_or(ParticleEmitterParams{});
        const auto rotation=field_input(ParticleFieldBounds{ParticleFieldBounds::Shape::Box,{},params.rotation,{}});
        block.emitter_axes={rotation.axis_x,rotation.axis_y,rotation.axis_z};
        for (unsigned i=0;i<3;++i) for (unsigned j=0;j<3;++j)
            block.emitter_axes[i][j]*=params.scale[i];
        block.emitter_ratio={params.amount_ratio,params.interpolate_to_end,0,0};
        std::memcpy(buffer.mapped,&block,sizeof(block));
        buffer.flush();
    }
    void init(const ParticleEmitter& emitter, std::size_t index) {
        auto& i = instances.emplace_back();
        i.id = emitter.id;
        i.code = emitter.program.code;
        i.amount = emitter.amount;
        i.size = emitter.size;
        i.state = d.buffer(stride*i.amount,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT,false);
        i.explicit_draw=emitter.draw_image>=0 || emitter.draw_mesh>=0;
        i.model_draw=emitter.draw_mesh>=0;
        if (emitter.trail) trails->add(index,i.amount,*emitter.trail,i.state);
        i.values = d.buffer(sizeof(ShaderValues),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        i.fields = d.buffer(sizeof(Fields),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        upload_fields(i.fields,emitter);
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&bindings};
        check(d.AllocateDescriptorSets(d.device,&ai,&i.set),"allocate particle descriptor set");
        const VkDescriptorBufferInfo state{i.state.buffer,0,i.state.size},values{i.values.buffer,0,i.values.size};
        const VkDescriptorBufferInfo fields{i.fields.buffer,0,i.fields.size};
        const auto& source = graph.incoming[index] ? queues[index] : no_queue;
        const int target_index = graph.target[index];
        const auto& target = target_index < 0 ? no_queue : queues[target_index];
        const VkDescriptorBufferInfo incoming{source.buffer,0,source.size},outgoing{target.buffer,0,target.size};
        const auto mesh=model_collision.descriptor();
        const VkWriteDescriptorSet writes[]{
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,i.set,0,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&state,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,i.set,1,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&values,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,i.set,2,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&fields,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,i.set,3,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&incoming,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,i.set,4,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&outgoing,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,i.set,5,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&mesh,nullptr}};
        d.UpdateDescriptorSets(d.device,6,writes,0,nullptr);
        const auto& spirv = i.code->find_stage(ShaderBackend::Vk,"compute",particle_compute_variant(*i.code))->spirv;
        if (spirv.empty()) throw std::invalid_argument("particle compute program has no SPIR-V");
        const Module shader(d,spirv.data(),spirv.size()*sizeof(std::uint32_t));
        const VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,
            VK_SHADER_STAGE_COMPUTE_BIT,shader.handle,"main",nullptr};
        const VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,nullptr,0,stage,compute_layout,VK_NULL_HANDLE,-1};
        check(d.CreateComputePipelines(d.device,VK_NULL_HANDLE,1,&info,nullptr,&i.compute),"create authorized particle compute pipeline");
    }
    VkPipeline make_graphics(VkRenderPass pass,VkSampleCountFlagBits samples,bool trail=false) {
        using namespace vulkan_scene::spirv;
        const Module vert(d,trail?particle_trail_vert:particle_instance_vert,
            trail?sizeof(particle_trail_vert):sizeof(particle_instance_vert));
        const Module frag(d,fog_layout?particle_instance_fog_frag:particle_instance_frag,
            fog_layout?sizeof(particle_instance_fog_frag):sizeof(particle_instance_frag));
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vert.handle,"main",nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,frag.handle,"main",nullptr}};
        const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,nullptr,0,
            VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,VK_FALSE};
        const VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = samples;
        VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.depthTestEnable = VK_TRUE; depth.depthWriteEnable = VK_FALSE; depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        const VkPipelineColorBlendAttachmentState blend{VK_TRUE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,
            VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,0xf};
        const VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,nullptr,0,VK_FALSE,
            VK_LOGIC_OP_COPY,1,&blend,{}};
        const VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,states};
        const VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,&vi,&ia,nullptr,
            &viewport,&rs,&ms,&depth,&cb,&dynamic,trail?trails->draw_layout():draw_layout,pass,0,VK_NULL_HANDLE,-1};
        VkPipeline result{};
        const auto status = d.CreateGraphicsPipelines(d.device,VK_NULL_HANDLE,1,&info,nullptr,&result);
        if (status != VK_SUCCESS && result) d.DestroyPipeline(d.device,result,nullptr);
        check(status,"create particle instance draw pipeline");
        return result;
    }
    void destroy() noexcept {
        if (graphics) d.DestroyPipeline(d.device,graphics,nullptr);
        if (trail_graphics) d.DestroyPipeline(d.device,trail_graphics,nullptr);
        trails.reset();
        for (const auto& i : instances) if (i.compute) d.DestroyPipeline(d.device,i.compute,nullptr);
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (draw_layout) d.DestroyPipelineLayout(d.device,draw_layout,nullptr);
        if (compute_layout) d.DestroyPipelineLayout(d.device,compute_layout,nullptr);
        if (bindings) d.DestroyDescriptorSetLayout(d.device,bindings,nullptr);
    }
};
} // namespace domiro::vk
