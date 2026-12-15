#include "module_internal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace domiro::native_frame {
namespace {
constexpr auto invalid = static_cast<DomiroFrameResult>(DOMIRO_FRAME_INVALID_HANDLE);
constexpr auto ok = static_cast<DomiroFrameResult>(DOMIRO_FRAME_OK);

bool finite(DomiroFrameVec3 p) noexcept {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

constexpr std::size_t maxPendingActions = 512;
constexpr std::size_t maxPendingPublications = 512;

// Strict UTF-8, excluding NUL. For names also exclude ASCII controls.
bool action_text(DomiroFrameText text, uint32_t limit, bool name) noexcept {
    if (text.size > limit || (text.size && !text.data) || (name && !text.size)) return false;
    for (uint32_t i = 0; i < text.size;) {
        const auto c = static_cast<unsigned char>(text.data[i++]);
        if (c < 0x80) {
            if (!c || (name && (c < 0x20 || c == 0x7f))) return false;
            continue;
        }
        if (c < 0xc2 || c > 0xf4) return false;
        const uint32_t n = c < 0xe0 ? 1U : c < 0xf0 ? 2U : 3U;
        if (n > text.size - i) return false;
        const auto first = static_cast<unsigned char>(text.data[i]);
        if ((c == 0xe0 && first < 0xa0) || (c == 0xed && first > 0x9f) ||
            (c == 0xf0 && first < 0x90) || (c == 0xf4 && first > 0x8f)) return false;
        for (uint32_t j = 0; j < n; ++j)
            if ((static_cast<unsigned char>(text.data[i++]) & 0xc0) != 0x80) return false;
    }
    return true;
}

bool property_value(const DomiroFramePropertyValue& value) noexcept {
    switch (value.kind) {
    case DOMIRO_FRAME_PROPERTY_SCALAR:
        return std::isfinite(value.value.scalar);
    case DOMIRO_FRAME_PROPERTY_BOOL: return value.value.boolean <= 1;
    case DOMIRO_FRAME_PROPERTY_INT: return true;
    case DOMIRO_FRAME_PROPERTY_BVEC2:
    case DOMIRO_FRAME_PROPERTY_BVEC3:
    case DOMIRO_FRAME_PROPERTY_BVEC4:
        return std::all_of(value.value.boolean_vector,
            value.value.boolean_vector + (value.kind - DOMIRO_FRAME_PROPERTY_BVEC2 + 2),
            [](uint32_t lane) {return lane<=1;});
    case DOMIRO_FRAME_PROPERTY_IVEC2:
    case DOMIRO_FRAME_PROPERTY_IVEC3:
    case DOMIRO_FRAME_PROPERTY_IVEC4:
    case DOMIRO_FRAME_PROPERTY_UINT:
    case DOMIRO_FRAME_PROPERTY_UVEC2:
    case DOMIRO_FRAME_PROPERTY_UVEC3:
    case DOMIRO_FRAME_PROPERTY_UVEC4: return true;
    case DOMIRO_FRAME_PROPERTY_VEC2:
    case DOMIRO_FRAME_PROPERTY_VEC3:
    case DOMIRO_FRAME_PROPERTY_VEC4:
        return std::all_of(value.value.vector, value.value.vector + value.kind,
                           [](double component) { return std::isfinite(component); });
    case DOMIRO_FRAME_PROPERTY_MAT2:
    case DOMIRO_FRAME_PROPERTY_MAT3:
    case DOMIRO_FRAME_PROPERTY_MAT4: {
        const auto dimension=value.kind-DOMIRO_FRAME_PROPERTY_MAT2+2;
        return std::all_of(value.value.matrix,value.value.matrix+dimension*dimension,
                           [](double component){return std::isfinite(component);});
    }
    case DOMIRO_FRAME_PROPERTY_TEXT:
        return action_text({value.value.text.data, value.value.text.size},
                           DOMIRO_FRAME_MAX_PROPERTY_TEXT_BYTES, false);
    default: return false;
    }
}

std::string_view view(DomiroFrameText text) noexcept {
    return text.size ? std::string_view(text.data, text.size) : std::string_view{};
}

DomiroFrameText text_view(std::string_view text) noexcept {
    return {text.data(), static_cast<uint32_t>(text.size())};
}

bool event_field(const ActionArgument& field) noexcept {
    if (field.key.size() > DOMIRO_FRAME_MAX_ACTION_NAME_BYTES ||
        !action_text(text_view(field.key), DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, true)) return false;
    if (const auto* s = std::get_if<std::string>(&field.value))
        return s->size() <= DOMIRO_FRAME_MAX_EVENT_TEXT_BYTES &&
            action_text(text_view(*s), DOMIRO_FRAME_MAX_EVENT_TEXT_BYTES, false);
    if (const auto* n = std::get_if<double>(&field.value)) return std::isfinite(*n);
    return true;
}

DomiroFrameActionArg abi_field(const ActionArgument& field) noexcept {
    DomiroFrameActionArg out{};
    out.key = text_view(field.key);
    if (const auto* s = std::get_if<std::string>(&field.value)) {
        out.kind = DOMIRO_FRAME_ACTION_STRING;
        out.value.string = text_view(*s);
    } else if (const auto* n = std::get_if<double>(&field.value)) {
        out.kind = DOMIRO_FRAME_ACTION_NUMBER;
        out.value.number = *n;
    } else if (const auto* b = std::get_if<bool>(&field.value)) {
        out.kind = DOMIRO_FRAME_ACTION_BOOL;
        out.value.boolean = *b;
    }
    return out;
}

bool decode_fields(const DomiroFrameActionArg* fields, uint32_t count, uint32_t text_limit,
                   std::vector<ActionArgument>& out) {
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const auto& arg = fields[i];
        if (!action_text(arg.key, DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, true)) return false;
        const auto key = view(arg.key);
        for (const auto& prior : out) if (prior.key == key) return false;
        ActionValue value = nullptr;
        switch (arg.kind) {
        case DOMIRO_FRAME_ACTION_NULL: break;
        case DOMIRO_FRAME_ACTION_BOOL:
            if (arg.value.boolean > 1) return false;
            value = arg.value.boolean != 0;
            break;
        case DOMIRO_FRAME_ACTION_NUMBER:
            if (!std::isfinite(arg.value.number)) return false;
            value = arg.value.number;
            break;
        case DOMIRO_FRAME_ACTION_STRING:
            if (!action_text(arg.value.string, text_limit, false)) return false;
            value = std::string(view(arg.value.string));
            break;
        default: return false;
        }
        out.push_back({std::string(key), std::move(value)});
    }
    return true;
}

void* next_callback_context() noexcept {
    static std::atomic<std::uintptr_t> last{0};
    auto id = last.load(std::memory_order_relaxed);
    do {
        if (id == std::numeric_limits<std::uintptr_t>::max()) return nullptr;
    } while (!last.compare_exchange_weak(id, id + 1, std::memory_order_relaxed));
    return reinterpret_cast<void*>(id + 1); // Opaque identity; never dereferenced.
}

bool same(DomiroFrameHandle a, DomiroFrameHandle b) noexcept {
    return a.scene == b.scene && a.slot == b.slot && a.generation == b.generation;
}

uint64_t next_scene_id() {
    static std::atomic<uint64_t> last{0};
    auto current = last.load(std::memory_order_relaxed);
    do {
        if (current == std::numeric_limits<uint64_t>::max()) {
            throw std::overflow_error("native frame scene IDs exhausted");
        }
    } while (!last.compare_exchange_weak(current, current + 1, std::memory_order_relaxed));
    return current + 1;
}
} // namespace

