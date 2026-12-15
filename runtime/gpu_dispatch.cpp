// SPDX-License-Identifier: MIT
#include "camera.hpp"
#include "gpu.hpp"
#include "gpu_selection.hpp"
#include "scene.hpp"
#include "scene_camera_texture.hpp"
#include "scene_texture_residency.hpp"
#include "scene_stencil.hpp"

#ifdef DOMIRO_RENDER_OPENGL
#include "gpu_gl.hpp"
#endif
#ifdef DOMIRO_RENDER_VULKAN
#include "gpu_vulkan.hpp"
#endif

#include <bitset>
#include <thread>
#include <utility>

namespace domiro {
namespace {
using detail::select_backend;

void validate_options(const RenderOptions& options) {
    render_backend_name(options.backend);
    if (options.allow_software_vulkan && options.backend != RenderBackend::Vulkan)
        throw std::invalid_argument("software Vulkan requires explicit --gpu-backend vulkan");
    if (options.allow_software && options.backend == RenderBackend::Vulkan)
        throw std::invalid_argument("--allow-software-gl is not valid with --gpu-backend vulkan");
    switch (options.msaa_samples) {
    case 1: case 2: case 4: case 8: break;
    default: throw std::invalid_argument("GPU MSAA requires 1 (off), 2, 4 or 8 samples");
    }
    switch (options.texture_filter) {
    case TextureFilter::Nearest: case TextureFilter::Linear: case TextureFilter::LinearMipmap: break;
    default: throw std::invalid_argument("unknown GPU texture filter");
    }
    if (options.vertex_shader.empty() != options.fragment_shader.empty())
        throw std::invalid_argument("trusted shaders must be supplied as a pair");
    if (!options.vertex_shader.empty() && options.backend != RenderBackend::OpenGL)
        throw std::invalid_argument("trusted GLSL requires explicit --gpu-backend opengl");
}

void require_flat_options(const RenderOptions& options) {
    if (options.temporal_aa || options.agx || options.directional_shadows || options.texture_filter != TextureFilter::Nearest)
        throw std::invalid_argument("requested GPU effects require a lit scene");
}

[[maybe_unused]] VulkanUnavailable vulkan_not_built() {
    return {VulkanUnavailableReason::Platform, "Vulkan is not built into this renderer"};
}

[[maybe_unused, noreturn]] void gl_not_built() { throw std::runtime_error("OpenGL is not built into this renderer"); }

[[maybe_unused]] void require_device(const RenderDevice& device, RenderBackend backend, bool allow_software) {
    if (device.backend != backend) throw std::logic_error("GPU backend reported an inconsistent device");
    if (device.known_software && !allow_software) {
        if (backend == RenderBackend::OpenGL)
            throw std::runtime_error("OpenGL driver is software (" + device.renderer +
                                     "); use --allow-software-gl only for intentional software GL");
        throw std::logic_error("Vulkan selected software without explicit opt-in");
    }
}

std::string diagnostic_value(std::string value) {
    // Driver-reported fields must not break the line-oriented diagnostic format.
    for (auto& c : value) if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    return value;
}

} // namespace

const char* render_backend_name(RenderBackend backend) {
    switch (backend) {
    case RenderBackend::Auto: return "auto";
    case RenderBackend::Vulkan: return "vulkan";
    case RenderBackend::OpenGL: return "opengl";
    }
    throw std::invalid_argument("unknown GPU backend");
}

RenderBackend parse_render_backend(std::string_view name) {
    if (name == "auto") return RenderBackend::Auto;
    if (name == "vulkan") return RenderBackend::Vulkan;
    if (name == "opengl") return RenderBackend::OpenGL;
    throw std::invalid_argument("GPU backend must be auto, vulkan or opengl");
}

std::string format_render_device(const RenderDevice& device) {
    return std::string("backend=") + render_backend_name(device.backend) +
           "\ninterface=" + diagnostic_value(device.driver_interface) + "\nvendor=" + diagnostic_value(device.vendor) +
           "\nrenderer=" + diagnostic_value(device.renderer) + "\nversion=" + diagnostic_value(device.version) +
           "\nknown_software=" + (device.known_software ? "yes" : "no") +
           "\nfallback_reason=" + device.fallback_reason + '\n';
}

RenderDevice query_render_device(const RenderOptions& options) {
    validate_options(options);
    return select_backend(options.backend, [&]() -> RenderDevice {
#ifdef DOMIRO_RENDER_VULKAN
        auto device = query_vulkan_device(options);
        require_device(device, RenderBackend::Vulkan, options.allow_software_vulkan);
        return device;
#else
        throw vulkan_not_built();
#endif
    }, [&]([[maybe_unused]] const char* reason) -> RenderDevice {
#ifdef DOMIRO_RENDER_OPENGL
        auto device = query_gl_device();
        require_device(device, RenderBackend::OpenGL, options.allow_software);
        device.fallback_reason = reason;
        return device;
#else
        gl_not_built();
#endif
    });
}

struct RenderSession::Impl {
    const std::thread::id owner = std::this_thread::get_id();
    RenderDevice device;
    const RenderScene* camera_scene = nullptr;
    RenderOptions camera_options{};
    std::unique_ptr<CameraTextureFrames> camera_frames;
    std::unique_ptr<Impl> camera_producer;
    std::unique_ptr<TextureResidencyFrame> residency;
    std::vector<CameraView> capture_views;
    mutable RenderSessionStats combined_stats;
#ifdef DOMIRO_RENDER_VULKAN
    std::unique_ptr<VulkanRenderSession> vulkan;
#endif
#ifdef DOMIRO_RENDER_OPENGL
    std::unique_ptr<GlRenderSession> gl;
#endif

