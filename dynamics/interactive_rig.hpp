// SPDX-License-Identifier: MIT
#pragma once

#include "animated_rig.hpp"
#include "joint_chain.hpp"
#include "../animation/pose_assets.hpp"
#include "../runtime/camera.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace domiro::dynamics {

struct TriangleRange {
    std::size_t offset, count;
};

struct PointerKey {
    std::uint64_t source = 0, pointer = 0;
};
inline bool operator==(PointerKey a, PointerKey b) noexcept {
    return a.source == b.source && a.pointer == b.pointer;
}

struct GrabRegion {
    TriangleRange local_triangles; // Compiled PoseAsset triangle indices, not source vertex indices.
    std::size_t body;
    Vec3 local_point; // Body-local authored attachment, independent of the triangle hit location.
};

struct InteractiveRigConfig {
    std::vector<RigidBody> bodies;
    std::vector<RigidJoint> joints;
    std::vector<std::optional<RigBinding>> bindings;
    std::vector<GrabRegion> regions;
    double return_seconds = 0.15;
    Settings settings{};
    std::vector<JointChainConfig> joint_chains;
};

struct PointerCapture {
    PointerKey pointer;
    std::string_view instance;
    std::optional<std::size_t> body;
};

// A single surface's scene controller (one captured pointer at a time). Writes
// to the scene's world triangles; picks against those or a composed display
// geometry view. The nearest geometric hit wins even if ineligible. No texture
// alpha or platform/window I/O. Scene-thread only; topology is fixed.
class InteractiveScene {
public:
    explicit InteractiveScene(std::vector<domiro::Triangle>& triangles);
    ~InteractiveScene();
    InteractiveScene(const InteractiveScene&) = delete;
    InteractiveScene& operator=(const InteractiveScene&) = delete;

    // Static geometry must not also be written by the animation renderer.
    // Pick regions are a subset of the translated geometry; empty means all.
    void addStatic(std::string instance, std::vector<TriangleRange> move_spans,
                   std::vector<TriangleRange> pick_spans = {});
    // `pose` must remain at a stable address for the registration lifetime;
    // sample animation normally even while ownsPose(instance) is true. During
    // ownership skip the caller's usual triangle update for this occurrence.
    void addRig(std::string instance, std::shared_ptr<const animation::PoseAsset> asset,
                animation::PoseInstance& pose, const std::array<double, 12>& world_from_model,
                TriangleRange triangles, InteractiveRigConfig config);
    void addJointChains(std::string instance, std::shared_ptr<const animation::PoseAsset> asset,
                        animation::PoseInstance& pose, const std::array<double, 12>& world_from_model,
                        TriangleRange triangles, std::vector<JointChainConfig> chains);
    // Motion of the simulation reference, not a second mesh transform.
    // The registration and the sample share the same stable pose address.
    void setChainFrame(const animation::PoseInstance& pose, ChainFrame frame);

    // Retire all registrations for this instance without writing triangles or
    // scheduling a return. True only if its current pointer capture was dropped.
    // The caller still owns hiding the full instance (including unregistered spans).
    bool retire(std::string_view instance) noexcept;
    // Resume frozen bindings after the caller reseeds the same PoseInstances
    // and restores canonical world triangles. Neither operation writes geometry.
    // Unknown instances and repeated calls in the same state are no-ops.
    void restart(std::string_view instance);

    // Coordinates are top-left framebuffer pixels. Press must be inside the
    // viewport; move may leave it. Capture is granted only on a successful
    // press. Request native capture then send loss/focus/close as cancel(All).
    bool press(PointerKey pointer, const CameraView& camera, double x, double y);
    // Read only for this call, in the same triangle order as the write buffer.
    // Supply what was displayed when external scene transforms affect occlusion.
    bool press(PointerKey pointer, const CameraView& camera, double x, double y,
               const std::vector<domiro::Triangle>& pickGeometry, std::optional<std::size_t> rasterOwner = std::nullopt);
    bool move(PointerKey pointer, const CameraView& camera, double x, double y);
    // Both terminate ownership immediately. Static shapes stay at their last
    // location; articulated shapes return to live animation on fixed ticks.
    bool release(PointerKey pointer);
    bool cancel(PointerKey pointer);
    bool cancelAll();
    std::optional<PointerCapture> capture() const noexcept;

    // Fixed stepping using the supplied elapsed time (seconds), at most eight
    // ticks per active rig per call; excess time is dropped. True when it
    // writes triangles. Accepted static move also writes triangles immediately.
    bool advance(double seconds);
    bool ownsPose(std::string_view instance) const;
    // Final pose used to render this exact occurrence while simulated,
    // returning or driven by a joint chain. Borrowed until next adapter update.
    const animation::SkeletonInstance* displayedPose(std::string_view instance,
                                                     const animation::PoseInstance& occurrence) const;
    Vec3 staticTranslation(std::string_view instance) const;
    bool active() const noexcept;

private:
    struct RigState;
    struct Object {
        explicit Object(std::vector<TriangleRange> spans);
        ~Object();
        std::vector<TriangleRange> spans;
        std::vector<TriangleRange> pick_spans;
        std::vector<domiro::Triangle> rest_triangles;
        Vec3 translation{};
        bool enabled = true;
        std::unique_ptr<RigState> rig;
    };
    struct Held {
        PointerCapture capture;
        Object* object;
        Vec3 plane_point, plane_normal, offset;
        Vec3 local_point;
    };

    void validateRegistration(std::string_view id, std::vector<TriangleRange>& spans) const;
    void writeStatic(Object& object, Vec3 translation);
    void writeRig(RigState& rig, TriangleRange span);
    bool advanceRig(RigState& rig, TriangleRange span, double seconds);
    bool finish();
    void markRetired(TriangleRange span, bool retired) noexcept;

    std::vector<domiro::Triangle>& triangles_;
    std::vector<bool> retired_triangles_;
    std::map<std::string, Object, std::less<>> objects_;
    struct Passive { std::string id; TriangleRange span; std::unique_ptr<RigState> rig; bool enabled = true; };
    std::vector<Passive> passive_;
    std::optional<Held> held_;
};

} // namespace domiro::dynamics
