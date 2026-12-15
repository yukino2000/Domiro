// SPDX-License-Identifier: MIT
#pragma once

#include "native_motion.hpp"
#include "scene_behavior.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
#include <stdexcept>

namespace domiro {

// Borrow both runtimes on their owner thread. Construct before either runs a tick.
// The owner mirrors lifecycle transitions in both runtimes between advances.
class MixedStep final {
public:
    MixedStep(NativeMotion& native, SceneBehavior& js, std::function<void(bool)> finishProperties = {})
        : native_(native), js_(js), finishProperties_(std::move(finishProperties)) {
        if (native_.stepSeconds() != stepSeconds() || js_.stepSeconds() != stepSeconds() || native_.ticks() || js_.ticks())
            throw std::invalid_argument("mixed step requires two unstepped 1/60 second runtimes");
        if (!js_.supportsMixedStep()) throw std::runtime_error("installed JS component does not support mixed steps");
        const auto& positions = js_.positions();
        const auto index = [&](std::string_view id) {
            const auto it = std::find_if(positions.begin(), positions.end(), [id](const auto& row) { return row.id == id; });
            if (it == positions.end()) throw std::invalid_argument("mixed position model is missing from JS inventory");
            return static_cast<std::size_t>(it - positions.begin());
        };
        const auto& exports = native_.exportsToJs();
        const auto& imports = native_.importsFromJs();
        toJs_.reserve(exports.size());
        fromJs_.reserve(imports.size());
        for (const auto& row : exports) toJs_.push_back({row.index, index(row.id), {}});
        for (const auto& id : imports) fromJs_.push_back({fromJs_.size(), index(id), {}});
    }
    MixedStep(const MixedStep&) = delete;
    MixedStep& operator=(const MixedStep&) = delete;

    // JS effects remain queued for the owner to drain after a successful call.
    // On failure discard the batch's effects, latch closed, and throw. The owner
    // must retain its previously published positions rather than expose a failed batch.
    bool advance(double elapsedSeconds) {
        if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0) throw std::invalid_argument("invalid mixed elapsed time");
        if (failed_) throw std::logic_error("mixed fixed step is stopped after failure");
        constexpr auto dt = NativeMotion::mixedStepSeconds;
        constexpr unsigned limit = 8;
        pending_ = (std::min)(pending_ + elapsedSeconds, dt * limit);
        const auto due = (std::min)(limit, static_cast<unsigned>(pending_ / dt));
        bool changed = false;
        try {
            if (native_.ticks() != ticks_ || js_.ticks() != ticks_)
                throw std::logic_error("mixed runtime advanced outside its coordinator");
            for (unsigned i = 0; i < due && js_.canStep() && native_.canStep(); ++i) {
                // Copy both sets before seeding either runtime or invoking callbacks.
                for (auto& link : toJs_) link.sample = native_.sampleWriter(link.nativeIndex);
                for (auto& link : fromJs_) link.sample = js_.samplePosition(link.jsIndex);
                for (const auto& link : toJs_) {
                    if (!js_.seedExternalPosition(link.jsIndex, link.sample)) throw std::runtime_error("JS mixed position seed rejected");
                }
                for (const auto& link : fromJs_) {
                    if (!native_.seedExternalPosition(link.nativeIndex, link.sample)) throw std::runtime_error("native mixed position seed rejected");
                }
                changed |= js_.fixedStep();
                changed |= native_.mixedFixedStep();
                if(finishProperties_)finishProperties_(true);
                ++ticks_;
                pending_ = (std::max)(0.0, pending_ - dt);
            }
        } catch (...) {
            failed_ = true;
            if(finishProperties_)finishProperties_(false);
            js_.discardEffects();
            native_.discardEffects();
            throw;
        }
        return changed;
    }
    static constexpr double stepSeconds() noexcept { return NativeMotion::mixedStepSeconds; }
    std::uint64_t ticks() const noexcept { return ticks_; }

private:
    struct Link {
        std::size_t nativeIndex, jsIndex;
        std::optional<DomiroJsPosition> sample;
    };
    NativeMotion& native_;
    SceneBehavior& js_;
    std::function<void(bool)> finishProperties_;
    std::vector<Link> toJs_, fromJs_;
    std::uint64_t ticks_ = 0;
    double pending_ = 0;
    bool failed_ = false;
};

} // namespace domiro