    template<class... Args>
    void initialize(const RenderOptions& options, [[maybe_unused]] const Args&... args) {
        device = select_backend(options.backend, [&]() -> RenderDevice {
#ifdef DOMIRO_RENDER_VULKAN
            auto session = std::make_unique<VulkanRenderSession>(args...);
            auto info = session->device();
            require_device(info, RenderBackend::Vulkan, options.allow_software_vulkan);
            vulkan = std::move(session);
            return info;
#else
            throw vulkan_not_built();
#endif
        }, [&]([[maybe_unused]] const char* reason) -> RenderDevice {
#ifdef DOMIRO_RENDER_OPENGL
            auto session = std::make_unique<GlRenderSession>(args...);
            auto info = session->device();
            require_device(info, RenderBackend::OpenGL, options.allow_software);
            info.fallback_reason = reason;
            gl = std::move(session);
            return info;
#else
            gl_not_built();
#endif
        });
    }

    void check_thread() const {
        if (owner != std::this_thread::get_id()) throw std::logic_error("GPU render session called from a foreign thread");
    }

    template<class R, class F>
    R call([[maybe_unused]] F&& f) const {
        check_thread();
#ifdef DOMIRO_RENDER_VULKAN
        if (vulkan) return f(*vulkan);
#endif
#ifdef DOMIRO_RENDER_OPENGL
        if (gl) return f(*gl);
#endif
        throw std::logic_error("GPU render session has no initialized backend");
    }
#ifdef _WIN32
    template<class R, class F>
    R call_region([[maybe_unused]] F&& f) {
        check_thread();
#ifdef DOMIRO_RENDER_VULKAN
        if (vulkan) return f(*vulkan);
#endif
        throw std::runtime_error("regional frame readback requires Vulkan");
    }
#endif
    const WebTextureFrames* web = nullptr;
    WebTextureFrames previousWeb;
    void prepare_views(int width,int height,const Camera& camera) {
        if (web && previousWeb != *web) {
            check_thread();
            call<void>([](auto& backend) { backend.reset_temporal_history(); });
            previousWeb = *web;
        }
        if (!residency && !camera_frames) return;
        check_thread();
        if (residency) {
            const CameraView view(camera,{width,height});
            if (residency->advance(&view,1,false))
                call<void>([](auto& backend) { backend.reset_temporal_history(); });
        }
        if (!camera_frames) return;
        if (!camera_producer) {
            auto producer = std::make_unique<Impl>();
            camera_options.backend = device.backend;
            camera_options.camera_texture_frames = nullptr;
            camera_options.camera_texture_capture = true;
            camera_options.readback_observer = {};
            // A scratch view can render multiple cameras in sequence. Do not
            // reuse the color viewport's or another camera's temporal history.
            camera_options.temporal_aa = false;
            if (residency) {
                producer->residency=std::make_unique<TextureResidencyFrame>(*camera_scene);
                camera_options.texture_residency=producer->residency.get();
            }
            producer->initialize(camera_options,*camera_scene,camera_options);
            camera_producer=std::move(producer);
        }
        if (auto& plan=camera_producer->residency) {
            capture_views.clear();
            for (const auto& capture:camera_scene->camera_textures) {
                const auto& texture=camera_scene->textures[capture.slot];
                capture_views.emplace_back(capture.camera,Viewport{texture.width,texture.height});
            }
            plan->advance(capture_views.data(),capture_views.size(),true);
        }
        bool changed = false;
        for (std::size_t i=0; i<camera_scene->camera_textures.size(); ++i) {
            const auto& capture=camera_scene->camera_textures[i];
            const auto& texture=camera_scene->textures[capture.slot];
            auto frame=camera_producer->call<Frame>([&](auto& backend) {
                if (texture.width <= 0 || texture.height <= 0) throw std::invalid_argument("invalid camera texture extent");
                return backend.render(texture.width,texture.height,capture.camera);
            });
            changed |= camera_frames->publish(i,std::move(frame));
        }
        if (changed)
            call<void>([](auto& backend) { backend.reset_temporal_history(); });
    }
};

RenderSession::RenderSession([[maybe_unused]] const RenderScene& scene, const RenderOptions& options) {
    validate_options(options);
    scene_stencil::validate(scene);
    scene_stencil::validate_quality(scene_stencil::enabled(scene),options.msaa_samples,options.temporal_aa,options.directional_shadows);
    validate_fragment_depth_scene(scene,options.temporal_aa);
    validate_spatial_color_scene(scene,options.msaa_samples,options.temporal_aa);
    scene_stencil::validate_occlusion(scene);
    scene_stencil::validate_occlusion_quality(scene,options.temporal_aa);
    if (options.temporal_aa && std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
        return m.shader && m.shader->code && m.shader->code->reads_normal_roughness();
    })) throw std::invalid_argument("spatial normal/roughness texture does not support temporal AA");
    if (!options.vertex_shader.empty()) throw std::invalid_argument("lit scenes do not accept custom shaders");
    auto impl = std::make_unique<Impl>();
    auto bound_options = options;
    bound_options.texture_residency=nullptr;
    if (options.temporal_aa) impl->web = options.web_texture_frames;
    if (has_camera_resident_textures(scene)) {
        impl->residency=std::make_unique<TextureResidencyFrame>(scene);
        bound_options.texture_residency=impl->residency.get();
    }
    bool camera_effects = false;
    if (!scene.camera_textures.empty()) {
        impl->camera_scene = &scene;
        if (scene.camera_textures.size()>max_camera_textures) throw std::invalid_argument("too many camera textures");
        impl->camera_options = options;
        impl->camera_frames = std::make_unique<CameraTextureFrames>();
        std::bitset<max_scene_textures> occupied;
        std::size_t pixels = 0;
        for (const auto& capture : scene.camera_textures) {
            if (capture.slot>=scene.textures.size() || capture.slot>=occupied.size() || occupied.test(capture.slot) ||
                !scene.textures[capture.slot].camera_capture)
                throw std::invalid_argument("invalid camera texture slot");
            const auto& texture = scene.textures[capture.slot];
            if (texture.width<=0 || texture.height<=0 || texture.width>max_camera_texture_extent ||
                texture.height>max_camera_texture_extent ||
                (pixels += std::size_t(texture.width)*texture.height)>max_camera_texture_pixels)
                throw std::invalid_argument("invalid camera texture extent or pixel budget");
            camera_effects |= capture.camera.ambient.has_value() || capture.camera.exposure != 1;
            occupied.set(capture.slot);
            impl->camera_frames->slots.push_back({capture.slot});
        }
        bound_options.camera_texture_frames = impl->camera_frames.get();
    }
    if (camera_effects && options.backend == RenderBackend::OpenGL)
        throw std::invalid_argument("camera texture exposure and ambient environment require Vulkan");
    if (scene.ambient && options.backend == RenderBackend::OpenGL)
        throw std::invalid_argument("ambient environment lighting requires Vulkan; OpenGL is not supported");
    const auto shadow_receiver = has_shadow_composite(scene);
    if (shadow_receiver && options.backend == RenderBackend::OpenGL)
        throw std::invalid_argument("shadow compositing requires Vulkan; OpenGL is not supported");
    const bool skin=has_skin_diffusion(scene);
    if (skin && options.backend==RenderBackend::OpenGL)
        throw std::invalid_argument("spatial skin diffusion requires Vulkan");
    if (!scene.reflection_probes.empty() && options.backend == RenderBackend::OpenGL)
        throw std::invalid_argument("static room reflection probes require Vulkan");
    const bool baked_gi=std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m){return m.baked_diffuse;});
    if (baked_gi && options.backend==RenderBackend::OpenGL)
        throw std::invalid_argument("baked diffuse GI requires Vulkan");
    if (scene.particles.empty() && scene.texture_blits.empty() && !scene.sky && !scene.fog && !scene.ambient &&
        scene.reflection_probes.empty() && !camera_effects && !shadow_receiver && !baked_gi && !skin) {
        impl->initialize(bound_options, scene, bound_options);
    } else {
        if (options.backend == RenderBackend::OpenGL)
            throw std::invalid_argument("particles, texture_blit, sky, and fog shader hosts require Vulkan; OpenGL is not supported");
        auto vulkan = bound_options;
        vulkan.backend = RenderBackend::Vulkan; // Do not silently drop an authored GPU host on fallback.
        impl->initialize(vulkan, scene, vulkan);
    }
    impl_ = std::move(impl);
}