struct Scene::Impl {
    struct Slot {
        DomiroFrameVec3 position{};
        uint32_t generation = 1;
        bool alive = true;
        std::size_t writers = 0;
        bool external = false;
        bool sample_present = true;
    };
    struct PropertyWrite {
        uint32_t ordinal;
        DomiroFramePropertyValue value;
    };
    struct Mount {
        Module module;
        DomiroFrameHandle self;
        SelfAccess self_access = SelfAccess::write;
        std::vector<Ref> refs;
        void* state = nullptr;
        bool created = false;
        std::optional<DomiroFrameResult> last;
        std::array<DomiroFramePositionWrite, DOMIRO_FRAME_MAX_WRITES> writes{};
        uint32_t count = 0;
        std::vector<std::string> actions;
        std::vector<ActionRequest> staged;
        std::string program;
        std::vector<DomiroFramePropertyBinding> properties;
        std::vector<PropertyWrite> property_writes;
        CapabilityGrants capabilities;
        std::vector<FrameEvent> inbox;
        std::vector<Publication> publications;

        Mount(Module m, DomiroFrameHandle h, std::vector<Ref> bindings, std::vector<std::string> allowed)
            : module(std::move(m)), self(h), refs(std::move(bindings)), actions(std::move(allowed)) {}
        ~Mount() noexcept {
            if (created) {
                try { module->api.destroy(state); } catch (...) { /* ABI contract violation. */ }
            }
        }
    };
    struct Transaction {
        const Impl& scene;
        Mount& mount;
        Attachment attachment;
        DomiroFrameResult error = ok;
        uint32_t property_ops = 0;
        uint32_t query_ops = 0, publish_ops = 0;
        void* context = next_callback_context();
        inline static thread_local Transaction* active = nullptr;
        static Transaction* current(void* context) noexcept {
            return context && active && active->context == context ? active : nullptr;
        }

