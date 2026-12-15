// SPDX-License-Identifier: MIT
#pragma once

#include "behavior_position.hpp"
#include "../runtime-host/vendor/json.hpp"
#include "domiro_frame_behavior.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace domiro {
struct NativeActionEffect {
    std::string model, action;
    nlohmann::json args;
private:
    friend class NativeMotion;
    std::uint64_t scene_ = 0, attachment_ = 0;
};

struct NativePublication {
    std::string model, type;
    nlohmann::json data;
private:
    friend class NativeMotion;
    std::uint64_t scene_ = 0, attachment_ = 0;
};

// Same owner-thread contract as SceneBehavior. The optional JS document is the
// validated exact source returned by package_verification::read, not a script to run here.
class NativeMotion final {
public:
    NativeMotion(const std::filesystem::path& manifestPath, std::string_view exactManifestBytes,
                 std::optional<std::string_view> verifiedJs = {});
    ~NativeMotion();
    NativeMotion(const NativeMotion&) = delete;
    NativeMotion& operator=(const NativeMotion&) = delete;

    static void validate(const std::filesystem::path& manifestPath, std::string_view exactManifestBytes,
                         std::optional<std::string_view> verifiedJs = {});
    bool advance(double elapsedSeconds);
    // Drain after a successful owner-thread advance, even when positions did not change.
    std::vector<NativeActionEffect> takeEffects();
    bool isCurrent(const NativeActionEffect&) const noexcept;
    bool allowsAction(std::string_view model, std::string_view action) const noexcept;
    bool canStep() const noexcept;
    void discardEffects() noexcept;
    // Install or clear between steps on the owner thread. The bridge must not
    // reenter this session. Program is the native binding's model ID. Ordinals
    // are zero-based among its native grants in signed manifest order.
    struct PropertyApi {
        std::function<bool(std::string_view program, std::uint32_t grantOrdinal, DomiroFramePropertyValue&)> read;
        std::function<bool(std::string_view program, std::uint32_t grantOrdinal, const DomiroFramePropertyValue&)> validate;
        // Apply a prevalidated write without throwing, only on a successful tick.
        std::function<void(std::string_view program, std::uint32_t grantOrdinal, const DomiroFramePropertyValue&)> commit;
    };
    void setPropertyApi(PropertyApi api);

    struct QueryApi {
        std::function<bool(std::string_view program, std::string_view viewport, std::string_view instance,
                           std::string_view mesh, std::string_view joint, DomiroFrameVec3 offset,
                           DomiroFrameProjection& out)> project;
        std::function<bool(std::string_view program, std::uint64_t mount, std::uint32_t op,
                           std::string_view panel, std::string_view node, std::string_view query,
                           std::uint32_t prior, bool reverse, std::uint32_t& result)> uiText;
    };
    void setQueryApi(QueryApi api);
    struct Occurrence {
    private:
        friend class NativeMotion;
        std::uint64_t scene_ = 0, attachment_ = 0;
    };
    Occurrence occurrence(std::string_view program) const noexcept;
    bool isCurrent(const Occurrence&) const noexcept;
    // Owner thread only. A stale occurrence, unsigned route, invalid payload,
    // or full per-mount FIFO is rejected without changing the queue.
    bool enqueue(const Occurrence&, std::string_view type, const nlohmann::json& data);
    // Runs immediately before each admitted native tick, including mixed ticks.
    void setInputPump(std::function<void(NativeMotion&)> pump);
    // Validation is side-effect free. Drain after the step, even if positions did not change.
    void setPublishValidator(std::function<bool(std::string_view program, std::string_view type,
                                                 const nlohmann::json&)> validator);
    std::vector<NativePublication> takePublications();
    bool isCurrent(const NativePublication&) const noexcept;
    // Only declared lifecycle models may transition. Preflight checks live
    // outgoing references, but does not run the module's create callback.
    bool deactivateModel(std::string_view id);
    bool canReactivateModel(std::string_view id) const;
    bool reactivateModel(std::string_view id);
    // Absolute authored origin plus owner displacement; not a position writer.
    bool observeGrabPosition(std::string_view id, DomiroJsPosition absolute);
    // Native writers in stable order; inactive rows retain their last sample
    // until reactivation resets them to the authored position.
    const std::vector<BehaviorPosition>& positions() const noexcept;
    std::uint64_t ticks() const noexcept;
    double stepSeconds() const noexcept;
    bool active() const noexcept;

    // Stable authenticated crossing inventories; indices never change on remount.
    struct Transfer {
        std::string id;
        std::size_t index;
    };
    const std::vector<Transfer>& exportsToJs() const noexcept;
    const std::vector<std::string>& importsFromJs() const noexcept;
    std::optional<DomiroJsPosition> sampleWriter(std::size_t index) const noexcept;
    bool seedExternalPosition(std::size_t index, std::optional<DomiroJsPosition> sample);
    bool mixedFixedStep();
    static constexpr double mixedStepSeconds = 1.0 / 60.0;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace domiro
