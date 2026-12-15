// SPDX-License-Identifier: MIT
#include "native_motion.hpp"
#include "../runtime-host/vendor/json.hpp"
#include "behavior_digest.hpp"
#include "framework_event_types.hpp"
#include "domiro_native_scene.hpp"
#include "package_verification.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace domiro {
namespace {
using Json = nlohmann::json;
constexpr double fixedStep = NativeMotion::mixedStepSeconds;
constexpr unsigned maxCatchUp = 8;

const std::string& name(const Json& text) {
    const auto& s = text.get_ref<const std::string&>();
    if (s.empty() || s.size() > 256 || s.find('\0') != std::string::npos)
        throw std::invalid_argument("invalid native frame model or reference name");
    return s;
}

bool localType(std::string_view type) noexcept {
    return type == "entry.change" || type == "entry.submit" || type == "button.press" || type == "pointer";
}

using LocalKey = std::tuple<std::string, std::string, std::string>;
struct EventRoutes {
    std::set<std::string, std::less<>> publicTypes;
    std::set<LocalKey> local;
    std::set<behavior::FrameworkEventKey> framework;

    bool accepts(std::string_view type, const Json& data) const {
        if (localType(type)) {
            const auto panel = data.find("panel"), node = data.find("node");
            return panel != data.end() && node != data.end() && panel->is_string() && node->is_string() &&
                local.count(LocalKey{type, name(*panel), name(*node)}) != 0;
        }
        const auto group = behavior::frameworkEvent(type);
        if (group != behavior::FrameworkEvent::none) {
            if (framework.empty()) return false;
            const auto key = behavior::frameworkEventKey(type, data);
            if (!key) return false;
            if (group == behavior::FrameworkEvent::inputKey) {
                const auto any = behavior::frameworkInputAnyKey(*key);
                return any && (framework.count(*key) || framework.count(*any));
            }
            return framework.count(*key) != 0;
        }
        return !behavior::reservedFrameworkEventType(type) && publicTypes.find(type) != publicTypes.end();
    }
};

Json eventData(const native_frame::FrameEvent& event) {
    auto data = Json::object();
    for (const auto& arg : event.fields)
        std::visit([&](const auto& value) { data[arg.key] = value; }, arg.value);
    return data;
}

struct Plan {
    std::vector<package_verification::NativeFrameBinding> bindings;
    std::map<std::string, std::vector<uint32_t>, std::less<>> properties;
    std::map<std::string, std::vector<std::string>, std::less<>> publications;
    std::map<std::string, DomiroFrameVec3> models;
    std::set<std::string> owned;
    std::set<std::string> lifecycle;
    std::set<std::string> fromJs;
    std::set<std::string> toJs;
    std::set<std::string> grabbed;
};

Plan prepare(const std::filesystem::path& manifestPath, std::string_view exactManifestBytes,
             std::optional<std::string_view> verifiedJs) {
    Plan result;
    result.bindings = package_verification::readNativeFrame(manifestPath, exactManifestBytes);
    if (result.bindings.empty()) return result;

    const auto manifest = Json::parse(exactManifestBytes);
    if (const auto events = manifest.find("events"); events != manifest.end())
        for (const auto& event : *events) {
            const auto publisher = event.find("publisher");
            if (publisher == event.end() || !publisher->is_object() || !publisher->contains("program") ||
                publisher->value("runtime", std::string{}) != "native") continue;
            result.publications[name(publisher->at("program"))].push_back(name(event.at("type")));
        }
    if (const auto grants = manifest.find("scriptProperties"); grants != manifest.end()) {
        if (!grants->is_array()) throw std::invalid_argument("invalid script property inventory");
        for (const auto& row : *grants) {
            if (!row.is_object()) throw std::invalid_argument("invalid script property row");
            const auto& runtime = row.at("runtime").get_ref<const std::string&>();
            if (runtime == "js") continue;
            if (runtime != "native" || row.size() != 4 || !row.at("target").is_object())
                throw std::invalid_argument("invalid native script property row");
            const auto& program = name(row.at("program"));
            if (std::none_of(result.bindings.begin(), result.bindings.end(),
                    [&](const auto& binding) { return binding.model == program; }))
                throw std::invalid_argument("unknown native script property program: " + program);
            auto& access = result.properties[program];
            const auto& mode = row.at("access").get_ref<const std::string&>();
            if (access.size() == DOMIRO_FRAME_MAX_PROPERTIES)
                throw std::invalid_argument("too many native script properties: " + program);
            if (mode == "read") access.push_back(DOMIRO_FRAME_PROPERTY_READ);
            else if (mode == "write") access.push_back(DOMIRO_FRAME_PROPERTY_WRITE);
            else if (mode == "readWrite") access.push_back(DOMIRO_FRAME_PROPERTY_READ_WRITE);
            else throw std::invalid_argument("invalid native script property access");
        }
    }
    const auto& inventory = manifest.at("behaviorModels");
    if (!inventory.is_array() || inventory.size() > 64)
        throw std::invalid_argument("invalid native frame model inventory");
    for (const auto& row : inventory) {
        const auto& xyz = row.at("translation");
        if (!xyz.is_array() || xyz.size() != 3 ||
            !std::all_of(xyz.begin(), xyz.end(), [](const Json& c) { return c.is_number(); }))
            throw std::invalid_argument("expected three native frame position coordinates");
        const auto p = xyz.get<std::array<double, 3>>();
        if (!std::all_of(p.begin(), p.end(), [](double x) { return std::isfinite(x); }) ||
            !result.models.emplace(name(row.at("id")), DomiroFrameVec3{p[0], p[1], p[2]}).second)
            throw std::invalid_argument("invalid or duplicate native frame model");
    }

    const auto exists = [&](const std::string& model) {
        if (!result.models.count(model)) throw std::invalid_argument("unknown native frame model: " + model);
    };
    if (const auto lifecycle = manifest.find("lifecycleModels"); lifecycle != manifest.end()) {
        if (!lifecycle->is_array() || lifecycle->size() > 64)
            throw std::invalid_argument("invalid native frame lifecycle inventory");
        for (const auto& row : *lifecycle) {
            const auto& id = name(row.at("id"));
            exists(id);
            if (!result.lifecycle.insert(id).second)
                throw std::invalid_argument("duplicate native frame lifecycle model: " + id);
        }
    }
    const auto claim = [&](const std::string& model) {
        if (!result.owned.insert(model).second) throw std::invalid_argument("conflicting native frame writers: " + model);
    };
    std::set<std::string> nativeReads;
    for (const auto& binding : result.bindings) {
        if (binding.controller) {
            if (result.models.count(binding.model) || !binding.refs.empty() ||
                binding.capabilities.contains("positions"))
                throw std::invalid_argument("native controller cannot bind model positions");
            continue;
        }
        exists(binding.model);
        std::set<std::string> writes;
        if (binding.capabilities.value("positions", std::string{}) == "read") nativeReads.insert(binding.model);
        else writes.insert(binding.model);
        for (const auto& ref : binding.refs) {
            exists(ref.model);
            if (ref.writable) writes.insert(ref.model);
            else nativeReads.insert(ref.model);
        }
        for (const auto& model : writes) claim(model);
    }

    const auto requireSeparateWriter = [&](const std::string& model) {
        if (result.owned.count(model)) throw std::invalid_argument("conflicting native and JS/grab position writers: " + model);
    };
    if (const auto js = manifest.find("behavior"); js != manifest.end()) {
        if (!verifiedJs || js->at("sha256") != behavior::sha256(verifiedJs->data(), verifiedJs->size()))
            throw std::invalid_argument("mixed native/JS release requires its validated JS behavior bytes");
        const auto source = Json::parse(*verifiedJs);
        const auto& dt = source.at("fixedStep").at("dt");
        if (!dt.is_number() || dt.get<double>() != fixedStep)
            throw std::invalid_argument("mixed native/JS behavior requires a 1/60 second fixed step");
        for (const auto& binding : source.at("behaviors")) {
            if(binding.value("controller",false))continue;
            const bool readOnly = binding.contains("capabilities") &&
                binding.at("capabilities").value("positions", std::string{}) == "read";
            const auto use = [&](const std::string& model) {
                exists(model);
                if (readOnly) {
                    if (result.owned.count(model)) result.toJs.insert(model);
                } else {
                    requireSeparateWriter(model);
                    if (nativeReads.count(model)) result.fromJs.insert(model);
                }
            };
            use(name(binding.at("model")));
            for (const auto& ref : binding.at("refs")) use(name(ref));
        }
    }
    if (const auto interaction = manifest.find("interaction"); interaction != manifest.end()) {
        if (const auto grabs = interaction->find("grabs"); grabs != interaction->end())
            for (const auto& grab : *grabs) {
                const auto& id = name(grab.at("instance"));
                requireSeparateWriter(id);
                if (grab.value("mode", std::string{}) == "static" && nativeReads.count(id)) {
                    if (result.fromJs.count(id)) throw std::invalid_argument("conflicting JS/grab position writers: " + id);
                    result.grabbed.insert(id);
                }
            }
    }
    return result;
}
} // namespace