        DomiroFrameResult check_property(DomiroFramePropertyHandle property, uint32_t access) noexcept {
            if (error != ok) return error;
            if (property_ops == DOMIRO_FRAME_MAX_PROPERTY_OPS) return error = DOMIRO_FRAME_CAPACITY;
            ++property_ops;
            if (property.scene != scene.id || property.attachment != static_cast<uint64_t>(attachment) ||
                property.ordinal >= mount.properties.size()) return error = invalid;
            if (!(mount.properties[property.ordinal].access & access)) return error = DOMIRO_FRAME_PROPERTY_DENIED;
            return ok;
        }

        static DomiroFrameResult DOMIRO_FRAME_CALL read_property(void* context, DomiroFramePropertyHandle property,
                DomiroFramePropertyValue* out) noexcept {
            auto* current_tx = current(context);
            if (!current_tx) return invalid;
            auto& tx = *current_tx;
            if (tx.check_property(property, DOMIRO_FRAME_PROPERTY_READ) != ok) return tx.error;
            if (!out) return tx.error = DOMIRO_FRAME_INVALID_ARGUMENT;
            try {
                DomiroFramePropertyValue value{};
                const auto& read = tx.scene.property_api.read;
                if (!read || !read(tx.mount.program, property.ordinal, value) || !property_value(value))
                    return tx.error = DOMIRO_FRAME_PROPERTY_DENIED;
                *out = value;
            } catch (...) { return tx.error = DOMIRO_FRAME_CALLBACK_FAILED; }
            return ok;
        }

        static DomiroFrameResult DOMIRO_FRAME_CALL stage_property(void* context, DomiroFramePropertyHandle property,
                const DomiroFramePropertyValue* value) noexcept {
            auto* current_tx = current(context);
            if (!current_tx) return invalid;
            auto& tx = *current_tx;
            if (tx.check_property(property, DOMIRO_FRAME_PROPERTY_WRITE) != ok) return tx.error;
            if (!value || !property_value(*value)) return tx.error = DOMIRO_FRAME_INVALID_ARGUMENT;
            auto& writes = tx.mount.property_writes;
            for (const auto& write : writes)
                if (write.ordinal == property.ordinal) return tx.error = DOMIRO_FRAME_DUPLICATE_WRITE;
            try {
                const auto& api = tx.scene.property_api;
                if (!api.validate || !api.commit || !api.validate(tx.mount.program, property.ordinal, *value))
                    return tx.error = DOMIRO_FRAME_PROPERTY_DENIED;
                writes.push_back({property.ordinal, *value});
            } catch (...) { return tx.error = DOMIRO_FRAME_CALLBACK_FAILED; }
            return ok;
        }

        static DomiroFrameResult DOMIRO_FRAME_CALL project(void* context,
                const DomiroFrameProjectionRequest* r, DomiroFrameProjection* out) noexcept {
            auto* tx = current(context);
            if (!tx) return invalid;
            if (tx->query_ops == DOMIRO_FRAME_MAX_QUERY_OPS) return DOMIRO_FRAME_CAPACITY;
            ++tx->query_ops;
            if (!r || !out || !finite(r->offset) ||
                !action_text(r->viewport, DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, true) ||
                !action_text(r->instance, DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, false) ||
                !action_text(r->mesh, DOMIRO_FRAME_MAX_EVENT_TEXT_BYTES, false) ||
                !action_text(r->joint, DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, false) ||
                (r->instance.size == 0) != (r->mesh.size == 0) ||
                (r->instance.size == 0) != (r->joint.size == 0)) return DOMIRO_FRAME_INVALID_ARGUMENT;
            const auto viewport = view(r->viewport), instance = view(r->instance);
            const auto mesh = view(r->mesh), joint = view(r->joint);
            const auto& scopes = tx->mount.capabilities.projection;
            if (std::none_of(scopes.begin(), scopes.end(), [&](const auto& s) {
                    return s.viewport == viewport && s.instance == instance && s.mesh == mesh && s.joint == joint;
                })) return DOMIRO_FRAME_CAPABILITY_DENIED;
            const auto& call = tx->scene.query_api.project;
            if (!call) return DOMIRO_FRAME_NOT_AVAILABLE;
            try {
                DomiroFrameProjection result{};
                if (!call(tx->mount.program, viewport, instance, mesh, joint, r->offset, result))
                    return DOMIRO_FRAME_NOT_AVAILABLE;
                if (!finite({result.x, result.y, result.depth}) || result.inside > 1)
                    return DOMIRO_FRAME_CALLBACK_FAILED;
                *out = result;
                return ok;
            } catch (...) { return DOMIRO_FRAME_CALLBACK_FAILED; }
        }

