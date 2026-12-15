// SPDX-License-Identifier: MIT
#pragma once

#include "windows_frame_pacing.hpp"
#include "gpu.hpp"
#include "scene.hpp"
#include "light_pose_frame.hpp"
#include "shader_host_frames.hpp"
#include "canvas_item.hpp"
#include "playback.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace domiro::player {

// Frozen on the scene/UI thread after each update. Texture/light inventory is
// fixed for a Run and transferred separately once. Frame packets retain just
// the geometry needed for picking, not the full rich render snapshot.
struct WindowsRenderScene {
    std::shared_ptr<const std::vector<Triangle>> geometry;
    std::shared_ptr<const PlaybackScene::IndexedFrame> indexed;
    std::vector<SceneTriangle> triangles;
    std::vector<SceneMaterial> materials;
    std::vector<SceneModel> models;
    std::vector<std::array<SceneModelVertex, 3>> modelVertices;
    std::vector<ParticleCollisionPose> particleCollisionPose;
    std::optional<LightPoseFrame> lightPose;
    std::optional<ShaderHostFrame> shaderHosts;
    std::vector<CanvasItemDraw> canvasItems;
    WebTextureFrames webFrames;
};

struct WindowsFrameRequest {
    std::size_t surface;
    std::uint64_t serial, epoch;
    int width, height;
    bool maskPick;
    std::optional<Camera> camera;
    LONGLONG deadline;
    std::shared_ptr<const WindowsRenderScene> scene;
    std::optional<RenderRect> region;
    std::vector<CanvasItemDraw> cameraPost;
    std::uint64_t sceneRevision=0,patchBase=0;
};

struct WindowsFramePacket {
    std::size_t surface;
    std::uint64_t serial, epoch;
    Frame color;
    std::optional<Camera> camera;
    std::shared_ptr<const std::vector<Triangle>> geometry;
    std::vector<std::uint32_t> maskOwners;
    bool temporalPending = false;
    std::shared_ptr<const RenderDevice> device;
    LONGLONG deadline, drawStart = 0, drawEnd = 0;
    DWORD renderThread = 0;
    WindowsFrameTrace::WorkerSample sample;
    RenderRect region{};
    int width = 0, height = 0;
    std::uint64_t sceneRevision=0,patchBase=0;
    std::shared_ptr<const CanvasRgbaFrame> spatialFrame;
};

// Exactly one pending request and completed packet per surface. The worker
// owns the contexts, all graphics calls and the scene borrowed by its sessions.
// Neither side waits for the other in its frame loop.
class WindowsRenderWorker {
public:
    static constexpr std::size_t maxSurfaces = 16;
    using Requests = std::array<std::optional<WindowsFrameRequest>, maxSurfaces>;
    struct Ready {
        std::array<std::optional<WindowsFramePacket>, maxSurfaces> frames;
        std::exception_ptr failure;
    };

    WindowsRenderWorker(HWND pump, UINT wake, RenderOptions options, std::optional<RenderScene> assets, bool profile)
        : pump_(pump), wake_(wake), worker_([this, options = std::move(options), assets = std::move(assets), profile] () mutable {
            work(options, assets, profile);
        }) {}
    WindowsRenderWorker(const WindowsRenderWorker&) = delete;
    WindowsRenderWorker& operator=(const WindowsRenderWorker&) = delete;
    ~WindowsRenderWorker() { stop(); if (worker_.joinable()) worker_.join(); }

    void stop() {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_one();
    }

    void request(Requests requests) {
        {
            const std::lock_guard lock(mutex_);
            if (stopping_ || ready_.failure) return;
            for (std::size_t i = 0; i < maxSurfaces; ++i)
                if (requests[i]) pending_[i].swap(requests[i]);
        }
        changed_.notify_one();
    }

    void cancel_pending(std::size_t surface) {
        // A selected draw may already be in progress; its epoch is checked
        // by the GUI. Drop queued snapshots without waiting for that draw.
        std::optional<WindowsFrameRequest> cancelled;
        const std::lock_guard lock(mutex_);
        pending_[surface].swap(cancelled);
    }