struct NativeMotion::Impl {
    native_frame::Scene scene{fixedStep};
    std::vector<BehaviorPosition> positions;
    struct Model {
        DomiroFrameVec3 baseline;
        std::optional<DomiroFrameHandle> handle;
        bool lifecycle;
        std::optional<std::size_t> writer;
        bool external = false;
        bool grabObserved = false;
    };
    struct Program {
        native_frame::SelfAccess self = native_frame::SelfAccess::write;
        native_frame::Module module;
        std::vector<package_verification::NativeFrameRef> refs;
        std::vector<std::string> actions;
        native_frame::PropertyGrants properties;
        native_frame::CapabilityGrants capabilities;
        EventRoutes events;
        std::optional<native_frame::Attachment> attachment;
    };
    std::map<std::string, Model, std::less<>> models;
    std::map<std::string, Program, std::less<>> programs;
    std::vector<Model*> writers;
    std::vector<Model*> mirrors;
    std::vector<std::string> imports;
    std::vector<Transfer> exports;
    double accumulator = 0;
    std::uint64_t ticks = 0;
    std::function<void(NativeMotion&)> inputPump;

    auto findOccurrence(uint64_t attachment) const noexcept {
        return std::find_if(programs.begin(), programs.end(), [&](const auto& row) {
            return row.second.attachment && static_cast<uint64_t>(*row.second.attachment) == attachment;
        });
    }