        static DomiroFrameResult DOMIRO_FRAME_CALL ui_text(void* context,
                const DomiroFrameTextRequest* r, DomiroFrameTextMatch* out) noexcept {
            auto* tx = current(context);
            if (!tx) return invalid;
            if (tx->query_ops == DOMIRO_FRAME_MAX_QUERY_OPS) return DOMIRO_FRAME_CAPACITY;
            ++tx->query_ops;
            if (!r || !action_text(r->panel, DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, true) ||
                !action_text(r->node, DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, true) ||
                r->op > DOMIRO_FRAME_TEXT_CLEAR || r->reverse > 1 ||
                (r->op == DOMIRO_FRAME_TEXT_FIND ?
                    (!out || !r->query.size || !action_text(r->query, DOMIRO_FRAME_MAX_EVENT_TEXT_BYTES, false)) :
                    (r->query.size || r->reverse))) return DOMIRO_FRAME_INVALID_ARGUMENT;
            const auto panel = view(r->panel), node = view(r->node);
            const auto& scopes = tx->mount.capabilities.ui_text;
            if (std::none_of(scopes.begin(), scopes.end(), [&](const auto& s) {
                    return s.panel == panel && s.node == node;
                })) return DOMIRO_FRAME_CAPABILITY_DENIED;
            const auto mount_id = static_cast<uint64_t>(tx->attachment);
            const auto prior = r->prior;
            if (prior.token ? (prior.scene != tx->scene.id || prior.attachment != mount_id) :
                (prior.scene || prior.attachment || r->op == DOMIRO_FRAME_TEXT_SELECT || r->op == DOMIRO_FRAME_TEXT_CLEAR))
                return invalid;
            const auto& call = tx->scene.query_api.ui_text;
            if (!call) return DOMIRO_FRAME_NOT_AVAILABLE;
            try {
                uint32_t result = 0;
                if (!call(tx->mount.program, mount_id, r->op, panel, node, view(r->query), prior.token,
                          r->reverse != 0, result)) return DOMIRO_FRAME_NOT_AVAILABLE;
                if (r->op == DOMIRO_FRAME_TEXT_FIND) {
                    if (!result) return DOMIRO_FRAME_NOT_AVAILABLE;
                    *out = {tx->scene.id, mount_id, result};
                }
                return ok;
            } catch (...) { return DOMIRO_FRAME_CALLBACK_FAILED; }
        }

        static DomiroFrameResult DOMIRO_FRAME_CALL publish(void* context, const DomiroFrameEvent* e) noexcept {
            auto* tx = current(context);
            if (!tx) return invalid;
            if (tx->error != ok) return tx->error;
            if (tx->publish_ops == DOMIRO_FRAME_MAX_EVENTS) return tx->error = DOMIRO_FRAME_CAPACITY;
            ++tx->publish_ops;
            if (!e || !action_text(e->type, DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, true) ||
                (e->field_count && !e->fields)) return tx->error = DOMIRO_FRAME_INVALID_ARGUMENT;
            if (e->field_count > DOMIRO_FRAME_MAX_EVENT_FIELDS) return tx->error = DOMIRO_FRAME_CAPACITY;
            auto& mount = tx->mount;
            const auto type = view(e->type);
            const auto& allowed = mount.capabilities.publish_types;
            const auto& validate = tx->scene.publish_validator;
            if (!validate || std::find(allowed.begin(), allowed.end(), type) == allowed.end())
                return DOMIRO_FRAME_CAPABILITY_DENIED;
            try {
                FrameEvent event{std::string(type), {}};
                if (!decode_fields(e->fields, e->field_count, DOMIRO_FRAME_MAX_EVENT_TEXT_BYTES, event.fields))
                    return tx->error = DOMIRO_FRAME_INVALID_ARGUMENT;
                if (!validate(mount.program, event)) return DOMIRO_FRAME_CAPABILITY_DENIED;
                mount.publications.push_back({tx->attachment, mount.self, std::move(event)});
                return ok;
            } catch (...) { return tx->error = DOMIRO_FRAME_CALLBACK_FAILED; }
        }