RenderSession::RenderSession(const std::vector<Triangle>& triangles, const RenderOptions& options, bool auto_frame) {
    validate_options(options);
    require_flat_options(options);
    auto impl = std::make_unique<Impl>();
    impl->initialize(options, triangles, options, auto_frame);
    impl_ = std::move(impl);
}

RenderSession::~RenderSession() = default;

const RenderDevice& RenderSession::device() const {
    impl_->check_thread();
    return impl_->device;
}

const RenderSessionStats& RenderSession::stats() const {
    const auto get=[](auto& session) -> const RenderSessionStats& { return session.stats(); };
    const auto& base=impl_->call<const RenderSessionStats&>(get);
    if (!impl_->camera_producer || !impl_->camera_producer->residency) return base;
    const auto& capture=impl_->camera_producer->call<const RenderSessionStats&>(get);
    auto& stats=impl_->combined_stats;
    stats=base;
    stats.capture_resident_texture_backings=capture.resident_texture_backings;
    stats.capture_resident_texture_bytes=capture.resident_texture_bytes;
    stats.capture_resident_texture_changes=capture.resident_texture_changes;
    stats.capture_resident_texture_uploaded_bytes=capture.resident_texture_uploaded_bytes;
    return stats;
}

#ifdef _WIN32
Frame RenderSession::render_region(int width, int height, const Camera& camera, RenderRect region) {
    return impl_->call_region<Frame>([&](auto& session) {
        impl_->prepare_views(width,height,camera);
        return session.render_region(width, height, camera, {region.x, region.y, region.width, region.height});
    });
}
#endif