    explicit Impl(Plan plan) {
        positions.reserve(plan.owned.size());
        writers.reserve(plan.owned.size());
        for (const auto& [id, p] : plan.models) {
            auto& model = models.emplace(id, Model{p, scene.add_model(p), plan.lifecycle.count(id) != 0, {},
                                                   plan.fromJs.count(id) != 0, plan.grabbed.count(id) != 0}).first->second;
            if (plan.owned.count(id)) {
                model.writer = positions.size();
                positions.push_back({id, {p.x, p.y, p.z}});
                writers.push_back(&model);
                if (plan.toJs.count(id)) exports.push_back({id, *model.writer});
            }
            if (model.external) {
                if (!scene.observe_external(*model.handle, p)) throw std::logic_error("invalid native position mirror");
                imports.push_back(id);
                mirrors.push_back(&model);
            }
        }
        std::map<std::filesystem::path, native_frame::Module> modules;
        for (auto& binding : plan.bindings) {
            auto found = modules.find(binding.library);
            if (found == modules.end()) {
                auto module = native_frame::load_module(binding.library,
                    [&binding](const auto& path, const unsigned char* bytes, std::size_t size) {
                        return package_verification::verifyNativeFrameImage(binding, path, bytes, size);
                    });
                found = modules.emplace(binding.library, std::move(module)).first;
            }
            auto& program = programs.try_emplace(binding.model).first->second;
            program.self = binding.controller ? native_frame::SelfAccess::none :
                binding.capabilities.value("positions", std::string{}) == "read" ?
                    native_frame::SelfAccess::read : native_frame::SelfAccess::write;
            program.module = found->second;
            program.refs = std::move(binding.refs);
            program.actions = std::move(binding.actions);
            program.properties.program = binding.model;
            program.capabilities.declared = !binding.capabilities.empty();
            if (const auto grants = plan.properties.find(binding.model); grants != plan.properties.end())
                program.properties.access = std::move(grants->second);
            for (const auto& row : binding.capabilities.value("projection", Json::array())) {
                native_frame::CapabilityGrants::Projection scope{name(row.at("viewport")), {}, {}, {}};
                if (!row.contains("world")) {
                    scope.instance = name(row.at("instance"));
                    scope.mesh = row.at("mesh").get<std::string>();
                    scope.joint = name(row.at("joint"));
                }
                program.capabilities.projection.push_back(std::move(scope));
            }
            for (const auto& row : binding.capabilities.value("uiText", Json::array()))
                program.capabilities.ui_text.push_back({name(row.at("panel")), name(row.at("node"))});
            for (const auto& row : binding.capabilities.value("events", Json::array()))
                program.events.publicTypes.insert(name(row));
            for (const auto& row : binding.capabilities.value("localEvents", Json::array()))
                program.events.local.emplace(name(row.at("type")), name(row.at("panel")), name(row.at("node")));
            for (const auto& row : binding.capabilities.value("frameworkEvents", Json::array()))
                program.events.framework.insert(behavior::frameworkEventKey(name(row.at("type")), row).value());
            program.capabilities.receives_events = !program.events.publicTypes.empty() ||
                !program.events.local.empty() || !program.events.framework.empty();
            if (binding.publishesEvents) program.capabilities.publish_types = std::move(plan.publications.at(binding.model));
            attach(program, binding.controller ? DomiroFrameHandle{} : *models.at(binding.model).handle);
        }
    }

