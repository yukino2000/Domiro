#pragma once

#include "behavior_component.h"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace domiro::behavior {
inline constexpr std::size_t model_limit = 64;

struct Model {
    std::string id;
    DomiroJsPosition position;
};
struct Binding {
    std::string model;
    std::string label;
    std::string source;
    std::vector<std::string> refs;
    const DomiroBehaviorTrustedBytecode* trusted_bytecode = nullptr;
    std::vector<std::string> events, actions;
    bool positions_readonly = false;
    bool controller = false;
};
struct Release {
    std::string id;
    std::vector<Model> models;
    std::vector<Binding> bindings;
};

struct CompiledBinding {
    std::string model, label, source_sha256, bytecode_sha256;
    std::vector<std::uint8_t> bytes;
};
const char* buildFingerprint() noexcept;
std::vector<CompiledBinding> compileTrusted(const Release& release);

class ScriptError final : public std::runtime_error {
public:
    ScriptError(DomiroJsStatus status, const DomiroJsError& diagnostic);
    DomiroJsStatus status() const noexcept { return status_; }
    const DomiroJsError& diagnostic() const noexcept { return diagnostic_; }
private:
    DomiroJsStatus status_;
    DomiroJsError diagnostic_;
};

// Caller owns release provenance and authorization. Same-thread lifetime; no
// clock loop, file I/O, IPC or additional VM. A Run keeps only the release ID,
// not the authored positions or source. Re-creating a Run rebinds a release.
class Run final {
public:
    explicit Run(const Release& trusted_release, const DomiroJsSceneApi* scene_api = nullptr);
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;

    const std::string& releaseId() const noexcept { return release_id_; }
    void mountModel(const Model& model, bool controller = false);
    void attachTrusted(const Binding& binding);
    bool unmountModel(std::string_view id);
    void step(double dt);
    bool position(std::string_view id, DomiroJsPosition& out) const;
    bool capturePosition(std::string_view id, DomiroJsPosition position);
    bool seedExternalPosition(std::string_view id, const DomiroJsPosition* position) noexcept;
    bool enqueue(std::string_view model, const char* type, const DomiroJsData& data);
    bool takeEffect(DomiroBehaviorEffect& effect);
    void configureDispatch(DomiroJsBindingFault callback,const char* run_id) noexcept {
        domiro_js_configure_dispatch(host_.get(),callback,run_id);
    }
    std::vector<Model> snapshot() const;
private:
    struct Mounted {
        std::string id;
        DomiroJsHandle handle;
        bool controller;
    };
    const Mounted* find(std::string_view id) const noexcept;
    const std::string release_id_;
    std::unique_ptr<DomiroJsHost, decltype(&domiro_js_destroy)> host_;
    std::vector<Mounted> models_;
};

} // namespace domiro::behavior