        static DomiroFrameResult DOMIRO_FRAME_CALL stage(void* context,
                const DomiroFramePositionWrite* writes, uint32_t count) noexcept {
            if (!context) return DOMIRO_FRAME_INVALID_ARGUMENT;
            auto* current_tx = current(context);
            if (!current_tx) return invalid;
            auto& tx = *current_tx;
            auto& mount = tx.mount;
            if (tx.error != ok) return tx.error;
            if (count > DOMIRO_FRAME_MAX_WRITES - mount.count) {
                return tx.error = DOMIRO_FRAME_CAPACITY;
            }
            if (count != 0 && !writes) return tx.error = DOMIRO_FRAME_INVALID_ARGUMENT;
            if (count && mount.self_access == SelfAccess::none) return tx.error = invalid;
            for (uint32_t i = 0; i < count; ++i) {
                const auto& write = writes[i];
                if (!finite(write.position)) return tx.error = DOMIRO_FRAME_INVALID_ARGUMENT;
                const auto* slot = tx.scene.lookup(write.handle);
                if (!slot) return tx.error = invalid;
                if (slot->external) return tx.error = DOMIRO_FRAME_READ_ONLY;
                if (same(mount.self, write.handle)) {
                    if (mount.self_access != SelfAccess::write) return tx.error = DOMIRO_FRAME_READ_ONLY;
                } else {
                    bool writable = false;
                    bool bound = false;
                    for (const auto& ref : mount.refs) {
                        if (same(ref.handle, write.handle)) {
                            bound = true;
                            writable = writable || ref.writable;
                        }
                    }
                    if (!bound) return tx.error = invalid;
                    if (!writable) return tx.error = DOMIRO_FRAME_READ_ONLY;
                }
                for (uint32_t k = 0; k < mount.count; ++k) {
                    if (same(mount.writes[k].handle, write.handle)) {
                        return tx.error = DOMIRO_FRAME_DUPLICATE_WRITE;
                    }
                }
                mount.writes[mount.count++] = write;
            }
            return ok;
        }

        static DomiroFrameResult DOMIRO_FRAME_CALL stage_action(void* context,
                const DomiroFrameActionRequest* request) noexcept {
            if (!context) return DOMIRO_FRAME_INVALID_ARGUMENT;
            auto* current_tx = current(context);
            if (!current_tx) return invalid;
            auto& tx = *current_tx;
            auto& mount = tx.mount;
            if (tx.error != ok) return tx.error;
            if (!request || !action_text(request->action, DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, true) ||
                (request->arg_count && !request->args)) return tx.error = DOMIRO_FRAME_INVALID_ARGUMENT;
            const auto name = view(request->action);
            if (std::find(mount.actions.begin(), mount.actions.end(), name) == mount.actions.end())
                return tx.error = DOMIRO_FRAME_ACTION_DENIED;
            if (mount.staged.size() >= DOMIRO_FRAME_MAX_ACTION_REQUESTS || request->arg_count > DOMIRO_FRAME_MAX_ACTION_ARGS)
                return tx.error = DOMIRO_FRAME_CAPACITY;
            try {
                ActionRequest staged{tx.attachment, mount.self, std::string(name), {}};
                if (!decode_fields(request->args, request->arg_count, DOMIRO_FRAME_MAX_ACTION_STRING_BYTES, staged.args))
                    return tx.error = DOMIRO_FRAME_INVALID_ARGUMENT;
                mount.staged.push_back(std::move(staged));
            } catch (...) {
                return tx.error = DOMIRO_FRAME_CAPACITY;
            }
            return ok;
        }
    };

    explicit Impl(double dt) : id(next_scene_id()), fixed_dt(dt) {}

    const Slot* lookup(DomiroFrameHandle handle) const noexcept {
        if (handle.scene != id || handle.slot == 0 || handle.slot > slots.size()) return nullptr;
        const auto& slot = slots[handle.slot - 1];
        return slot.alive && slot.generation == handle.generation ? &slot : nullptr;
    }
    DomiroFrameObservation observe(DomiroFrameHandle handle) const noexcept {
        if (const auto* slot = lookup(handle); slot && slot->sample_present) return {handle, slot->position, 1};
        return {handle, {}, 0};
    }

    const uint64_t id;
    const double fixed_dt;
    uint64_t tick = 0;
    uint64_t last_attachment = 0;
    std::vector<Slot> slots;
    std::map<Attachment, std::unique_ptr<Mount>> mounts;
    std::vector<ActionRequest> pending;
    std::size_t tick_action_limit = 0;
    PropertyApi property_api;
    QueryApi query_api;
    PublishValidator publish_validator;
    std::vector<Publication> published;
    std::size_t tick_publication_limit = 0;
};

Scene::Scene(double fixed_dt_seconds) {
    if (!std::isfinite(fixed_dt_seconds) || fixed_dt_seconds <= 0) {
        throw std::invalid_argument("fixed dt must be finite and positive");
    }
    impl_ = std::make_unique<Impl>(fixed_dt_seconds);
}

Scene::~Scene() = default;

