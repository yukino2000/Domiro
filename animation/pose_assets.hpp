// SPDX-License-Identifier: MIT
#pragma once

#include "skeleton_animation.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <optional>
#include <variant>
#include <stdexcept>

namespace domiro::player { class PlaybackScene; }
namespace domiro::packed { struct Mesh; }

namespace domiro::animation {

using PoseUV = std::array<double, 2>;
using PoseTriangle = std::array<std::size_t, 3>;

using GraphParameter = std::variant<bool, double>;

class PoseEvaluationError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

inline constexpr std::size_t max_clip_markers = 256;
inline constexpr std::size_t max_clip_marker_hits = 256;
inline constexpr std::size_t max_clip_marker_name_bytes = 256;

struct ClipMarker {
    double time;
    std::string name;
};

struct PoseClipInfo {
    std::string name;
    double duration;
    std::vector<ClipMarker> markers;
};

class PoseAsset {
public:
    // Streams are in compiled render-vertex order: UV seams stay split and
    // each triangle retains its original indices and winding.
    const std::vector<PoseUV>& uvs() const noexcept;
    const std::vector<PoseTriangle>& triangles() const noexcept;
    const std::vector<std::string>& sourceVertexIds() const noexcept;
    const std::vector<PoseClipInfo>& clips() const noexcept;
    bool hasGraph() const noexcept;
    const std::shared_ptr<const Skeleton>& skeleton() const noexcept;
    const Mat4& modelFromRig() const noexcept;
    // Ordered pose channels may be copied between independent SkinBindings
    // only after this check, and only within the same scene occurrence.
    bool sharesRigSpace(const PoseAsset& other) const noexcept;
    std::optional<std::size_t> jointIndex(std::string_view id) const noexcept;
    std::optional<GraphParameter> graphParameterDefault(std::string_view name) const noexcept;
    bool hasIk(std::string_view id) const noexcept;
    bool hasMorph(std::string_view id) const noexcept;

    struct Data;

private:
    explicit PoseAsset(std::shared_ptr<const Data> data);
    const std::shared_ptr<const Data> data_;
    friend class PoseInstance;
    friend class ClipMarkerCursor;
    friend std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view);
    friend std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view, const packed::Mesh&,
                                                            std::string_view, std::uint32_t);
    friend std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view, const std::vector<packed::Mesh>&,
                                                            std::string_view);
    friend std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view, std::string_view,
                                                            std::string_view, std::string_view,
                                                            std::string_view);
};

struct ClipMarkerBatch {
    // Only [0, count) is valid. Names borrow the prepared asset's storage.
    std::array<std::string_view, max_clip_marker_hits> names{};
    std::size_t count = 0;
    bool overflow = false;
};

// One cursor per explicit playback. Construction and seek are silent.
// Advance takes nonnegative, nondecreasing elapsed seconds since start. It
// emits zero-time markers once at startup and then visits (previous,current].
// Loop boundaries emit ending markers before the next loop's zero markers;
// a zero-duration clip never repeats. Overflow drops the newest excess hits
// and still consumes the interval. Replace the cursor to replay or change clip.
class ClipMarkerCursor {
public:
    ClipMarkerCursor(std::shared_ptr<const PoseAsset> asset, std::string_view clip,
                     Playback playback = Playback::Clamp);
    ClipMarkerBatch advance(double elapsedSeconds);
    void seek(double elapsedSeconds);
    void cancel() noexcept { cancelled_ = true; }

private:
    std::shared_ptr<const PoseAsset> asset_;
    std::size_t clip_;
    Playback playback_;
    double elapsed_ = 0;
    bool fresh_ = true, cancelled_ = false;
};

// Parse/validate once. The returned asset owns all its data; caller may release
// the JSON immediately. No filesystem access or subprocesses.
// domiro.pose/1 (or /2 with morphNormals) embeds a compiled mesh, rig, skin and an object of named
// clips. Optional restClip names the clip sampled at zero; when omitted,
// default rest is the rig's rest TRS with all morph weights zero.
std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view compiled_json);
// pose/3 has no geometry of its own. The caller supplies the exact already
// verified geometry; the reader checks the manifest SHA and mesh selection.
std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view compiled_json, const packed::Mesh& mesh,
                                                 std::string_view geometrySha256, std::uint32_t meshIndex);
// For tools which explicitly open a geometry resource and select the bound mesh.
std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view compiled_json, const std::vector<packed::Mesh>& meshes,
                                                 std::string_view geometrySha256);
