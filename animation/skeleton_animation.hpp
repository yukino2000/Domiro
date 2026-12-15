// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace domiro::animation {

// Right-handed, Y-up. Hamilton quaternions (x, y, z, w), column vectors,
// row-major matrix storage. A * B applies B first. Time is in seconds.
struct Vec3 {
    double x = 0, y = 0, z = 0;
};

struct Quaternion {
    double x = 0, y = 0, z = 0, w = 1;
};

struct TRS {
    Vec3 translation{};
    Quaternion rotation{};
    Vec3 scale{1, 1, 1};
};

struct NormalTransform {
    std::array<Vec3, 3> rows{};
    // Unit direction; zero stays zero and a singular map returns zero.
    Vec3 apply(Vec3 normal) const noexcept;
};

struct Mat4 {
    std::array<double, 16> elements{1, 0, 0, 0,
                                    0, 1, 0, 0,
                                    0, 0, 1, 0,
                                    0, 0, 0, 1};

    // T * R * S; normalizes any finite nonzero rotation quaternion.
    static Mat4 fromTRS(const TRS& trs);
    Mat4 operator*(const Mat4& rhs) const noexcept;
    // Affine point transform, not projection (no perspective divide).
    Vec3 transformPoint(Vec3 p) const noexcept;
    NormalTransform normalTransform() const noexcept;
};

struct Joint {
    int parent = -1; // -1 means root; otherwise an index into the joints array.
    TRS rest{};
};

class Skeleton {
public:
    // Nonempty forest, in any input order. Public indices stay in input order.
    // Rejects invalid parent indices, cycles, and invalid rest transforms.
    explicit Skeleton(std::vector<Joint> joints);
    Skeleton(const Skeleton&) = delete;
    Skeleton& operator=(const Skeleton&) = delete;

    const std::vector<Joint>& joints() const noexcept { return joints_; }

private:
    friend class SkeletonInstance;
    std::vector<Joint> joints_;
    std::vector<std::size_t> parent_first_;
};

template<class T>
struct Key {
    double time;
    T value;
};

enum class JointInterpolation { Linear, Step, CubicSpline };

template<class T>
struct JointChannelInterpolation {
    struct Tangents { T in, out; }; // Component derivatives per second, including for rotations.
    JointInterpolation mode = JointInterpolation::Linear;
    std::vector<Tangents> tangents; // One pair per key for CubicSpline; empty otherwise.
};

struct JointTrack {
    std::size_t joint;
    std::vector<Key<Vec3>> translations;
    std::vector<Key<Quaternion>> rotations;
    std::vector<Key<Vec3>> scales;
    JointChannelInterpolation<Vec3> translationInterpolation{};
    JointChannelInterpolation<Quaternion> rotationInterpolation{};
    JointChannelInterpolation<Vec3> scaleInterpolation{};
};

enum class Playback { Clamp, Loop };

class AnimationClip {
public:
    // At most one track per joint. Each channel has strictly increasing key
    // times in [0, duration]. Missing channels use rest; keyed channels hold
    // their first/last values beyond their key range. Each channel has its own
    // linear (shortest-arc slerp for rotation), step, or Hermite spline mode.
    // Loop wraps to [0, duration); zero duration samples 0.
    AnimationClip(std::shared_ptr<const Skeleton> skeleton, double duration,
                  std::vector<JointTrack> tracks);

    // Convert input time to clip time for channels sampled alongside this clip.
    double sampleTime(double time, Playback playback = Playback::Clamp) const;

private:
    friend class SkeletonInstance;
    TRS sampleJoint(std::size_t joint, double time) const;

    std::shared_ptr<const Skeleton> skeleton_;
    double duration_;
    std::vector<JointTrack> tracks_;
    std::vector<std::size_t> track_by_joint_;
};

class SkeletonInstance;
namespace detail {
struct IkChain;
struct IkGoal;
void solveTwoBone(SkeletonInstance&, const IkChain&, const IkGoal&);
}

class SkeletonInstance {
public:
    explicit SkeletonInstance(std::shared_ptr<const Skeleton> skeleton);
    void resetToRest();
    void setLocalPose(const std::vector<TRS>& pose);
    void sample(const AnimationClip& clip, double time, Playback playback = Playback::Clamp);
    // Blend two sampled poses in joint-local space; alpha is in [0, 1].
    void sampleBlend(const AnimationClip& first, double first_time,
                     const AnimationClip& second, double second_time, double alpha,
                     Playback playback = Playback::Clamp);

    const Skeleton& skeleton() const noexcept { return *skeleton_; }
    const std::vector<TRS>& localPose() const noexcept { return local_; }
    const std::vector<Mat4>& jointGlobals() const noexcept { return globals_; }

private:
    friend void detail::solveTwoBone(SkeletonInstance&, const detail::IkChain&, const detail::IkGoal&);
    void updateGlobals() noexcept;

    std::shared_ptr<const Skeleton> skeleton_;
    std::vector<TRS> local_;
    std::vector<Mat4> globals_; // rig_from_joint
};

struct Influence {
    std::size_t joint;
    double weight;
};

struct SkinVertex {
    Vec3 position;
    std::vector<Influence> influences;
    Vec3 normal{}; // Zero marks missing authored normals.
};

struct MorphTarget {
    std::vector<Vec3> position_deltas;
    // Empty means dense, otherwise one strictly increasing index per delta.
    std::vector<std::size_t> vertex_indices;
    struct NormalDelta { std::size_t vertex; Vec3 delta; };
    std::vector<NormalDelta> normal_deltas;
};

class SkinBinding {
public:
    // Per-mesh binding. Each inverse_bind[j] maps model-space bind positions
    // into joint j's bind-local space; model_from_rig maps rig space to output
    // model space. Bind pose leaves vertices unchanged when inverse_bind[j] is
    // the inverse of model_from_rig * jointGlobalsAtBind[j].
    // Nonempty influence lists must have finite nonnegative weights and a
    // positive total; they are normalized once. Empty lists remain unskinned.
    SkinBinding(std::shared_ptr<const Skeleton> skeleton, Mat4 model_from_rig,
                std::vector<Mat4> inverse_bind, std::vector<SkinVertex> vertices,
                std::vector<MorphTarget> morph_targets = {});

    const Mat4& modelFromRig() const noexcept { return model_from_rig_; }

    // One matrix per joint in input order. Instances and clips/bindings must
    // share the same Skeleton object, not merely the same joint count.
    void makePalette(const SkeletonInstance& pose, std::vector<Mat4>& palette) const;
    // One finite (signed, unclamped) weight per target. Morphs add in model
    // space before skinning. Outputs are caller-owned and can reuse capacity.
    void evaluate(const SkeletonInstance& pose, const std::vector<double>& morph_weights,
                  std::vector<Mat4>& palette, std::vector<Vec3>& positions) const;
    // Reuses the same morph weights, skin palette and influences as positions.
    // Empty when the binding has no authored normals; otherwise indexed by render vertex.
    void evaluateNormals(const std::vector<Mat4>& palette, const std::vector<double>& morph_weights,
                         std::vector<Vec3>& normals) const;

private:
    std::shared_ptr<const Skeleton> skeleton_;
    Mat4 model_from_rig_;
    std::vector<Mat4> inverse_bind_;
    std::vector<SkinVertex> vertices_;
    std::vector<MorphTarget> morph_targets_;
    bool has_normals_ = false;
    bool has_normal_morphs_ = false;
};

// Constructors and evaluators report invalid input with std::invalid_argument.
} // namespace domiro::animation
