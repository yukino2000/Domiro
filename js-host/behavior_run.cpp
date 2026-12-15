#include "behavior_run.hpp"
#include "behavior_digest.hpp"
#include "js_host_bytecode.h"

#include <cstring>
#include <algorithm>
#include <array>
#include <cmath>

namespace domiro::behavior {
namespace {
bool text(std::string_view str, std::size_t max) {
    return !str.empty() && str.size() <= max && str.find('\0') == std::string_view::npos;
}
bool finite(DomiroJsPosition p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
void validate(const Model& model) {
    if (!text(model.id, 128) || !finite(model.position))
        throw std::invalid_argument("model requires a valid id and three finite coordinates");
}
void validate(const Binding& binding) {
    if (!text(binding.model, 128) || !text(binding.label, 127) ||
        !text(binding.source, 128 * 1024) || binding.refs.size() > model_limit)
        throw std::invalid_argument("invalid behavior model, label, source, or reference count");
    for (const auto* names : {&binding.events, &binding.actions}) {
        if (names->size() > DOMIRO_JS_CAP_LIMIT) throw std::invalid_argument("too many behavior capabilities");
        for (auto it = names->begin(); it != names->end(); ++it)
            if (!text(*it, DOMIRO_JS_NAME_LIMIT) || it->find('*') != it->npos || std::find(names->begin(), it, *it) != it)
                throw std::invalid_argument("invalid or duplicate behavior capability");
    }
}
void validatePairing(const Binding& binding) {
    const auto* artifact = binding.trusted_bytecode;
    if (!artifact) return;
    if (!artifact->build_fingerprint || std::string_view(artifact->build_fingerprint) != buildFingerprint())
        throw std::invalid_argument("bytecode build fingerprint mismatch");
    if (!artifact->source_sha256 || sha256(binding.source.data(), binding.source.size()) != artifact->source_sha256)
        throw std::invalid_argument("bytecode source digest mismatch");
    if (!artifact->bytes || !artifact->size || artifact->size > DOMIRO_JS_BYTECODE_LIMIT ||
        !artifact->bytecode_sha256 || sha256(artifact->bytes, artifact->size) != artifact->bytecode_sha256)
        throw std::invalid_argument("bytecode payload digest or extent mismatch");
}
void validate(const Release& release) {
    if (!text(release.id, 128) || release.models.size() > model_limit || release.bindings.size() > model_limit)
        throw std::invalid_argument("invalid release ID or too many models or behaviors");
    auto known = [&release](std::string_view id) {
        return std::any_of(release.models.begin(), release.models.end(), [&](const Model& m) { return m.id == id; });
    };
    for (std::size_t i = 0; i < release.models.size(); ++i) {
        const Model& model = release.models[i];
        validate(model);
        if (std::any_of(release.models.begin(), release.models.begin() + i,
                        [&](const Model& other) { return other.id == model.id; }))
            throw std::invalid_argument("duplicate model ID");
    }
    // Validate all bindings and references before evaluating any source.
    for (std::size_t i = 0; i < release.bindings.size(); ++i) {
        const Binding& binding = release.bindings[i];
        validate(binding);
        if ((binding.controller ? known(binding.model) || !binding.refs.empty() : !known(binding.model)) ||
            !std::all_of(binding.refs.begin(), binding.refs.end(), known))
            throw std::invalid_argument("behavior has an invalid controller identity or unknown model reference");
        if (std::any_of(release.bindings.begin(), release.bindings.begin() + i,
                        [&](const Binding& other) { return other.model == binding.model; }))
            throw std::invalid_argument("duplicate behavior for model");
    }
}
} // namespace

const char* buildFingerprint() noexcept { return DOMIRO_BEHAVIOR_FINGERPRINT; }

std::vector<CompiledBinding> compileTrusted(const Release& release) {
    validate(release);
    std::vector<CompiledBinding> output;
    if (release.bindings.empty()) return output;
    std::unique_ptr<DomiroJsHost, decltype(&domiro_js_destroy)> compiler(domiro_js_create(), domiro_js_destroy);
    if (!compiler) throw std::runtime_error("could not initialize behavior compiler");
    size_t total = 0;
    for (const auto& b : release.bindings) {
        if (b.trusted_bytecode) throw std::invalid_argument("compiler accepts source only");
        DomiroJsError diag{};
        uint8_t* bytes = nullptr;
        size_t size = 0;
        auto status = domiro_js_compile(compiler.get(), b.label.c_str(), b.source.c_str(), &bytes, &size, &diag);
        std::unique_ptr<uint8_t, decltype(&domiro_js_free_compiled)> owner(bytes, domiro_js_free_compiled);
        if (status != DOMIRO_JS_OK) throw ScriptError(status, diag);
        total += size;
        if (total > 2 * DOMIRO_JS_BYTECODE_LIMIT) throw std::invalid_argument("total bytecode extent exceeds limit");
        output.push_back({b.model, b.label, sha256(b.source.data(), b.source.size()), sha256(bytes, size),
                          {bytes, bytes + size}});
    }
    return output;
}

ScriptError::ScriptError(DomiroJsStatus status, const DomiroJsError& diagnostic)
    : std::runtime_error(diagnostic.message), status_(status), diagnostic_(diagnostic) {}

Run::Run(const Release& release, const DomiroJsSceneApi* scene_api)
    : release_id_(release.id), host_(nullptr, domiro_js_destroy) {
    validate(release);
    host_.reset(domiro_js_create());
    if (!host_) throw std::runtime_error("could not initialize the behavior host");
    domiro_js_set_scene_api(host_.get(), scene_api);
    models_.reserve(model_limit);
    for (const auto& model : release.models) mountModel(model);
    for (const auto& binding : release.bindings)
        if (binding.controller) mountModel({binding.model, {}}, true);
    for (const auto& binding : release.bindings) attachTrusted(binding);
}

const Run::Mounted* Run::find(std::string_view id) const noexcept {
    auto found = std::find_if(models_.begin(), models_.end(), [&](const Mounted& m) { return m.id == id; });
    return found == models_.end() ? nullptr : &*found;
}

void Run::mountModel(const Model& model, bool controller) {
    validate(model);
    if (find(model.id)) throw std::invalid_argument("duplicate live model ID");
    if (models_.size() == model_limit) throw std::invalid_argument("live model limit reached");
    models_.push_back({model.id, {}, controller});
    if (!domiro_js_add_model(host_.get(), model.position, &models_.back().handle)) {
        models_.pop_back();
        throw std::runtime_error("could not allocate live model slot");
    }
    if (!domiro_js_identify_model(host_.get(), models_.back().handle, model.id.c_str(), controller))
        throw std::logic_error("could not identify live model slot");
}

void Run::attachTrusted(const Binding& binding) {
    validate(binding);
    const auto* self = find(binding.model);
    if (!self) throw std::invalid_argument("behavior owner is not mounted");
    std::array<DomiroJsHandle, model_limit> handles;
    for (std::size_t i = 0; i < binding.refs.size(); ++i) {
        const auto* ref = find(binding.refs[i]);
        if (!ref) throw std::invalid_argument("behavior reference is not mounted");
        handles[i] = ref->handle;
    }
    DomiroJsError diag{};
    const auto* artifact = binding.trusted_bytecode;
    validatePairing(binding);
    std::array<const char*, DOMIRO_JS_CAP_LIMIT> events, actions;
    for (size_t i = 0; i < binding.events.size(); ++i) events[i] = binding.events[i].c_str();
    for (size_t i = 0; i < binding.actions.size(); ++i) actions[i] = binding.actions[i].c_str();
    DomiroJsCapabilities caps{events.data(), binding.events.size(), actions.data(), binding.actions.size()};
    auto status = domiro_js_mount_capable_trusted(host_.get(), self->handle, binding.label.c_str(), binding.source.c_str(),
        handles.data(), binding.refs.size(), artifact ? artifact->bytes : nullptr, artifact ? artifact->size : 0,
        &caps, binding.positions_readonly || binding.controller, &diag);
    if (status != DOMIRO_JS_OK) throw ScriptError(status, diag);
}

bool Run::unmountModel(std::string_view id) {
    auto found = std::find_if(models_.begin(), models_.end(), [&](const Mounted& m) { return m.id == id; });
    if (found == models_.end() || !domiro_js_unmount(host_.get(), found->handle)) return false;
    models_.erase(found);
    return true;
}

void Run::step(double dt) {
    DomiroJsError diag{};
    auto status = domiro_js_fixed_step(host_.get(), dt, &diag);
    if (status != DOMIRO_JS_OK) throw ScriptError(status, diag);
}

bool Run::position(std::string_view id, DomiroJsPosition& out) const {
    const auto* model = find(id);
    return model && domiro_js_get_position(host_.get(), model->handle, &out);
}

bool Run::capturePosition(std::string_view id, DomiroJsPosition position) {
    const auto* model = find(id);
    return model && domiro_js_capture_position(host_.get(), model->handle, position);
}

bool Run::seedExternalPosition(std::string_view id, const DomiroJsPosition* position) noexcept {
    const auto* model = find(id);
    return model && domiro_js_seed_external_position(host_.get(), model->handle, position);
}

bool Run::enqueue(std::string_view id, const char* type, const DomiroJsData& data) {
    const auto* model = find(id);
    return model && domiro_js_enqueue(host_.get(), model->handle, type, &data);
}

bool Run::takeEffect(DomiroBehaviorEffect& out) {
    DomiroJsEffect effect;
    while (domiro_js_take_effect(host_.get(), &effect)) {
        const auto found = std::find_if(models_.begin(), models_.end(), [&](const Mounted& m) {
            return m.handle.slot == effect.target.slot && m.handle.generation == effect.target.generation;
        });
        if (found == models_.end()) continue;
        std::strcpy(out.model, found->id.c_str());
        std::strcpy(out.action, effect.action);
        out.args = effect.args;
        return true;
    }
    return false;
}

std::vector<Model> Run::snapshot() const {
    std::vector<Model> result;
    result.reserve(models_.size());
    for (const auto& m : models_) {
        if(m.controller)continue;
        DomiroJsPosition position;
        if (!domiro_js_get_position(host_.get(), m.handle, &position))
            throw std::logic_error("live model lost its handle");
        result.push_back({m.id, position});
    }
    return result;
}
} // namespace domiro::behavior