DomiroFrameHandle Scene::add_model(DomiroFrameVec3 position) {
    if (!finite(position)) throw std::invalid_argument("model position must be finite");
    for (std::size_t i = 0; i < impl_->slots.size(); ++i) {
        auto& slot = impl_->slots[i];
        if (!slot.alive && slot.generation != std::numeric_limits<uint32_t>::max()) {
            slot = {position, slot.generation + 1, true, 0};
            return {impl_->id, static_cast<uint32_t>(i + 1), slot.generation};
        }
    }
    if (impl_->slots.size() == std::numeric_limits<uint32_t>::max()) {
        throw std::overflow_error("native frame model slots exhausted");
    }
    impl_->slots.push_back({position});
    return {impl_->id, static_cast<uint32_t>(impl_->slots.size()), 1};
}

bool Scene::remove_model(DomiroFrameHandle model) {
    if (!impl_->lookup(model)) return false;
    impl_->slots[model.slot - 1].alive = false;
    for (auto it = impl_->mounts.begin(); it != impl_->mounts.end();) {
        if (same(it->second->self, model)) {
            detach((it++)->first);
        } else ++it;
    }
    return true;
}

std::optional<DomiroFrameVec3> Scene::position(DomiroFrameHandle model) const {
    if (const auto* slot = impl_->lookup(model); slot && slot->sample_present) return slot->position;
    return std::nullopt;
}

uint64_t Scene::identity() const noexcept { return impl_->id; }

bool Scene::observe_external(DomiroFrameHandle model, std::optional<DomiroFrameVec3> sample) {
    const auto* live = impl_->lookup(model);
    if (!live || (sample && !finite(*sample))) return false;
    if (!live->external) {
        for (const auto& entry : impl_->mounts) {
            const auto& mount = entry.second;
            if (mount->self_access == SelfAccess::write && same(mount->self, model)) return false;
            for (const auto& ref : mount->refs) {
                if (ref.writable && same(ref.handle, model)) return false;
            }
        }
    }
    auto& slot = impl_->slots[model.slot - 1];
    slot.external = true;
    slot.sample_present = sample.has_value();
    if (sample) slot.position = *sample;
    return true;
}

Attachment Scene::attach(Module module, DomiroFrameHandle self, std::vector<Ref> refs,
                         std::vector<std::string> actions, PropertyGrants properties, CapabilityGrants capabilities,
                         SelfAccess self_access) {
    const bool controller = self_access == SelfAccess::none;
    const auto* owner = impl_->lookup(self);
    if (!module || refs.size() > DOMIRO_FRAME_MAX_REFS ||
        (controller ? (!same(self, {}) || !refs.empty()) :
                       (!owner || (owner->external && self_access == SelfAccess::write)))) {
        throw std::invalid_argument("invalid native frame module, self, or reference count");
    }
    if (properties.access.size() > DOMIRO_FRAME_MAX_PROPERTIES ||
        (!properties.access.empty() && (properties.program.empty() ||
         module->api.abi_version < DOMIRO_FRAME_PROPERTY_ABI_VERSION)) ||
        std::any_of(properties.access.begin(), properties.access.end(), [](uint32_t access) {
            return access < DOMIRO_FRAME_PROPERTY_READ || access > DOMIRO_FRAME_PROPERTY_READ_WRITE;
        })) {
        throw std::invalid_argument("invalid native frame property grants or module lacks property ABI");
    }
    const bool publishes = !capabilities.publish_types.empty();
    const bool has_capabilities = self_access != SelfAccess::write || capabilities.declared || publishes || capabilities.receives_events ||
        !capabilities.projection.empty() || !capabilities.ui_text.empty();
    if (has_capabilities && (properties.program.empty() || module->api.abi_version < DOMIRO_FRAME_ABI_VERSION))
        throw std::invalid_argument("native frame module lacks capability ABI or program identity");
    if (publishes && impl_->tick_publication_limit == maxPendingPublications)
        throw std::invalid_argument("too many native publisher mounts");
    for (std::size_t i = 0; i < refs.size(); ++i) {
        const auto& ref = refs[i];
        const auto* target = impl_->lookup(ref.handle);
        if (ref.name.empty() || ref.name.size() > 128 || ref.name.find('\0') != std::string::npos ||
            !target || (target->external && ref.writable)) {
            throw std::invalid_argument("invalid native frame reference: " + ref.name);
        }
        for (std::size_t k = 0; k < i; ++k) {
            if (refs[k].name == ref.name) throw std::invalid_argument("duplicate native frame reference: " + ref.name);
        }
    }
    if (impl_->last_attachment == std::numeric_limits<uint64_t>::max()) {
        throw std::overflow_error("native frame attachment IDs exhausted");
    }
    if (!actions.empty() && impl_->tick_action_limit == maxPendingActions)
        throw std::invalid_argument("too many native action mounts");
    auto mount = std::make_unique<Impl::Mount>(std::move(module), self, std::move(refs), std::move(actions));
    mount->self_access = self_access;
    const auto attachment = static_cast<Attachment>(impl_->last_attachment + 1);
    mount->program = std::move(properties.program);
    mount->capabilities = std::move(capabilities);
    if (publishes) mount->publications.reserve(DOMIRO_FRAME_MAX_EVENTS);
    mount->properties.reserve(properties.access.size());
    std::size_t writable = 0;
    for (const auto access : properties.access) {
        const auto ordinal = static_cast<uint32_t>(mount->properties.size());
        mount->properties.push_back({{impl_->id, static_cast<uint64_t>(attachment), ordinal}, access});
        if (access & DOMIRO_FRAME_PROPERTY_WRITE) ++writable;
    }
    mount->property_writes.reserve(writable);
    std::array<DomiroFrameBinding, DOMIRO_FRAME_MAX_REFS> bindings;
    for (std::size_t i = 0; i < mount->refs.size(); ++i) {
        const auto& ref = mount->refs[i];
        bindings[i] = {ref.name.c_str(), ref.handle, ref.writable ? 1U : 0U};
    }
    const DomiroFrameCreate input{self, controller ? nullptr : bindings.data(), static_cast<uint32_t>(mount->refs.size())};
    DomiroFrameResult result;
    try { result = mount->module->api.create(&input, &mount->state); }
    catch (...) { throw std::runtime_error("native frame create crossed the C ABI with an exception"); }
    if (result != ok) throw std::runtime_error("native frame create rejected binding: " + std::to_string(result));
    mount->created = true;
    ++impl_->last_attachment;
    const bool requests = !mount->actions.empty();
    impl_->mounts.emplace(attachment, std::move(mount));
    if (requests) impl_->tick_action_limit += DOMIRO_FRAME_MAX_ACTION_REQUESTS;
    if (publishes) impl_->tick_publication_limit += DOMIRO_FRAME_MAX_EVENTS;
    return attachment;
}

