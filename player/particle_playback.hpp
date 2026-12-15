// SPDX-License-Identifier: MIT
#pragma once

#include "scene.hpp"
#include <chrono>
#include <optional>
#include <utility>

namespace domiro::player {
// Uses the scene thread's steady sample time (not GPU submission count). A
// render session advances each absolute tick at most once across view redraws.
class ParticlePlayback {
    using Time = std::chrono::steady_clock::time_point;
    std::optional<Time> last_;
    // Keep the fractional 60 Hz phase using integer arithmetic.
    std::uint64_t fraction_ = 0;
public:
    bool active(const RenderScene& scene) const noexcept {
        const auto elapsed = scene.particle_tick;
        for (const auto& p : scene.particles) {
            if (!p.emitting || !p.amount) continue;
            if (!p.one_shot) return true;
            auto expiry = p.lifetime_ticks + (p.amount-1)*p.lifetime_ticks/p.amount;
            if (elapsed < expiry) return true;
            // The final active tick can spawn a child, and the GPU can activate it
            // in that same tick. Retain a bounded worst-case lifetime without a readback.
            const ParticleEmitter* producer = &p;
            for (std::size_t depth=1; depth<scene.particles.size() && !producer->sub_emitter.empty(); ++depth) {
                const auto child=std::find_if(scene.particles.begin(),scene.particles.end(),
                    [&](const auto& emitter) { return emitter.id == producer->sub_emitter; });
                if (child == scene.particles.end() || !child->lifetime_ticks) break;
                expiry += child->lifetime_ticks - 1;
                if (elapsed < expiry) return true;
                producer = &*child;
            }
        }
        return false;
    }
    bool update(RenderScene& scene, Time now) {
        const auto previous = std::exchange(last_,now);
        if (!previous || !active(scene)) return false;
        // Do not iterate suspended wall time after workstation sleep. As with
        // other fixed-step scene components, each observation has a finite budget.
        using namespace std::chrono;
        const auto elapsed = std::clamp(duration_cast<nanoseconds>(now-*previous).count(),
                                        nanoseconds::rep(0),nanoseconds::rep(250000000));
        fraction_ += static_cast<std::uint64_t>(elapsed) * particle_hz;
        const auto step = static_cast<std::uint32_t>(fraction_ / 1000000000);
        fraction_ %= 1000000000;
        if (!step) return false;
        if (scene.particle_tick >= std::numeric_limits<std::uint32_t>::max() - step)
            throw std::runtime_error("particle scene timeline exhausted");
        scene.particle_tick += step;
        return true;
    }
    void anchor(Time now) noexcept { last_ = now; }
};
} // namespace domiro::player
