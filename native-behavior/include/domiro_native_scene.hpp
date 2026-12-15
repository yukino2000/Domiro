#ifndef DOMIRO_NATIVE_SCENE_HPP
#define DOMIRO_NATIVE_SCENE_HPP

#include "domiro_frame_behavior.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include <string_view>

namespace domiro::native_frame {

namespace detail { struct LoadedModule; }
using Module = std::shared_ptr<const detail::LoadedModule>;
using VerifyImage = std::function<bool(const std::filesystem::path&, const unsigned char*, std::size_t)>;

// Only call for an actual declared module; a Scene without modules never loads code.
// The host must check its grant before calling, and verify the manifest's declared
// path and digest against the supplied path/bytes. Verifier bytes are borrowed.
// Throws on denial, path/image/load errors, or incompatible ABI. Native modules
// (including their native dependencies) execute with the user's privileges, not in a sandbox.
Module load_module(const std::filesystem::path& absolute_canonical_library, const VerifyImage& verify);

struct Ref {
    std::string name;
    DomiroFrameHandle handle;
    bool writable = false;
};

enum class Attachment : uint64_t {};
enum class SelfAccess { write, read, none };

struct StepSummary {
    uint64_t tick;
    std::size_t callbacks;
    std::size_t rejected;
    std::size_t writes_committed;
};

using ActionValue = std::variant<std::nullptr_t, bool, double, std::string>;
struct ActionArgument { std::string key; ActionValue value; };
struct ActionRequest {
    Attachment attachment;
    DomiroFrameHandle self;
    std::string action;
    std::vector<ActionArgument> args;
};

struct PropertyGrants {
    std::string program;
    std::vector<uint32_t> access; // Manifest order for this program.
};

// Between ticks only. Callbacks may not reenter Scene or change its inventories.
// Validation is side-effect free. Commit must apply the validated value without
// throwing; all validation finishes and the tick is accepted before commit runs.
struct PropertyApi {
    std::function<bool(std::string_view, uint32_t, DomiroFramePropertyValue&)> read;
    std::function<bool(std::string_view, uint32_t, const DomiroFramePropertyValue&)> validate;
    std::function<void(std::string_view, uint32_t, const DomiroFramePropertyValue&)> commit;
};

struct FrameEvent {
    std::string type;
    std::vector<ActionArgument> fields;
};
struct Publication {
    Attachment attachment;
    DomiroFrameHandle self;
    FrameEvent event;
};
struct CapabilityGrants {
    struct Projection { std::string viewport, instance, mesh, joint; };
    struct TextScope { std::string panel, node; };
    std::vector<Projection> projection;
    std::vector<TextScope> ui_text;
    std::vector<std::string> publish_types;
    bool receives_events = false; // Owner has already checked the exact signed routes.
    bool declared = false; // Explicit signed capability object, including empty lists.
};
struct QueryApi {
    std::function<bool(std::string_view, std::string_view, std::string_view, std::string_view,
                       std::string_view, DomiroFrameVec3, DomiroFrameProjection&)> project;
    std::function<bool(std::string_view, uint64_t, uint32_t, std::string_view, std::string_view,
                       std::string_view, uint32_t, bool, uint32_t&)> ui_text;
};
using PublishValidator = std::function<bool(std::string_view, const FrameEvent&)>;

// Single owner thread. Host lifecycle calls belong between fixed steps.
// All callbacks observe pre-step positions. Two valid callbacks targeting the
// same model cause both callbacks' whole batches to be rejected; no last-writer win.
class Scene {
public:
    explicit Scene(double fixed_dt_seconds);
    ~Scene();
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    DomiroFrameHandle add_model(DomiroFrameVec3 position);
    uint64_t identity() const noexcept;
    bool remove_model(DomiroFrameHandle model); // Detaches its callbacks; stale refs stay stale.
    std::optional<DomiroFrameVec3> position(DomiroFrameHandle model) const;
    // Host-only input. A missing sample does not change occurrence identity.
    bool observe_external(DomiroFrameHandle model, std::optional<DomiroFrameVec3> sample);

    // Throws for invalid model/reference bindings, missing module or rejected create.
    // A shared library can serve any number of independent mounts/scenes.
    Attachment attach(Module module, DomiroFrameHandle self, std::vector<Ref> refs = {},
                      std::vector<std::string> actions = {}, PropertyGrants properties = {},
                      CapabilityGrants capabilities = {}, SelfAccess self_access = SelfAccess::write);
    bool detach(Attachment attachment);
    std::optional<DomiroFrameResult> last_result(Attachment attachment) const;
    void set_property_api(PropertyApi api);
    void set_query_api(QueryApi api);
    void set_publish_validator(PublishValidator validator);
    bool enqueue(Attachment attachment, FrameEvent event);
    std::vector<Publication> take_publications();
    void discard_publications() noexcept;
    // A full queue must be drained before another tick is admitted.
    bool can_step() const noexcept;
    StepSummary fixed_step();
    std::vector<ActionRequest> take_actions();
    void discard_actions() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace domiro::native_frame
#endif