    Ready take() {
        Ready taken;
        const std::lock_guard lock(mutex_);
        std::swap(ready_, taken);
        posted_ = false;
        return taken;
    }

private:
    void notify(std::unique_lock<std::mutex>& lock) {
        // One outstanding wake, even if the UI is inside a native modal loop.
        // Queue saturation is transient; retry without holding the mailbox lock.
        while (!stopping_ && !posted_) {
            if (PostMessageW(pump_, wake_, 0, 0)) { posted_ = true; return; }
            changed_.wait_for(lock, std::chrono::milliseconds(1));
        }
    }

    struct ReadbackSample {
        WindowsFrameTrace::WorkerSample* sample = nullptr;
        std::size_t surface = 0;
        LONGLONG start = 0;
        WindowsFrameTrace::Stage stage = WindowsFrameTrace::Stage::SceneReadback;
        static void observe(void* context, bool begin) noexcept {
            auto& state = *static_cast<ReadbackSample*>(context);
            if (!state.sample) return;
            if (begin) state.start = WindowsFramePacer::now();
            else if (state.start) {
                state.sample->record(state.stage, state.surface, state.start,
                                     WindowsFramePacer::now());
                state.start = 0;
            }
        }
    };

    void work(RenderOptions& options, std::optional<RenderScene>& scene, bool profile) noexcept {
        using Stage = WindowsFrameTrace::Stage;
        ReadbackSample readback;
        if (profile) options.readback_observer = {&readback, ReadbackSample::observe};
        try {
            ViewportLayers layers;
            WebTextureFrames webFrames;
            options.viewport_layers = &layers;
            options.web_texture_frames = &webFrames;
            std::vector<Triangle> flat;
            const Camera implicitCamera{};
            std::array<std::unique_ptr<RenderSession>, maxSurfaces> sessions;
            const bool separate_views=options.temporal_aa || (scene && has_camera_resident_textures(*scene));
            std::shared_ptr<const WindowsRenderScene> loaded;
            std::uint64_t poseSerial = 0;
            std::shared_ptr<const RenderDevice> device;
            for (;;) {
                std::optional<WindowsFrameRequest> selected;
                {
                    std::unique_lock lock(mutex_);
                    changed_.wait(lock, [this] {
                        return stopping_ || std::any_of(pending_.begin(), pending_.end(),
                            [](const auto& request) { return request.has_value(); });
                    });
                    if (stopping_) return;
                    // Round robin: a frequently dirtied primary cannot starve a secondary.
                    for (std::size_t visited = 0; visited < maxSurfaces; ++visited) {
                        auto& request = pending_[cursor_];
                        cursor_ = (cursor_ + 1) % maxSurfaces;
                        if (request) { request.swap(selected); break; }
                    }
                }
                const auto& request = *selected;
                const auto& input = *request.scene;
                WindowsFramePacket packet{request.surface, request.serial, request.epoch, {}, request.camera,
                                           input.geometry, {}, false, {}, request.deadline};
                if (request.region) packet.region = *request.region;
                packet.width = request.width;
                packet.height = request.height;
                packet.renderThread = GetCurrentThreadId();
                packet.drawStart = WindowsFramePacer::now();
                packet.sample = {profile, static_cast<LONGLONG>(request.serial), packet.drawStart};
                readback = {&packet.sample, request.surface};
                if (request.scene != loaded) {
                    if (scene) {
                        if (input.indexed) {
                            if (!input.models.empty()) scene->models=input.models;
                            if (!loaded || loaded->indexed != input.indexed) {
                                // A vertex program reconstructs world coordinates on the
                                // GPU. Don't scatter the same pose to two CPU corner arrays
                                // before gathering it again. Other consumers keep full data.
                                scene->shader_pose.clear();
                                if (input.indexed->localOnly) {
                                    for (const auto& mesh : input.indexed->meshes) {
                                        const auto& indices=mesh.asset->triangles();
                                        scene->shader_pose.push_back({mesh.offset,indices.size(),indices.data(),
                                            mesh.vertices.data(),mesh.vertices.size()});
                                    }
                                } else input.indexed->apply(*scene);
                                scene->retained_pose_serial = ++poseSerial;
                            }
                        } else {
                            scene->retained_pose_serial = 0;
                            scene->shader_pose.clear();
                            scene->triangles = input.triangles;
                            scene->models = input.models;
                            scene->model_vertices = input.modelVertices;
                            scene->particle_collision_pose = input.particleCollisionPose;
                        }
                        scene->materials = input.materials;
                        webFrames = input.webFrames;
                        if(input.lightPose)input.lightPose->apply(*scene);
                        if(input.shaderHosts)input.shaderHosts->apply(*scene);
                    } else {
                        flat = *input.geometry;
                    }
                    loaded = request.scene;
                }
                const bool autoFrame = !request.camera;
                const Camera& camera = autoFrame ? implicitCamera : *request.camera;
                const auto slot = scene ? (separate_views ? request.surface : 0) : (autoFrame ? 0 : 1);
                auto& session = sessions[slot];
                if (!session) session = scene ? std::make_unique<RenderSession>(*scene, options)
                                              : std::make_unique<RenderSession>(flat, options, autoFrame);
                if (!device) device = std::make_shared<const RenderDevice>(session->device());
                packet.device = device;
                packet.sceneRevision=request.sceneRevision;
                packet.patchBase=request.patchBase;
                for(const auto& image:input.webFrames)if(image){packet.spatialFrame=image;break;}
                // Sessions can be shared by different views. Never carry the
                // primary's HUD across to another window or a camera capture.
                layers.post = request.cameraPost;
                if (request.surface == 0) layers.hud = input.canvasItems;
                else layers.hud.clear();
                layers.time = scene ? scene->shader_time : 0;
                for (auto& post : layers.post)
                    post.size = {float(request.width), float(request.height)};
                {
                    const bool cropped = request.region && (request.patchBase || device->backend == RenderBackend::Vulkan);
                    if (cropped) {
                        const auto& r = *request.region;
                        if (request.patchBase)
                            packet.color=session->render_patch(request.width,request.height,camera,r);
                        else packet.color = r.width && r.height
                            ? session->render_region(request.width, request.height, camera, r)
                            : Frame{};
                    } else {
                        packet.color = session->render(request.width, request.height, camera);
                        packet.region = {};
                    }
                    readback.sample = nullptr;
                    const auto colorEnd = WindowsFramePacer::now();
                    packet.sample.record(Stage::WorkerRender, request.surface, packet.drawStart, colorEnd);
                    if (request.maskPick && (!cropped || (packet.region.width && packet.region.height))) {
                        if (cropped) session->read_mask_pick_region(packet.region, packet.maskOwners);
                        else session->read_mask_pick(packet.maskOwners);
                        packet.sample.record(Stage::MaskReadback, request.surface, colorEnd, WindowsFramePacer::now());
                    }
                    packet.temporalPending = session->temporal_pending();
                }
                readback.sample = nullptr;
                packet.drawEnd = WindowsFramePacer::now();
                packet.sample.finish(packet.drawEnd);
                std::optional<WindowsFramePacket> done(std::move(packet));
                std::unique_lock lock(mutex_);
                if (stopping_) return;
                ready_.frames[request.surface].swap(done);
                notify(lock);
            }
        } catch (...) {
            std::unique_lock lock(mutex_);
            if (!stopping_) {
                ready_.failure = std::current_exception();
                notify(lock);
            }
        }
    }

    const HWND pump_;
    const UINT wake_;
    std::mutex mutex_;
    std::condition_variable changed_;
    bool stopping_ = false, posted_ = false;
    std::size_t cursor_ = 0;
    Requests pending_;
    Ready ready_;
    std::thread worker_;
};

} // namespace domiro::player