Frame RenderSession::render_patch(int width, int height, const Camera& camera, RenderRect region) {
    if (impl_->device.backend==RenderBackend::OpenGL && (camera.exposure!=1 || camera.ambient))
        throw std::invalid_argument("camera exposure and ambient environment require Vulkan");
    return impl_->call<Frame>([&](auto& session) {
        impl_->prepare_views(width,height,camera);
        return session.render_patch(width, height, camera, {region.x, region.y, region.width, region.height});
    });
}

#ifdef _WIN32
void RenderSession::read_alpha(RenderRect region, std::vector<std::uint8_t>& alpha) {
    impl_->call_region<void>([&](auto& session) {
        session.read_alpha({region.x, region.y, region.width, region.height}, alpha);
    });
}

void RenderSession::read_mask_pick_region(RenderRect region, std::vector<std::uint32_t>& owners) {
    impl_->call_region<void>([&](auto& session) {
        session.read_mask_pick_region({region.x, region.y, region.width, region.height}, owners);
    });
}
#endif

Frame RenderSession::render(int width, int height, const Camera& camera) {
    if (impl_->device.backend==RenderBackend::OpenGL && (camera.exposure!=1 || camera.ambient))
        throw std::invalid_argument("camera exposure and ambient environment require Vulkan");
    impl_->prepare_views(width,height,camera);
    return impl_->call<Frame>([&](auto& session) { return session.render(width, height, camera); });
}

