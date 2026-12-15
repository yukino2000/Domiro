#pragma once
#include "behavior_component.h"
#include "../package-verification/package_verification.hpp"
#include <cstdio>

namespace domiro::behavior {
// Link no VM. The caller supplies the verified package component explicitly.
class OptionalRuntime final {
public:
    OptionalRuntime() = default;
    OptionalRuntime(const OptionalRuntime&) = delete;
    OptionalRuntime& operator=(const OptionalRuntime&) = delete;
    ~OptionalRuntime() { reset(); }

    bool start(const DomiroBehaviorRelease& release, DomiroJsError* error = nullptr,
               const package_verification::BehaviorComponent* component = nullptr) noexcept {
        return start(release, nullptr, 0, error, component);
    }
    bool supportsEvents() const noexcept {
        return api_ && api_->struct_size >= offsetof(DomiroBehaviorComponentV1, deactivate_model) && api_->create_with_capabilities &&
               api_->enqueue && api_->take_effect;
    }
    bool supportsLifecycle() const noexcept {
        return api_ && api_->struct_size >= offsetof(DomiroBehaviorComponentV1, create_with_position_policy) &&
               api_->deactivate_model && api_->reactivate_model;
    }
    bool supportsReadonlyPositions() const noexcept {
        return api_ && api_->struct_size >= offsetof(DomiroBehaviorComponentV1, seed_external_position) &&
               api_->create_with_position_policy;
    }
    bool supportsMixedStep() const noexcept {
        return api_ && api_->struct_size >= offsetof(DomiroBehaviorComponentV1, create_with_scene_api) && api_->seed_external_position;
    }
    bool start(const DomiroBehaviorRelease& release, const DomiroJsCapabilities* grants, size_t count,
               DomiroJsError* error, const package_verification::BehaviorComponent* component = nullptr) noexcept {
        return start(release, grants, nullptr, count, error, false, nullptr, false, false, nullptr, nullptr, component);
    }
    bool start(const DomiroBehaviorRelease& release, const DomiroJsCapabilities* grants,
               const uint8_t* position_readonly, size_t count, DomiroJsError* error,
               bool require_mixed_step = false, const DomiroJsSceneApi* scene_api = nullptr,
               bool require_projection = false, bool require_listeners = false,
               DomiroJsBindingFault binding_fault = nullptr, const char* run_id = nullptr,
               const package_verification::BehaviorComponent* component = nullptr) noexcept {
        if (error) *error = {};
        if (runtime_) return fail(error, "behavior runtime is already active");
        if (position_readonly && (!count || count != release.binding_count || !grants))
            return fail(error, "invalid binding position policy inventory");
        if (!release.binding_count) // no filesystem or loader call
            return !require_mixed_step || fail(error, "mixed step requires an active behavior runtime");
        try {
            if (!component) return fail(error, "verified behavior component required");
            module_ = std::make_unique<package_verification::LoadedBehaviorComponent>(*component);
            const auto query = reinterpret_cast<DomiroBehaviorQueryV1>(module_->symbol(DOMIRO_BEHAVIOR_COMPONENT_SYMBOL));
            if (!query) return fail(error, "verified behavior component lacks the behavior export");
            api_ = query();
            if (!api_ || api_->abi_version != DOMIRO_BEHAVIOR_COMPONENT_ABI ||
                api_->struct_size < offsetof(DomiroBehaviorComponentV1, create_with_capabilities) ||
                !api_->build_fingerprint || !api_->create_trusted || !api_->destroy || !api_->mount_model ||
                !api_->attach_trusted || !api_->unmount_model || !api_->position || !api_->capture_position || !api_->step)
                return fail(error, "incompatible behavior component ABI");
            if (require_mixed_step && !supportsMixedStep())
                return fail(error, "component does not support mixed step");
            if (count && (!grants || count != release.binding_count || !supportsEvents()))
                return fail(error, "component does not support the requested behavior capabilities");
            if (position_readonly && !supportsReadonlyPositions())
                return fail(error, "component does not support read-only positions");
            if (require_projection && (!scene_api ||
                api_->struct_size < offsetof(DomiroBehaviorComponentV1, scoped_projection) + sizeof(uint32_t) ||
                api_->scoped_projection != 1))
                return fail(error, "installed behavior component lacks scoped viewport projection");
            const bool has_listeners = api_->struct_size >= offsetof(DomiroBehaviorComponentV1, configure_dispatch) +
                sizeof(api_->configure_dispatch) && api_->configure_dispatch;
            if (require_listeners && !has_listeners)
                return fail(error, "installed behavior component lacks application event listeners");
            if (scene_api) {
                if (api_->struct_size < offsetof(DomiroBehaviorComponentV1, scoped_projection) || !api_->create_with_scene_api)
                    return fail(error, "installed behavior component lacks scoped scene API");
                runtime_ = api_->create_with_scene_api(&release, grants, position_readonly, count, scene_api, error);
            } else if (position_readonly)
                runtime_ = api_->create_with_position_policy(&release, grants, position_readonly, count, error);
            else
                runtime_ = count ? api_->create_with_capabilities(&release, grants, count, error) :
                    api_->create_trusted(&release, error);
            if (runtime_ && has_listeners) api_->configure_dispatch(runtime_,binding_fault,run_id);
            if (!runtime_) reset();
            return runtime_ != nullptr;
        } catch (...) {
            return fail(error, "could not load verified behavior component");
        }
    }
    const DomiroBehaviorComponentV1* api() const noexcept { return api_; }
    DomiroBehaviorRuntime* get() const noexcept { return runtime_; }
    void reset() noexcept {
        if (runtime_) api_->destroy(runtime_);
        runtime_ = nullptr;
        api_ = nullptr;
        module_.reset();
    }
private:
    bool fail(DomiroJsError* error, const char* message) noexcept {
        // Do not tear down an active Run on repeated start.
        if (!runtime_) reset();
        if (error) {
            std::snprintf(error->phase, sizeof(error->phase), "%s", "component");
            std::snprintf(error->message, sizeof(error->message), "%s", message);
        }
        return false;
    }
    std::unique_ptr<package_verification::LoadedBehaviorComponent> module_;
    const DomiroBehaviorComponentV1* api_ = nullptr;
    DomiroBehaviorRuntime* runtime_ = nullptr;
};
}
