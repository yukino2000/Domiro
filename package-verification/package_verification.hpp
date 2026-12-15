#pragma once
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "../runtime-host/vendor/json.hpp"

namespace domiro::package_verification {
enum class EngineCatalogue { ifInstalled, required };
struct WebEngineLease;

struct BehaviorComponent {
    std::filesystem::path path;
    std::string sha256;
    std::size_t maxBytes;
    // Present only for a browser component verified by readWebPackage.
    std::shared_ptr<const WebEngineLease> webEngine{};
};

// Map a verified, pinned image; keep this object alive while using its exports.
// Static inspection never constructs this type.
class LoadedBehaviorComponent {
public:
    explicit LoadedBehaviorComponent(const BehaviorComponent&);
    ~LoadedBehaviorComponent();
    LoadedBehaviorComponent(const LoadedBehaviorComponent&) = delete;
    LoadedBehaviorComponent& operator=(const LoadedBehaviorComponent&) = delete;
    using Symbol = void (*)();
    Symbol symbol(const char* name) const noexcept;
private:
    struct State;
    std::unique_ptr<State> state_;
};

// Verify the fixed adjacent component and return source bytes without running JS.
std::optional<std::string> read(const std::filesystem::path& manifest, std::string_view exactManifestBytes,
                                BehaviorComponent* component = nullptr);

struct WebPackage {
    WebPackage(std::filesystem::path inputRoot, nlohmann::json inputManifest,
               std::map<std::string, std::string> inputFiles, BehaviorComponent inputComponent)
        : root(std::move(inputRoot)), manifest(std::move(inputManifest)), files(std::move(inputFiles)),
          component(std::move(inputComponent)) {}
    const std::filesystem::path root;
    const nlohmann::json manifest;
    // Only these exact package-relative asset names and bytes may be served.
    const std::map<std::string, std::string> files;
    const BehaviorComponent component;
};
// Managed launches require an independent catalogue beside the installed runner.
// Static inspection and standalone may use the package lock without a catalogue.
// Each webSurfaces row specifies either canvasItem or spatial:true, never both.
// Only the latter may be referenced by inputComponents[].webSurface.
std::optional<WebPackage> readWebPackage(const std::filesystem::path& manifest,
                                         std::string_view exactManifestBytes,
                                         EngineCatalogue catalogue = EngineCatalogue::ifInstalled);

// Validate packed input and property destinations without executing behavior. Spatial web
// pages accept at most one primary input binding; camera postProcess items are reserved
// for rendering. The Player resolves actual texture extents and canvas geometry.
void validateInputComponents(const nlohmann::json& manifest);

// Immutable-by-caller snapshots to parse, never shader paths to reopen.
// A validation-only caller must not pass its snapshots to a driver.
struct ShaderPackage {
    std::string scene;
    std::map<std::string, std::string, std::less<>> programs;
    std::map<std::string, std::string, std::less<>> cameraEffects;
    std::string primaryCamera;
};
std::optional<ShaderPackage> readShaderPackage(const std::filesystem::path& manifest,
                                               std::string_view exactManifestBytes);
// Standalone Renderer: read the adjacent manifest and its snapshots without
// following the manifest leaf. A valid manifest need not declare shaders.
std::optional<ShaderPackage> readShaderPackageFile(const std::filesystem::path& manifest);

struct NativeFrameRef { std::string alias, model; bool writable; };
struct NativeFrameBinding {
    std::string model;
    std::filesystem::path library;
    std::string sha256;
    std::vector<NativeFrameRef> refs;
    // Exact tools from this binding's manifest; empty means no action permission.
    std::vector<std::string> actions;
    // Parsed exclusively from the verified manifest for this module.
    nlohmann::json capabilities = nlohmann::json::object();
    bool publishesEvents = false;
    bool controller = false; // model is the canonical program ID for a controller.
};
// Static validation never maps executable images. Before use, verify the
// loader's pinned image bytes again with verifyNativeFrameImage.
std::vector<NativeFrameBinding> readNativeFrame(const std::filesystem::path& manifest,
                                               std::string_view exactManifestBytes);
bool verifyNativeFrameImage(const NativeFrameBinding&, const std::filesystem::path& path,
                            const unsigned char* bytes, std::size_t size);
}