bool Scene::detach(Attachment attachment) {
    const auto it = impl_->mounts.find(attachment);
    if (it == impl_->mounts.end()) return false;
    if (!it->second->actions.empty()) impl_->tick_action_limit -= DOMIRO_FRAME_MAX_ACTION_REQUESTS;
    auto& queue = impl_->pending;
    queue.erase(std::remove_if(queue.begin(), queue.end(), [attachment](const auto& request) {
        return request.attachment == attachment;
    }), queue.end());
    if (!it->second->capabilities.publish_types.empty()) impl_->tick_publication_limit -= DOMIRO_FRAME_MAX_EVENTS;
    auto& published = impl_->published;
    published.erase(std::remove_if(published.begin(), published.end(), [attachment](const auto& publication) {
        return publication.attachment == attachment;
    }), published.end());
    impl_->mounts.erase(it);
    return true;
}

bool Scene::can_step() const noexcept {
    return impl_->tick_action_limit <= maxPendingActions - impl_->pending.size() &&
           impl_->tick_publication_limit <= maxPendingPublications - impl_->published.size();
}

std::vector<ActionRequest> Scene::take_actions() {
    std::vector<ActionRequest> out;
    out.swap(impl_->pending);
    return out;
}

void Scene::discard_actions() noexcept { impl_->pending.clear(); }

std::optional<DomiroFrameResult> Scene::last_result(Attachment attachment) const {
    const auto it = impl_->mounts.find(attachment);
    return it == impl_->mounts.end() ? std::nullopt : it->second->last;
}

void Scene::set_property_api(PropertyApi api) { impl_->property_api = std::move(api); }

void Scene::set_query_api(QueryApi api) { impl_->query_api = std::move(api); }
void Scene::set_publish_validator(PublishValidator validator) { impl_->publish_validator = std::move(validator); }

bool Scene::enqueue(Attachment attachment, FrameEvent event) {
    const auto it = impl_->mounts.find(attachment);
    if (it == impl_->mounts.end() || !it->second->capabilities.receives_events ||
        event.type.size() > DOMIRO_FRAME_MAX_ACTION_NAME_BYTES ||
        !action_text(text_view(event.type), DOMIRO_FRAME_MAX_ACTION_NAME_BYTES, true) ||
        event.fields.size() > DOMIRO_FRAME_MAX_EVENT_FIELDS) return false;
    auto& inbox = it->second->inbox;
    if (inbox.size() == DOMIRO_FRAME_MAX_EVENTS) return false;
    for (std::size_t i = 0; i < event.fields.size(); ++i) {
        if (!event_field(event.fields[i])) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (event.fields[j].key == event.fields[i].key) return false;
    }
    inbox.push_back(std::move(event));
    return true;
}

std::vector<Publication> Scene::take_publications() {
    std::vector<Publication> out;
    out.swap(impl_->published);
    return out;
}
void Scene::discard_publications() noexcept { impl_->published.clear(); }

