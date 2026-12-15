// SPDX-License-Identifier: MIT
#pragma once
#include "../runtime/scene.hpp"
#include "property_clip.hpp"

namespace domiro::player {

// Fixed host order used by the playback owner and the detached render worker.
// The canvas owner freezes its orthogonal scene/panel draw lists separately.
template<class Scene,class Visit>
void visitSceneShaderHosts(Scene& scene, Visit&& visit) {
    using Host=animation::PropertyShaderHost;
    if(scene.sky)visit(Host::Sky,"environment",*scene.sky);
    if(scene.fog)for(auto& volume:scene.fog->volumes)visit(Host::FogVolume,volume.id,volume.shader);
    for(auto& emitter:scene.particles)visit(Host::ParticleEmitter,emitter.id,emitter.program);
    for(auto& pass:scene.texture_blits)visit(Host::TextureBlit,pass.id,pass.shader);
}

struct ShaderHostFrame {
    std::vector<ShaderSlot> values; // Invariant schema and order from the authenticated scene.
    std::vector<ParticleSourceFrame> particleSources;
    std::uint32_t particleTick=0;
    float shaderTime=0;

    explicit ShaderHostFrame(const RenderScene& scene):particleTick(scene.particle_tick),shaderTime(scene.shader_time) {
        auto copy=[&](const ShaderUniform& u){values.insert(values.end(),u.value.slots.begin(),u.value.slots.begin()+u.columns);};
        for(const auto& u:scene.shader_globals)copy(u);
        visitSceneShaderHosts(scene,[&](auto,const auto&,const ShaderProgram& shader){
            for(const auto& u:shader.uniforms)if(u.scope!=ShaderUniformScope::Global)copy(u);
        });
        for(const auto& emitter:scene.particles)if(emitter.source)particleSources.push_back(emitter.source_frame.value());
    }
    void apply(RenderScene& scene)const {
        std::size_t offset=0;
        auto applyValues=[&](ShaderUniform& u){for(unsigned col=0;col<u.columns;++col)u.value.slots[col]=values.at(offset++);};
        for(auto& u:scene.shader_globals)applyValues(u);
        visitSceneShaderHosts(scene,[&](auto,const auto&,ShaderProgram& shader){
            for(auto& u:shader.uniforms)if(u.scope!=ShaderUniformScope::Global)applyValues(u);
        });
        if(offset!=values.size())
            throw std::logic_error("shader host render snapshot schema changed");
        unsigned source=0;
        for(auto& emitter:scene.particles)if(emitter.source)emitter.source_frame=particleSources.at(source++);
        if(source!=particleSources.size())
            throw std::logic_error("particle source render snapshot schema changed");
        scene.particle_tick=particleTick;
        scene.shader_time=shaderTime;
    }
};
} // namespace domiro::player