// The same preparation path for the standalone CLI's separate source docs.
// mesh_json can be one compiled mesh or the full scene inspect output.
// Its single clip is exposed under the name "clip".
std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view mesh_json, std::string_view rig_json,
                                                 std::string_view skin_json, std::string_view clip_json,
                                                 std::string_view mesh_path = {});

class PoseInstance {
public:
    // Starts at graph initial time zero, or samples rest for an unconfigured instance.
    explicit PoseInstance(std::shared_ptr<const PoseAsset> asset);
    void sampleRest();
    // Explicit rest/clip samples do not change the graph clock or parameters.
    void sample(std::string_view clip, double seconds, Playback playback = Playback::Clamp);
    // Blend joint-local TRS and morph weights, then deform once; alpha in [0,1].
    void sampleBlend(std::string_view first, double first_time,
                     std::string_view second, double second_time, double alpha,
                     Playback playback = Playback::Clamp);

    // Empty graphState means no graph. Parameters are strictly bool or double.
    // stepGraph takes the first matching edge, then advances both clocks.
    // No transitions interrupt a fade; graphState returns its destination.
    std::string_view graphState() const noexcept;
    void setGraphParameter(std::string_view name, GraphParameter value);
    void stepGraph(double delta_seconds);

    // Rig-space points. Invalid reach/pole/geometry rejects the next sample
    // without publishing positions or advancing the graph clock.
    // Multiple enabled chains run in authored order; later chains see the
    // earlier results. Clearing a goal disables that chain for this instance.
    void setIkGoal(std::string_view id, Vec3 target, Vec3 pole);
    void clearIkGoal(std::string_view id);
    // Overrides replace the sampled weight; clear resumes the authored track.
    void setMorphOverride(std::string_view id, std::optional<double> weight);
    void refresh();

    // Model-local. The reference remains valid for the lifetime of the
    // instance, but contents are updated in place by the next sample.
    const std::vector<Vec3>& positions() const noexcept { return positions_; }
    const std::vector<Vec3>& normals() const noexcept { return normals_; }

    const PoseAsset& asset() const noexcept { return *asset_; }
    // Read-only views of the last successful frame, after IK. References to
    // the objects remain valid; their contents update on successful samples.
    const SkeletonInstance& sampledSkeleton() const noexcept { return published_pose_; }
    const std::vector<double>& sampledMorphWeights() const noexcept { return published_morph_weights_; }
    // Skin an external pose with the last published morph weights. Requires
    // the same Skeleton object; no IK, animation clock or published-state writes.
    void evaluatePose(const SkeletonInstance& override_pose,
                      std::vector<Mat4>& palette, std::vector<Vec3>& positions) const;
    // Used where physics owns the displayed pose; normals reuse the published morph weights.
    void evaluatePoseNormals(const SkeletonInstance& override_pose,
                             std::vector<Mat4>& palette, std::vector<Vec3>& normals) const;

private:
    friend class domiro::player::PlaybackScene;
    void swapState(PoseInstance& staged) noexcept;
    // Steps time and transitions even when the last graph sample can be reused.
    bool stepGraphChanged(double delta_seconds);
    struct Sample {
        std::optional<std::size_t> first, second;
        double first_time = 0, second_time = 0, alpha = 0;
    };
    Sample last_sample_;
    bool graph_sample_valid_ = false;
    std::vector<std::optional<double>> morph_overrides_;
    void deform();
    void sampleClip(std::size_t clip, double time, Playback playback);
    void sampleClipAt(std::size_t clip, double time);
    void blendClips(std::size_t first, double first_time, Playback first_playback,
                    std::size_t second, double second_time, Playback second_playback, double alpha);
    struct GraphClock {
        std::size_t state = 0, previous = 0;
        double time = 0, previous_time = 0, fade = 0, elapsed = 0;
    };
    struct IkGoal {
        Vec3 target, pole;
    };
    GraphClock clock_;
    std::vector<GraphParameter> parameters_;
    std::vector<std::optional<IkGoal>> goals_;
    const std::shared_ptr<const PoseAsset> asset_;
    SkeletonInstance pose_;
    std::vector<double> morph_weights_;
    SkeletonInstance published_pose_;
    std::vector<double> published_morph_weights_;
    std::vector<Mat4> palette_;
    std::vector<Vec3> positions_;
    std::vector<Vec3> normals_;
};

} // namespace domiro::animation