Frame RenderSession::render_final(int width, int height, const Camera& camera) {
    if (impl_->device.backend==RenderBackend::OpenGL && (camera.exposure!=1 || camera.ambient))
        throw std::invalid_argument("camera exposure and ambient environment require Vulkan");
    impl_->prepare_views(width,height,camera);
    return impl_->call<Frame>([&](auto& session) { return session.render_final(width, height, camera); });
}

void RenderSession::read_mask_pick(std::vector<std::uint32_t>& owners) {
    impl_->call<void>([&](auto& session) { session.read_mask_pick(owners); });
}

bool RenderSession::temporal_pending() const {
    impl_->check_thread();
    if ((impl_->residency && impl_->residency->pending()) ||
        (impl_->camera_producer && impl_->camera_producer->residency && impl_->camera_producer->residency->pending())) return true;
    return impl_->call<bool>([](auto& session) { return session.temporal_pending(); });
}

void RenderSession::reset_temporal_history() {
    impl_->call<void>([](auto& session) { session.reset_temporal_history(); });
    if (impl_->residency) impl_->residency->reset();
}

void RenderSession::invalidate_textures() {
    impl_->call<void>([](auto& session) { session.invalidate_textures(); });
    if (impl_->residency) impl_->residency->reset();
    if (impl_->camera_producer && impl_->camera_producer->residency) {
        impl_->camera_producer->call<void>([](auto& session) { session.invalidate_textures(); });
        impl_->camera_producer->residency->reset();
    }
}

namespace {
Frame render_triangles_gpu(const std::vector<Triangle>& triangles, int width, int height,
                           const RenderOptions& options, const Camera* camera, RenderDevice* actual) {
    if (width < 1 || height < 1 || width > max_extent || height > max_extent ||
        static_cast<std::uint64_t>(width) * height > max_pixels)
        throw std::invalid_argument("invalid frame dimensions");
    const Camera default_camera;
    RenderSession session(triangles, options, camera == nullptr);
    auto frame = session.render_final(width, height, camera ? *camera : default_camera);
    if (actual) *actual = session.device();
    return frame;
}
} // namespace

Frame render_gpu(const std::vector<Triangle>& triangles, int width, int height,
                 const RenderOptions& options, RenderDevice* actual) {
    return render_triangles_gpu(triangles, width, height, options, nullptr, actual);
}

Frame render_gpu(const std::vector<Triangle>& triangles, int width, int height,
                 const RenderOptions& options, const Camera& camera, RenderDevice* actual) {
    return render_triangles_gpu(triangles, width, height, options, &camera, actual);
}

Frame render_gpu(const RenderScene& scene, int width, int height,
                 const RenderOptions& options, const Camera& camera, RenderDevice* actual) {
    auto selected = options;
    if (camera.exposure != 1 || camera.ambient) {
        if (options.backend == RenderBackend::OpenGL)
            throw std::invalid_argument("camera exposure and ambient environment require Vulkan");
        selected.backend = RenderBackend::Vulkan;
    }
    RenderSession session(scene, selected);
    auto frame = session.render_final(width, height, camera);
    if (actual) *actual = session.device();
    return frame;
}

} // namespace domiro
