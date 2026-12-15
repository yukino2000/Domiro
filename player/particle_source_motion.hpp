// SPDX-License-Identifier: MIT
#pragma once
#include "playback.hpp"
#include "model_motion.hpp"

namespace domiro::player {
// Owned by the scene clock, not by any viewport or renderer. Capturing the
// same committed frame more than once never consumes another motion delta.
class ParticleSourceMotion {
    using Time = std::chrono::steady_clock::time_point;
    struct Binding {
        PlaybackScene::JointAddress joint;
        animation::Mat4 local;
    };
    std::array<std::optional<Binding>,max_particle_emitters> bindings;
    std::optional<Time> previous_;
    std::array<animation::Vec3,max_particle_emitters> origins_{};
    static float finite(double n) {
        check(std::isfinite(n) && std::abs(n) <= std::numeric_limits<float>::max(),
              "particle source exceeds render range");
        return static_cast<float>(n);
    }
public:
    bool enabled() const noexcept { return previous_.has_value(); }
    void sample(RenderScene& draw,const PlaybackScene& playback, Time now,const ModelMotion* motion=nullptr,
                bool rebase=false) {
        if (!rebase && previous_ && now <= *previous_) return;
        std::array<std::optional<ParticleSourceFrame>,max_particle_emitters> frames;
        auto origins = origins_;
        bool any = false;
        const double elapsed = !rebase && previous_ ? std::chrono::duration<double>(now-*previous_).count() : 0.0;
        for (std::size_t i=0;i<draw.particles.size();++i) {
            const auto& emitter=draw.particles[i];
            if (!emitter.source) continue;
            any = true;
            const auto& src=*emitter.source;
            auto& binding=bindings[i];
            if (!binding) {
                const auto local=emitter.params.value_or(ParticleEmitterParams{});
                const auto& p=emitter.position;
                const auto [x,y,z,w]=local.rotation;
                const auto [sx,sy,sz]=local.scale;
                binding=Binding{playback.resolveJointAddress(src.instance,src.mesh,src.joint),
                    animation::Mat4::fromTRS({{p.x,p.y,p.z},{x,y,z,w},{sx,sy,sz}})};
            }
            auto frame = emitter.source_frame.value_or(ParticleSourceFrame{});
            const bool active = playback.mounted(src.instance);
            frame.velocity = {};
            if (active || !emitter.source_frame) {
                auto joint=playback.jointWorldTransform(binding->joint);
                if (motion) {
                    const auto delta=motion->addMotion({},src.instance);
                    joint.elements[3]+=delta.x;
                    joint.elements[7]+=delta.y;
                    joint.elements[11]+=delta.z;
                }
                const auto affine=joint*binding->local;
                const auto& m=affine.elements;
                const animation::Vec3 current{m[3],m[7],m[11]};
                for(unsigned c=0;c<3;++c) frame.axes[c]={finite(m[c]),finite(m[4+c]),finite(m[8+c])};
                frame.origin={finite(current.x),finite(current.y),finite(current.z)};
                if (elapsed > 0 && active && emitter.source_frame && emitter.source_frame->active) {
                    const auto& last=origins_[i];
                    frame.velocity={finite((current.x-last.x)/elapsed),finite((current.y-last.y)/elapsed),
                                    finite((current.z-last.z)/elapsed)};
                }
                origins[i]=current;
            }
            frame.active=active;
            frames[i]=frame;
        }
        if (!any) return;
        for (std::size_t i=0;i<draw.particles.size();++i) if (frames[i]) draw.particles[i].source_frame=frames[i];
        origins_=origins;
        previous_=now;
    }
};
}