    bool collectPositions() {
        bool changed = false;
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const auto handle = writers[i]->handle;
            if (!handle) continue;
            const auto p = scene.position(*handle).value();
            auto& old = positions[i].position;
            changed |= p.x != old.x || p.y != old.y || p.z != old.z;
            old = {p.x, p.y, p.z};
        }
        return changed;
    }

    void attach(Program& program, DomiroFrameHandle handle) {
        std::vector<native_frame::Ref> refs;
        refs.reserve(program.refs.size());
        for (const auto& ref : program.refs)
            refs.push_back({ref.alias, models.at(ref.model).handle.value(), ref.writable});
        program.attachment = scene.attach(program.module, handle, std::move(refs), program.actions,
                                          program.properties, program.capabilities, program.self);
    }

    const Model* reactivationTarget(std::string_view id) const {
        const auto found = models.find(id);
        if (found == models.end() || !found->second.lifecycle || found->second.handle) return nullptr;
        if (const auto program = programs.find(id); program != programs.end())
            for (const auto& ref : program->second.refs)
                if (!models.at(ref.model).handle) return nullptr;
        return &found->second;
    }
};

NativeMotion::NativeMotion(const std::filesystem::path& manifestPath, std::string_view exactManifestBytes,
                           std::optional<std::string_view> verifiedJs) {
    auto plan = prepare(manifestPath, exactManifestBytes, verifiedJs);
    if (!plan.bindings.empty()) impl_ = std::make_unique<Impl>(std::move(plan));
}
NativeMotion::~NativeMotion() = default;

void NativeMotion::validate(const std::filesystem::path& manifestPath, std::string_view exactManifestBytes,
                            std::optional<std::string_view> verifiedJs) {
    (void)prepare(manifestPath, exactManifestBytes, verifiedJs);
}

bool NativeMotion::advance(double elapsedSeconds) {
    if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0) throw std::invalid_argument("invalid native frame elapsed time");
    if (!impl_) return false;
    auto& s = *impl_;
    s.accumulator = std::min(s.accumulator + elapsedSeconds, fixedStep * maxCatchUp);
    const auto steps = std::min(maxCatchUp, static_cast<unsigned>(s.accumulator / fixedStep));
    if (!steps || !s.scene.can_step()) return false;
    for (unsigned step = 0; step < steps && s.scene.can_step(); ++step) {
        if (s.inputPump) s.inputPump(*this);
        s.ticks = s.scene.fixed_step().tick;
        s.accumulator = std::max(0.0, s.accumulator - fixedStep);
    }

    return s.collectPositions();
}

void NativeMotion::setPropertyApi(PropertyApi api) {
    if (impl_) impl_->scene.set_property_api(
        {std::move(api.read), std::move(api.validate), std::move(api.commit)});
}

void NativeMotion::setQueryApi(QueryApi api) {
    if (impl_) impl_->scene.set_query_api({std::move(api.project), std::move(api.uiText)});
}

void NativeMotion::setInputPump(std::function<void(NativeMotion&)> pump) {
    if (impl_) impl_->inputPump = std::move(pump);
}

NativeMotion::Occurrence NativeMotion::occurrence(std::string_view program) const noexcept {
    Occurrence out;
    if (!impl_) return out;
    const auto found = impl_->programs.find(program);
    if (found != impl_->programs.end() && found->second.attachment) {
        out.scene_ = impl_->scene.identity();
        out.attachment_ = static_cast<uint64_t>(*found->second.attachment);
    }
    return out;
}

