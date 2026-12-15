#pragma once

#include "render.hpp"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace domiro {

enum class RenderBackend { Auto, Vulkan, OpenGL };

const char* render_backend_name(RenderBackend backend);
RenderBackend parse_render_backend(std::string_view name);

struct RenderDevice {
    RenderBackend backend = RenderBackend::Auto;
    std::string vendor, renderer, version;
    bool known_software = false;
    std::string driver_interface;
    // Stable diagnostic code; empty when the requested backend was selected.
    std::string fallback_reason;
};

std::string format_render_device(const RenderDevice& device);

enum class TextureFilter { Nearest, Linear, LinearMipmap };

// Called on the rendering thread; the context must outlive the session.
struct RenderReadbackObserver {
    void* context = nullptr;
    void (*notify)(void*, bool begin) noexcept = nullptr;
};

class ScopedRenderReadback {
public:
    explicit ScopedRenderReadback(RenderReadbackObserver observer) noexcept : observer_(observer) {
        if (observer_.notify) observer_.notify(observer_.context, true);
    }
    ~ScopedRenderReadback() {
        if (observer_.notify) observer_.notify(observer_.context, false);
    }
    ScopedRenderReadback(const ScopedRenderReadback&) = delete;
    ScopedRenderReadback& operator=(const ScopedRenderReadback&) = delete;

private:
    RenderReadbackObserver observer_;
};

struct CameraTextureFrames;
struct TextureResidencyFrame;
struct CanvasRgbaFrame;
using WebTextureFrames = std::vector<std::shared_ptr<const CanvasRgbaFrame>>;
struct ViewportLayers;
struct RenderOptions {
    bool allow_software = false;
    // Trusted local GLSL only: executed by the graphics driver with no sandbox
    // or execution deadline. Never forward automatically from project/remote inputs.
    std::filesystem::path vertex_shader, fragment_shader;
    // 1 (off), 2, 4 or 8. Exact counts must be supported by the driver;
    // multisample color/depth plus resolve may request at most 256 MiB.
    int msaa_samples = 1;
    // Scene base textures (sRGB) and lightmaps (linear). LinearMipmap
    // uses bilinear magnification and trilinear minification.
    TextureFilter texture_filter = TextureFilter::Nearest;
    bool temporal_aa = false;
    bool directional_shadows = false;
    bool agx = false;
    RenderBackend backend = RenderBackend::Auto;
    // Accepted only with an explicit Vulkan request. Auto never tries software Vulkan.
    bool allow_software_vulkan = false;
    RenderReadbackObserver readback_observer{};
    // Internal neutral-dispatch bindings; never set from author data.
    const CameraTextureFrames* camera_texture_frames = nullptr;
    bool camera_texture_capture = false;
    TextureResidencyFrame* texture_residency = nullptr;
    bool author_linear_capture = false; // Native Vulkan bake tool only; never part of packed options.
    // Retained by the render owner, updated only between submissions.
    const WebTextureFrames* web_texture_frames = nullptr;
    const ViewportLayers* viewport_layers = nullptr;
};

enum class VulkanUnavailableReason { Platform, NoHardware, Capability };

// Backend admission only. Never use for input errors, unfinished features,
// unexpected initialization failures or errors after successful admission.
class VulkanUnavailable final : public std::runtime_error {
public:
    VulkanUnavailable(VulkanUnavailableReason why, const std::string& detail)
        : std::runtime_error(detail), reason(why) {}
    const VulkanUnavailableReason reason;
};

struct RenderScene;
RenderDevice query_render_device(const RenderOptions& options = {});
Frame render_gpu(const std::vector<Triangle>& triangles, int width, int height,
                 const RenderOptions& options, RenderDevice* actual = nullptr);
Frame render_gpu(const std::vector<Triangle>& triangles, int width, int height,
                 const RenderOptions& options, const Camera& camera, RenderDevice* actual = nullptr);
Frame render_gpu(const RenderScene& scene, int width, int height,
                 const RenderOptions& options, const Camera& camera, RenderDevice* actual = nullptr);

struct RenderSessionStats {
    std::uint64_t context_creations = 0, program_links = 0, framebuffer_reallocations = 0;
    std::uint64_t texture_uploads = 0, vertex_buffer_reallocations = 0, frames_rendered = 0;
    std::uint64_t texture_mipmap_generations = 0, sampler_creations = 0;
    // Main scene stream submissions (including initial storage) and successful
    // frames projected from world coordinates in the vertex shader.
    std::uint64_t scene_uv_uploads = 0, scene_pose_uploads = 0, scene_gpu_projection_frames = 0;
    // Current physical mip payload and cumulative transitions on the main backend.
    // Not driver memory estimates; each retained level is counted exactly once.
    std::uint64_t resident_texture_backings = 0, resident_texture_bytes = 0;
    std::uint64_t resident_texture_changes = 0, resident_texture_uploaded_bytes = 0;
    std::uint64_t opaque_surface_allocations = 0, opaque_surface_captures = 0, opaque_surface_backings = 0;
    std::uint64_t room_reflection_uploads = 0;
    // Separate producer cache, with one union plan for all camera feeds.
    std::uint64_t capture_resident_texture_backings = 0, capture_resident_texture_bytes = 0;
    std::uint64_t capture_resident_texture_changes = 0, capture_resident_texture_uploaded_bytes = 0;
};

struct RenderRect { int x, y, width, height; };

// Keep scene alive at a stable address. Geometry (including both UV channels),
// lights and materials are live. Notify the session after changing texture
// contents, size, or indices.
// Create, render, and destroy on the same thread. No CPU fallback.
class RenderSession {
public:
    explicit RenderSession(const RenderScene& scene, const RenderOptions& options = {});
    RenderSession(RenderScene&&, const RenderOptions& = {}) = delete;
    // Retains the flat triangle stream at a stable address, allowing vertices
    // to change in-place. auto_frame uses the legacy fit instead of Camera.
    RenderSession(const std::vector<Triangle>& triangles, const RenderOptions& options, bool auto_frame);
    RenderSession(std::vector<Triangle>&&, const RenderOptions&, bool) = delete;
    ~RenderSession();
    RenderSession(const RenderSession&) = delete;
    RenderSession& operator=(const RenderSession&) = delete;

    Frame render(int width, int height, const Camera& camera);
    // Read immediately after render, before mutating the scene. Top-down, zero
    // for no surviving fragment and otherwise the triangle index plus one.
    // Normally unjittered single-sample ownership. With visible alpha-to-coverage
    // materials, use the nearest covered owner from the appearance pass samples.
    void read_mask_pick(std::vector<std::uint32_t>& owners);
    // Explicit offline render: fresh deterministic subpixel accumulation when
    // enabled. Does not seed the next interactive frame's history.
    Frame render_final(int width, int height, const Camera& camera);
    // Schedule more paced renders while temporal AA or texture residency converges.
    bool temporal_pending() const;
    // For explicit scene/camera cuts not represented by a changed input value.
    void reset_temporal_history();
    void invalidate_textures();
    const RenderDevice& device() const;
    const RenderSessionStats& stats() const;

    // Retain the matching presentation outside this area. Only for local
    // shading with at most two pixels of depth sampling around each fragment.
    Frame render_patch(int width, int height, const Camera& camera, RenderRect region);
#ifdef _WIN32
    Frame render_region(int width, int height, const Camera& camera, RenderRect region);
    void read_alpha(RenderRect region, std::vector<std::uint8_t>& alpha);
    void read_mask_pick_region(RenderRect region, std::vector<std::uint32_t>& owners);
#endif

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace domiro