StepSummary Scene::fixed_step() {
    if (!can_step()) throw std::logic_error("native output queues must be drained before advancing");
    if (impl_->tick_action_limit) impl_->pending.reserve(impl_->pending.size() + impl_->tick_action_limit);
    if (impl_->tick_publication_limit) impl_->published.reserve(impl_->published.size() + impl_->tick_publication_limit);
    if (impl_->tick == std::numeric_limits<uint64_t>::max()) {
        throw std::overflow_error("native frame tick exhausted");
    }
    StepSummary summary{++impl_->tick, impl_->mounts.size(), 0, 0};
    std::array<DomiroFrameObservation, DOMIRO_FRAME_MAX_REFS> observations;
    std::array<DomiroFrameEvent, DOMIRO_FRAME_MAX_EVENTS> events;
    std::array<std::array<DomiroFrameActionArg, DOMIRO_FRAME_MAX_EVENT_FIELDS>, DOMIRO_FRAME_MAX_EVENTS> fields;
    for (const auto& entry : impl_->mounts) {
        auto& mount = *entry.second;
        mount.count = 0;
        mount.staged.clear();
        mount.property_writes.clear();
        for (std::size_t i = 0; i < mount.refs.size(); ++i) {
            observations[i] = impl_->observe(mount.refs[i].handle);
        }
        for (std::size_t i = 0; i < mount.inbox.size(); ++i) {
            const auto& event = mount.inbox[i];
            for (std::size_t j = 0; j < event.fields.size(); ++j) fields[i][j] = abi_field(event.fields[j]);
            events[i] = {text_view(event.type), event.fields.empty() ? nullptr : fields[i].data(),
                         static_cast<uint32_t>(event.fields.size())};
        }
        Impl::Transaction tx{*impl_, mount, entry.first};
        const DomiroFrameStep frame{summary.tick, impl_->fixed_dt, impl_->observe(mount.self),
            mount.self_access == SelfAccess::none ? nullptr : observations.data(),
            static_cast<uint32_t>(mount.refs.size()), tx.context,
            Impl::Transaction::stage, Impl::Transaction::stage_action,
            mount.properties.empty() ? nullptr : mount.properties.data(),
            static_cast<uint32_t>(mount.properties.size()),
            Impl::Transaction::read_property, Impl::Transaction::stage_property,
            mount.inbox.empty() ? nullptr : events.data(), static_cast<uint32_t>(mount.inbox.size()),
            Impl::Transaction::project, Impl::Transaction::ui_text, Impl::Transaction::publish};
        const auto previous = std::exchange(Impl::Transaction::active, &tx);
        try {
            mount.last = tx.context ? mount.module->api.fixed_update(mount.state, &frame) : DOMIRO_FRAME_CALLBACK_FAILED;
        } catch (...) { mount.last = DOMIRO_FRAME_CALLBACK_FAILED; }
        Impl::Transaction::active = previous;
        mount.inbox.clear();
        if (tx.error != ok) mount.last = tx.error;
        if (mount.last != ok) {
            ++summary.rejected;
            mount.count = 0;
        }
        for (uint32_t i = 0; i < mount.count; ++i) {
            ++impl_->slots[mount.writes[i].handle.slot - 1].writers;
        }
    }
    for (const auto& entry : impl_->mounts) {
        auto& mount = *entry.second;
        bool conflict = false;
        for (uint32_t i = 0; i < mount.count; ++i) {
            if (impl_->slots[mount.writes[i].handle.slot - 1].writers > 1) conflict = true;
        }
        if (conflict) {
            mount.last = DOMIRO_FRAME_WRITE_CONFLICT;
            ++summary.rejected;
        }
    }
    for (const auto& entry : impl_->mounts) {
        auto& mount = *entry.second;
        // Keep the legacy partial-success behavior for position-only batches.
        if (mount.last == ok && (!summary.rejected ||
                (mount.property_writes.empty() && mount.publications.empty()))) {
            for (uint32_t i = 0; i < mount.count; ++i) {
                const auto& write = mount.writes[i];
                impl_->slots[write.handle.slot - 1].position = write.position;
            }
            summary.writes_committed += mount.count;
        }
        if (!summary.rejected) {
            for (const auto& write : mount.property_writes)
                impl_->property_api.commit(mount.program, write.ordinal, write.value);
            for (auto& request : mount.staged) impl_->pending.push_back(std::move(request));
            for (auto& publication : mount.publications) impl_->published.push_back(std::move(publication));
        }
        mount.property_writes.clear();
        mount.staged.clear();
        mount.publications.clear();
        for (uint32_t i = 0; i < mount.count; ++i) {
            impl_->slots[mount.writes[i].handle.slot - 1].writers = 0;
        }
    }
    return summary;
}
} // namespace domiro::native_frame