bool NativeMotion::isCurrent(const Occurrence& occurrence) const noexcept {
    return impl_ && occurrence.scene_ == impl_->scene.identity() && occurrence.attachment_ &&
        impl_->findOccurrence(occurrence.attachment_) != impl_->programs.end();
}

bool NativeMotion::enqueue(const Occurrence& occurrence, std::string_view type, const Json& data) {
    if (!impl_ || occurrence.scene_ != impl_->scene.identity() || type.empty() ||
        type.size() > DOMIRO_FRAME_MAX_ACTION_NAME_BYTES || !data.is_object() ||
        data.size() > DOMIRO_FRAME_MAX_EVENT_FIELDS) return false;
    const auto program = impl_->findOccurrence(occurrence.attachment_);
    if (program == impl_->programs.end()) return false;
    try {
        if (!program->second.events.accepts(type, data)) return false;
        native_frame::FrameEvent event{std::string(type), {}};
        event.fields.reserve(data.size());
        for (const auto& [key, value] : data.items()) {
            if (key.empty() || key.size() > DOMIRO_FRAME_MAX_ACTION_NAME_BYTES) return false;
            native_frame::ActionValue field = nullptr;
            if (const auto* text = value.get_ptr<const std::string*>()) {
                if (text->size() > DOMIRO_FRAME_MAX_EVENT_TEXT_BYTES) return false;
                field = *text;
            } else if (value.is_number()) field = value.get<double>();
            else if (value.is_boolean()) field = value.get<bool>();
            else if (!value.is_null()) return false;
            event.fields.push_back({key, std::move(field)});
        }
        return impl_->scene.enqueue(*program->second.attachment, std::move(event));
    } catch (const Json::exception&) { return false; }
}

void NativeMotion::setPublishValidator(std::function<bool(std::string_view, std::string_view, const Json&)> validator) {
    if (!impl_) return;
    native_frame::PublishValidator call;
    if (validator) call = [validate = std::move(validator)](std::string_view program, const auto& event) {
        return validate(program, event.type, eventData(event));
    };
    impl_->scene.set_publish_validator(std::move(call));
}

std::vector<NativePublication> NativeMotion::takePublications() {
    if (!impl_) return {};
    const auto pending = impl_->scene.take_publications();
    std::vector<NativePublication> result;
    result.reserve(pending.size());
    for (const auto& publication : pending) {
        const auto program = impl_->findOccurrence(static_cast<uint64_t>(publication.attachment));
        if (program == impl_->programs.end()) continue;
        NativePublication out;
        out.model = program->first;
        out.type = publication.event.type;
        out.data = eventData(publication.event);
        out.scene_ = impl_->scene.identity();
        out.attachment_ = static_cast<uint64_t>(publication.attachment);
        result.push_back(std::move(out));
    }
    return result;
}

bool NativeMotion::isCurrent(const NativePublication& publication) const noexcept {
    const auto token = occurrence(publication.model);
    return token.scene_ && token.scene_ == publication.scene_ && token.attachment_ == publication.attachment_;
}

std::vector<NativeActionEffect> NativeMotion::takeEffects() {
    if (!impl_) return {};
    auto pending = impl_->scene.take_actions();
    std::vector<NativeActionEffect> result;
    result.reserve(pending.size());
    for (auto& request : pending) {
        const auto program = impl_->findOccurrence(static_cast<uint64_t>(request.attachment));
        if (program == impl_->programs.end()) continue;
        NativeActionEffect effect;
        effect.model = program->first;
        effect.action = std::move(request.action);
        effect.args = nlohmann::json::object();
        for (auto& arg : request.args) {
            std::visit([&](auto& value) { effect.args[std::move(arg.key)] = std::move(value); }, arg.value);
        }
        effect.scene_ = impl_->scene.identity();
        effect.attachment_ = static_cast<uint64_t>(request.attachment);
        result.push_back(std::move(effect));
    }
    return result;
}

bool NativeMotion::isCurrent(const NativeActionEffect& effect) const noexcept {
    const auto token = occurrence(effect.model);
    return token.scene_ && token.scene_ == effect.scene_ && token.attachment_ == effect.attachment_;
}

bool NativeMotion::allowsAction(std::string_view model, std::string_view action) const noexcept {
    if (!impl_) return false;
    const auto it = impl_->programs.find(model);
    if (it == impl_->programs.end()) return false;
    const auto& allowed = it->second.actions;
    return std::find(allowed.begin(), allowed.end(), action) != allowed.end();
}

