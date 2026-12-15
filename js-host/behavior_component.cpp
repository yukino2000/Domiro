#include "behavior_run.hpp"
#include <algorithm>
#include <cstdio>

using namespace domiro::behavior;
struct DomiroBehaviorRuntime {
    explicit DomiroBehaviorRuntime(Release release, const DomiroJsSceneApi* scene_api)
        : run(release, scene_api), declaration(std::move(release)) {
        // The paired artifact is borrowed at initial mount only. Recovery uses
        // the exact verified source retained with the declaration.
        for (auto& b : declaration.bindings) b.trusted_bytecode = nullptr;
    }
    Run run;
    Release declaration;
    const Model* declaredModel(std::string_view id) const noexcept {
        const auto& models = declaration.models;
        const auto found = std::find_if(models.begin(), models.end(), [&](const Model& m) { return m.id == id; });
        return found == models.end() ? nullptr : &*found;
    }
};

namespace {
const char* required(const char* s) {
    if (!s) throw std::invalid_argument("missing component string");
    return s;
}
Binding binding(const DomiroBehaviorBinding& in) {
    if (in.ref_count > model_limit || (in.ref_count && !in.refs))
        throw std::invalid_argument("invalid reference inventory");
    Binding out{required(in.model), required(in.label), required(in.source), {}, in.trusted_bytecode};
    for (size_t i = 0; i < in.ref_count; ++i) out.refs.emplace_back(required(in.refs[i]));
    return out;
}
void fail(DomiroJsError* out, const char* phase, const char* msg) noexcept {
    if (!out) return;
    std::snprintf(out->phase, sizeof(out->phase), "%s", phase);
    std::snprintf(out->message, sizeof(out->message), "%s", msg);
}
template<class F>
auto checked(DomiroJsError* out, const char* phase, F fn) noexcept -> decltype(fn()) {
    if (out) *out = {};
    try { return fn(); }
    catch (const ScriptError& e) { if (out) *out = e.diagnostic(); }
    catch (const std::exception& e) { fail(out, phase, e.what()); }
    catch (...) { fail(out, phase, "behavior component failed"); }
    return {};
}
DomiroBehaviorRuntime* create_impl(const DomiroBehaviorRelease* in, const DomiroJsCapabilities* caps,
                                  const uint8_t* readonly, size_t count, const DomiroJsSceneApi* scene_api,
                                  DomiroJsError* out) noexcept {
    return checked(out, "create", [&] {
        if (!in || !in->binding_count || in->binding_count > model_limit || !in->bindings ||
            in->model_count > model_limit || (in->model_count && !in->models))
            throw std::invalid_argument("invalid component release inventory");
        if (count && (!caps || count != in->binding_count))
            throw std::invalid_argument("invalid capability inventory");
        Release release{required(in->release_id), {}, {}};
        for (size_t i = 0; i < in->model_count; ++i)
            release.models.push_back({required(in->models[i].id), in->models[i].position});
        for (size_t i = 0; i < in->binding_count; ++i) {
            Binding b = binding(in->bindings[i]);
            if (readonly) {
                if (readonly[i] > (scene_api ? 3 : 1)) throw std::invalid_argument("invalid binding position policy");
                b.positions_readonly = (readonly[i] & 1u) != 0;
                b.controller = (readonly[i] & 2u) != 0;
            }
            if (count) {
                const auto& c = caps[i];
                if (c.event_count > DOMIRO_JS_CAP_LIMIT || (c.event_count && !c.events) ||
                    c.action_count > DOMIRO_JS_CAP_LIMIT || (c.action_count && !c.actions))
                    throw std::invalid_argument("invalid binding capability inventory");
                for (size_t j = 0; j < c.event_count; ++j) b.events.emplace_back(required(c.events[j]));
                for (size_t j = 0; j < c.action_count; ++j) b.actions.emplace_back(required(c.actions[j]));
            }
            release.bindings.push_back(std::move(b));
        }
        return new DomiroBehaviorRuntime(std::move(release), scene_api);
    });
}
DomiroBehaviorRuntime* create_with(const DomiroBehaviorRelease* in, const DomiroJsCapabilities* caps,
                                  size_t count, DomiroJsError* out) noexcept {
    return create_impl(in, caps, nullptr, count, nullptr, out);
}
DomiroBehaviorRuntime* create_with_position_policy(const DomiroBehaviorRelease* in, const DomiroJsCapabilities* caps,
                                                  const uint8_t* readonly, size_t count, DomiroJsError* out) noexcept {
    if (!readonly || !count) {
        if (out) *out = {};
        fail(out, "create", "missing binding position policy");
        return nullptr;
    }
    return create_impl(in, caps, readonly, count, nullptr, out);
}
DomiroBehaviorRuntime* create_with_scene_api(const DomiroBehaviorRelease* in, const DomiroJsCapabilities* caps,
                                             const uint8_t* readonly, size_t count, const DomiroJsSceneApi* scene_api,
                                             DomiroJsError* out) noexcept {
    if (!scene_api || (readonly && !count)) {
        if (out) *out = {};
        fail(out, "create", "missing behavior scene API or position policy inventory");
        return nullptr;
    }
    return create_impl(in, caps, readonly, count, scene_api, out);
}
DomiroBehaviorRuntime* create(const DomiroBehaviorRelease* in, DomiroJsError* out) noexcept {
    return create_with(in, nullptr, 0, out);
}
void destroy(DomiroBehaviorRuntime* runtime) noexcept { delete runtime; }
bool mount(DomiroBehaviorRuntime* r, const DomiroBehaviorModel* model, DomiroJsError* out) noexcept {
    return checked(out, "mountModel", [&] {
        if (!r || !model) throw std::invalid_argument("missing runtime or model");
        r->run.mountModel({required(model->id), model->position});
        return true;
    });
}
bool attach(DomiroBehaviorRuntime* r, const DomiroBehaviorBinding* in, DomiroJsError* out) noexcept {
    return checked(out, "attach", [&] {
        if (!r || !in) throw std::invalid_argument("missing runtime or behavior binding");
        r->run.attachTrusted(binding(*in));
        return true;
    });
}
bool unmount(DomiroBehaviorRuntime* r, const char* id) noexcept { return r && id && r->run.unmountModel(id); }
bool position(const DomiroBehaviorRuntime* r, const char* id, DomiroJsPosition* out) noexcept {
    return r && id && out && r->run.position(id, *out);
}
bool capture(DomiroBehaviorRuntime* r, const char* id, DomiroJsPosition pos) noexcept {
    return r && id && r->run.capturePosition(id, pos);
}
bool seed_external(DomiroBehaviorRuntime* r, const char* id, const DomiroJsPosition* pos) noexcept {
    return r && id && r->declaredModel(id) && r->run.seedExternalPosition(id, pos);
}
bool step(DomiroBehaviorRuntime* r, double dt, DomiroJsError* out) noexcept {
    return checked(out, "fixedUpdate", [&] {
        if (!r) throw std::invalid_argument("missing runtime");
        r->run.step(dt);
        return true;
    });
}
bool enqueue(DomiroBehaviorRuntime* r, const char* id, const char* type, const DomiroJsData* data) noexcept {
    return r && id && type && data && r->run.enqueue(id, type, *data);
}
bool take_effect(DomiroBehaviorRuntime* r, DomiroBehaviorEffect* out) noexcept {
    return r && out && r->run.takeEffect(*out);
}
bool deactivate_model(DomiroBehaviorRuntime* r, const char* id) noexcept {
    return r && id && r->declaredModel(id) && r->run.unmountModel(id);
}
bool reactivate_model(DomiroBehaviorRuntime* r, const char* id, DomiroJsError* out) noexcept {
    return checked(out, "reactivate", [&] {
        if (!r || !id) return false;
        const auto* model = r->declaredModel(id);
        DomiroJsPosition position{};
        if (!model || r->run.position(id, position)) return false;
        const auto& bindings = r->declaration.bindings;
        const auto b = std::find_if(bindings.begin(), bindings.end(), [&](const Binding& row) { return row.model == id; });
        if (b != bindings.end()) {
            for (const auto& ref : b->refs)
                if (ref != id && !r->run.position(ref, position)) return false;
        }
        r->run.mountModel(*model);
        try {
            if (b != bindings.end()) r->run.attachTrusted(*b);
        } catch (...) {
            r->run.unmountModel(id);
            throw;
        }
        return true;
    });
}
void configure_dispatch(DomiroBehaviorRuntime* r, DomiroJsBindingFault fault,const char* run_id) noexcept {
    if(r) r->run.configureDispatch(fault,run_id);
}
}
#ifdef _WIN32
#define DOMIRO_EXPORT __declspec(dllexport)
#else
#define DOMIRO_EXPORT __attribute__((visibility("default")))
#endif
extern "C" DOMIRO_EXPORT const DomiroBehaviorComponentV1* domiro_behavior_component_v1() noexcept {
    static const DomiroBehaviorComponentV1 api{DOMIRO_BEHAVIOR_COMPONENT_ABI, sizeof(DomiroBehaviorComponentV1),
        buildFingerprint(), create, destroy, mount, attach, unmount, position, capture, step,
        create_with, enqueue, take_effect, deactivate_model, reactivate_model, create_with_position_policy, seed_external,
        create_with_scene_api, 1, configure_dispatch};
    return &api;
}