bool NativeMotion::canStep() const noexcept { return impl_ && impl_->scene.can_step(); }
void NativeMotion::discardEffects() noexcept {
    if (!impl_) return;
    impl_->scene.discard_actions();
    impl_->scene.discard_publications();
}

bool NativeMotion::deactivateModel(std::string_view id) {
    if (!impl_) return false;
    const auto found = impl_->models.find(id);
    if (found == impl_->models.end() || !found->second.lifecycle || !found->second.handle) return false;
    if (!impl_->scene.remove_model(*found->second.handle)) return false;
    found->second.handle.reset();
    if (const auto program = impl_->programs.find(id); program != impl_->programs.end())
        program->second.attachment.reset();
    return true;
}

bool NativeMotion::canReactivateModel(std::string_view id) const {
    return impl_ && impl_->reactivationTarget(id);
}

bool NativeMotion::reactivateModel(std::string_view id) {
    if (!canReactivateModel(id)) return false;
    auto& model = impl_->models.find(id)->second;
    const auto handle = impl_->scene.add_model(model.baseline);
    try {
        if (model.external && !impl_->scene.observe_external(handle, std::nullopt))
            throw std::logic_error("invalid reactivated native position mirror");
        // Existing mounts keep their original generation. Only this model's
        // own mount takes a new snapshot of currently active reference handles.
        if (const auto program = impl_->programs.find(id); program != impl_->programs.end())
            impl_->attach(program->second, handle);
    } catch (const std::exception&) {
        impl_->scene.remove_model(handle);
        return false;
    }
    model.handle = handle;
    if (model.writer) {
        const auto p = model.baseline;
        impl_->positions[*model.writer].position = {p.x, p.y, p.z};
    }
    return true;
}

bool NativeMotion::observeGrabPosition(std::string_view id, DomiroJsPosition absolute) {
    if (!std::isfinite(absolute.x) || !std::isfinite(absolute.y) || !std::isfinite(absolute.z)) return false;
    if (!impl_) return true;
    const auto found = impl_->models.find(id);
    if (found == impl_->models.end()) return true;
    const auto& model = found->second;
    if (model.writer || model.external) return false;
    if (!model.grabObserved || !model.handle) return true;
    return impl_->scene.observe_external(*model.handle, DomiroFrameVec3{absolute.x, absolute.y, absolute.z});
}

const std::vector<BehaviorPosition>& NativeMotion::positions() const noexcept {
    static const std::vector<BehaviorPosition> empty;
    return impl_ ? impl_->positions : empty;
}

const std::vector<NativeMotion::Transfer>& NativeMotion::exportsToJs() const noexcept {
    static const std::vector<Transfer> empty;
    return impl_ ? impl_->exports : empty;
}

const std::vector<std::string>& NativeMotion::importsFromJs() const noexcept {
    static const std::vector<std::string> empty;
    return impl_ ? impl_->imports : empty;
}

std::optional<DomiroJsPosition> NativeMotion::sampleWriter(std::size_t index) const noexcept {
    if (!impl_ || index >= impl_->writers.size() || !impl_->writers[index]->handle) return std::nullopt;
    return impl_->positions[index].position;
}

bool NativeMotion::seedExternalPosition(std::size_t index, std::optional<DomiroJsPosition> sample) {
    if (!impl_ || index >= impl_->mirrors.size()) return false;
    const auto handle = impl_->mirrors[index]->handle;
    if (!handle) return !sample;
    return impl_->scene.observe_external(*handle, sample
        ? std::optional<DomiroFrameVec3>(DomiroFrameVec3{sample->x, sample->y, sample->z}) : std::nullopt);
}

bool NativeMotion::mixedFixedStep() {
    if (!impl_) throw std::logic_error("mixed step requires an active native scene");
    if (!canStep()) throw std::logic_error("native output queues must be drained before stepping");
    if (impl_->inputPump) impl_->inputPump(*this);
    const auto summary = impl_->scene.fixed_step();
    impl_->ticks = summary.tick;
    if (summary.rejected) {
        discardEffects();
        throw std::runtime_error("native callback rejected a mixed fixed step");
    }
    return impl_->collectPositions();
}
std::uint64_t NativeMotion::ticks() const noexcept { return impl_ ? impl_->ticks : 0; }
double NativeMotion::stepSeconds() const noexcept { return impl_ ? fixedStep : 0; }
bool NativeMotion::active() const noexcept { return static_cast<bool>(impl_); }
} // namespace domiro
