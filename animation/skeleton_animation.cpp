// SPDX-License-Identifier: MIT
#include "skeleton_animation.hpp"
#include "clip_sampling.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <stdexcept>
#include <utility>

namespace domiro::animation {
namespace {

constexpr auto no_index = std::numeric_limits<std::size_t>::max();

bool finite(Vec3 v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

double maxAbs(Vec3 v) noexcept {
    return std::max(std::max(std::abs(v.x),std::abs(v.y)),std::abs(v.z));
}

bool validRotation(Quaternion q) noexcept {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) &&
           std::isfinite(q.w) && (q.x != 0 || q.y != 0 || q.z != 0 || q.w != 0);
}

} // namespace

namespace detail {
Quaternion normalize(Quaternion q) noexcept {
    // Scale first so finite nonzero inputs cannot overflow or underflow the norm.
    const double max = std::max({std::abs(q.x), std::abs(q.y), std::abs(q.z), std::abs(q.w)});
    q = {q.x / max, q.y / max, q.z / max, q.w / max};
    const double inv_norm = 1 / std::sqrt(q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w);
    return {q.x * inv_norm, q.y * inv_norm, q.z * inv_norm, q.w * inv_norm};
}

} // namespace detail

namespace {
using detail::normalize;
using detail::slerp;

void validateTRS(const TRS& trs) {
    if (!finite(trs.translation) || !finite(trs.scale) || !validRotation(trs.rotation)) {
        throw std::invalid_argument("invalid joint transform");
    }
}

Mat4 fromNormalizedTRS(const TRS& trs) noexcept {
    const auto [x, y, z, w] = trs.rotation;
    const auto [sx, sy, sz] = trs.scale;
    const auto [tx, ty, tz] = trs.translation;
    return {{(1 - 2*(y*y + z*z))*sx, 2*(x*y - z*w)*sy,       2*(x*z + y*w)*sz,       tx,
             2*(x*y + z*w)*sx,       (1 - 2*(x*x + z*z))*sy, 2*(y*z - x*w)*sz,       ty,
             2*(x*z - y*w)*sx,       2*(y*z + x*w)*sy,       (1 - 2*(x*x + y*y))*sz, tz,
             0,                      0,                      0,                      1}};
}

bool affine(const Mat4& mat) noexcept {
    const auto& e = mat.elements;
    return e[12] == 0 && e[13] == 0 && e[14] == 0 && e[15] == 1 &&
           std::all_of(e.begin(), e.end(), [](double v) { return std::isfinite(v); });
}

Vec3 lerp(Vec3 a, Vec3 b, double t) noexcept {
    const double u = 1 - t;
    return {u*a.x + t*b.x, u*a.y + t*b.y, u*a.z + t*b.z};
}

} // namespace

namespace detail {
Quaternion slerp(Quaternion a, Quaternion b, double t) noexcept {
    double dot = a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w;
    if (dot < 0) {
        b = {-b.x, -b.y, -b.z, -b.w};
        dot = -dot;
    }
    double u = 1 - t;
    if (dot < 1) {
        const double angle = std::acos(dot);
        const double inv_sin = 1 / std::sin(angle);
        u = std::sin(u * angle) * inv_sin;
        t = std::sin(t * angle) * inv_sin;
    }
    return normalize({u*a.x + t*b.x, u*a.y + t*b.y, u*a.z + t*b.z, u*a.w + t*b.w});
}

} // namespace detail

namespace {
template<class T, class IsValid>
void validateKeys(const std::vector<Key<T>>& keys, double duration, IsValid is_valid) {
    double previous = -1;
    for (const auto& key : keys) {
        if (!std::isfinite(key.time) || key.time < 0 || key.time > duration ||
            key.time <= previous || !is_valid(key.value)) {
            throw std::invalid_argument("invalid animation keys");
        }
        previous = key.time;
    }
}

bool finiteQuaternion(Quaternion q) noexcept {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

template<class T, class IsFinite>
void validateInterpolation(const std::vector<Key<T>>& keys, const JointChannelInterpolation<T>& interpolation,
                           IsFinite is_finite) {
    switch (interpolation.mode) {
        case JointInterpolation::Linear:
        case JointInterpolation::Step:
            if (interpolation.tangents.empty()) return;
            break;
        case JointInterpolation::CubicSpline:
            if (keys.size() >= 2 && interpolation.tangents.size() == keys.size() &&
                std::all_of(interpolation.tangents.begin(), interpolation.tangents.end(),
                            [&](const auto& pair) { return is_finite(pair.in) && is_finite(pair.out); })) return;
            break;
    }
    throw std::invalid_argument("invalid joint channel interpolation or tangents");
}

struct HermiteWeights {
    double value0, tangent0, value1, tangent1;

    double apply(double p0, double m0, double p1, double m1) const noexcept {
        return value0*p0 + tangent0*m0 + value1*p1 + tangent1*m1;
    }
};

Vec3 hermite(Vec3 a, Vec3 out, Vec3 b, Vec3 in, HermiteWeights w) noexcept {
    return {w.apply(a.x, out.x, b.x, in.x), w.apply(a.y, out.y, b.y, in.y),
            w.apply(a.z, out.z, b.z, in.z)};
}

Quaternion hermite(Quaternion a, Quaternion out, Quaternion b, Quaternion in, HermiteWeights w) noexcept {
    // Do not apply the hemisphere correction used by slerp; the signed components
    // and their derivatives define the authored cubic polynomial.
    return {w.apply(a.x, out.x, b.x, in.x), w.apply(a.y, out.y, b.y, in.y),
            w.apply(a.z, out.z, b.z, in.z), w.apply(a.w, out.w, b.w, in.w)};
}

Vec3 finishCubic(Vec3 value) {
    if (!finite(value)) throw std::domain_error("non-finite cubic joint sample");
    return value;
}

Quaternion finishCubic(Quaternion value) {
    if (!validRotation(value)) throw std::domain_error("invalid cubic rotation sample");
    return normalize(value);
}

template<class T, class Interpolate>
T sampleJointChannel(const std::vector<Key<T>>& keys, const JointChannelInterpolation<T>& interpolation,
                     double time, T fallback, Interpolate linear) {
    if (interpolation.mode == JointInterpolation::Linear) return detail::sampleChannel(keys, time, fallback, linear);
    if (keys.empty()) return fallback;
    const bool cubic = interpolation.mode == JointInterpolation::CubicSpline;
    const auto exact = [cubic](T value) { return cubic ? finishCubic(value) : value; };
    if (time <= keys.front().time) return exact(keys.front().value);
    if (time >= keys.back().time) return exact(keys.back().value);
    const auto next = std::upper_bound(keys.begin(), keys.end(), time,
                                       [](double t, const Key<T>& key) { return t < key.time; });
    const auto& prev = *(next - 1);
    if (!cubic || time == prev.time) return exact(prev.value);
    const auto i = static_cast<std::size_t>(next - keys.begin());
    const double dt = next->time - prev.time;
    const double t = (time - prev.time) / dt;
    const double u = 1 - t, tt = t*t, uu = u*u;
    const HermiteWeights w{(1 + 2*t)*uu, t*uu*dt, (1 + 2*u)*tt, -tt*u*dt};
    return finishCubic(hermite(prev.value, interpolation.tangents[i-1].out,
                               next->value, interpolation.tangents[i].in, w));
}

void addScaled(Vec3& sum, Vec3 v, double scale) noexcept {
    sum.x += v.x * scale;
    sum.y += v.y * scale;
    sum.z += v.z * scale;
}

} // namespace

Mat4 Mat4::fromTRS(const TRS& trs) {
    validateTRS(trs);
    return fromNormalizedTRS({trs.translation, normalize(trs.rotation), trs.scale});
}

Mat4 Mat4::operator*(const Mat4& rhs) const noexcept {
    Mat4 result;
    for (std::size_t r = 0; r < 16; r += 4) {
        for (std::size_t c = 0; c < 4; ++c) {
            result.elements[r+c] = elements[r]*rhs.elements[c] + elements[r+1]*rhs.elements[4+c] +
                                   elements[r+2]*rhs.elements[8+c] + elements[r+3]*rhs.elements[12+c];
        }
    }
    return result;
}

Vec3 Mat4::transformPoint(Vec3 p) const noexcept {
    const auto& m = elements;
    return {m[0]*p.x + m[1]*p.y + m[2]*p.z + m[3],
            m[4]*p.x + m[5]*p.y + m[6]*p.z + m[7],
            m[8]*p.x + m[9]*p.y + m[10]*p.z + m[11]};
}

namespace {
NormalTransform makeNormalTransform(Vec3 x, Vec3 y, Vec3 z) noexcept {
    const auto scale = std::max(std::max(maxAbs(x),maxAbs(y)),maxAbs(z));
    if (!(scale > 0) || !std::isfinite(scale)) return {};
    const double a=x.x/scale, b=x.y/scale, c=x.z/scale;
    const double d=y.x/scale, e=y.y/scale, f=y.z/scale;
    const double g=z.x/scale, h=z.y/scale, i=z.z/scale;
    const Vec3 row0{e*i-f*h, f*g-d*i, d*h-e*g};
    const Vec3 row1{c*h-b*i, a*i-c*g, b*g-a*h};
    const Vec3 row2{b*f-c*e, c*d-a*f, a*e-b*d};
    const double determinant = a*row0.x + b*row0.y + c*row0.z;
    if (determinant == 0 || !std::isfinite(determinant)) return {};
    // Cofactors give det(A) * inverse-transpose(A). Keep its sign for a reflection,
    // but omit division by det(A) since the result is a unit direction.
    const double sign = determinant < 0 ? -1.0 : 1.0;
    return {{Vec3{sign*row0.x,sign*row0.y,sign*row0.z},
             Vec3{sign*row1.x,sign*row1.y,sign*row1.z},
             Vec3{sign*row2.x,sign*row2.y,sign*row2.z}}};
}
} // namespace

NormalTransform Mat4::normalTransform() const noexcept {
    const auto& m = elements;
    return makeNormalTransform({m[0],m[1],m[2]}, {m[4],m[5],m[6]}, {m[8],m[9],m[10]});
}

Vec3 NormalTransform::apply(Vec3 n) const noexcept {
    const auto& [a,b,c] = rows;
    const double x=a.x*n.x+a.y*n.y+a.z*n.z;
    const double y=b.x*n.x+b.y*n.y+b.z*n.z;
    const double z=c.x*n.x+c.y*n.y+c.z*n.z;
    const double largest = maxAbs({x,y,z});
    if (!(largest > 0) || !std::isfinite(largest)) return {};
    const double nx=x/largest, ny=y/largest, nz=z/largest;
    const double length=std::sqrt(nx*nx+ny*ny+nz*nz);
    return {nx/length,ny/length,nz/length};
}

Skeleton::Skeleton(std::vector<Joint> joints) : joints_(std::move(joints)) {
    if (joints_.empty()) throw std::invalid_argument("skeleton has no joints");
    const auto count = joints_.size();
    std::vector<std::size_t> first_child(count, no_index), next_sibling(count, no_index);
    parent_first_.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& joint = joints_[i];
        validateTRS(joint.rest);
        joint.rest.rotation = normalize(joint.rest.rotation);
        if (joint.parent == -1) {
            parent_first_.push_back(i);
        } else {
            const auto p = static_cast<std::size_t>(joint.parent);
            if (joint.parent < 0 || p >= count || p == i) {
                throw std::invalid_argument("invalid joint parent");
            }
            next_sibling[i] = first_child[p];
            first_child[p] = i;
        }
    }
    // Walk from every root without recursion; any unseen joint is in or below a cycle.
    for (std::size_t i = 0; i < parent_first_.size(); ++i) {
        for (auto child = first_child[parent_first_[i]]; child != no_index; child = next_sibling[child]) {
            parent_first_.push_back(child);
        }
    }
    if (parent_first_.size() != count) throw std::invalid_argument("cyclic skeleton parents");
}

AnimationClip::AnimationClip(std::shared_ptr<const Skeleton> skeleton, double duration,
                             std::vector<JointTrack> tracks)
    : skeleton_(std::move(skeleton)), duration_(duration), tracks_(std::move(tracks)) {
    if (!skeleton_ || !std::isfinite(duration_) || duration_ < 0) {
        throw std::invalid_argument("invalid clip skeleton or duration");
    }
    track_by_joint_.assign(skeleton_->joints().size(), no_index);
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        auto& track = tracks_[i];
        if (track.joint >= track_by_joint_.size() || track_by_joint_[track.joint] != no_index) {
            throw std::invalid_argument("invalid or duplicate track joint");
        }
        track_by_joint_[track.joint] = i;
        validateKeys(track.translations, duration_, finite);
        validateKeys(track.rotations, duration_, validRotation);
        validateKeys(track.scales, duration_, finite);
        validateInterpolation(track.translations, track.translationInterpolation, finite);
        validateInterpolation(track.rotations, track.rotationInterpolation, finiteQuaternion);
        validateInterpolation(track.scales, track.scaleInterpolation, finite);
        // Cubic uses the authored components, including at near-unit glTF keys.
        if (track.rotationInterpolation.mode != JointInterpolation::CubicSpline) {
            for (auto& key : track.rotations) key.value = normalize(key.value);
        }
    }
}

double detail::clipTime(double time, double duration, Playback playback) {
    if (!std::isfinite(time)) throw std::invalid_argument("non-finite sample time");
    if (playback == Playback::Clamp) return std::clamp(time, 0.0, duration);
    if (playback != Playback::Loop) throw std::invalid_argument("invalid playback mode");
    if (duration == 0) return 0;
    const double wrapped = std::fmod(time, duration);
    const double positive = wrapped < 0 ? wrapped + duration : wrapped;
    return positive < duration ? positive : 0;
}

double AnimationClip::sampleTime(double time, Playback playback) const {
    return detail::clipTime(time, duration_, playback);
}

TRS AnimationClip::sampleJoint(std::size_t joint, double time) const {
    const TRS& rest = skeleton_->joints()[joint].rest;
    const auto index = track_by_joint_[joint];
    if (index == no_index) return rest;
    const auto& track = tracks_[index];
    return {sampleJointChannel(track.translations, track.translationInterpolation, time, rest.translation, lerp),
            sampleJointChannel(track.rotations, track.rotationInterpolation, time, rest.rotation, slerp),
            sampleJointChannel(track.scales, track.scaleInterpolation, time, rest.scale, lerp)};
}

SkeletonInstance::SkeletonInstance(std::shared_ptr<const Skeleton> skeleton)
    : skeleton_(std::move(skeleton)) {
    if (!skeleton_) throw std::invalid_argument("missing instance skeleton");
    local_.resize(skeleton_->joints().size());
    globals_.resize(local_.size());
    resetToRest();
}

void SkeletonInstance::resetToRest() {
    for (std::size_t i = 0; i < local_.size(); ++i) local_[i] = skeleton_->joints()[i].rest;
    updateGlobals();
}

void SkeletonInstance::setLocalPose(const std::vector<TRS>& pose) {
    if (pose.size() != local_.size()) throw std::invalid_argument("pose joint count mismatch");
    for (const auto& trs : pose) validateTRS(trs);
    for (std::size_t i = 0; i < pose.size(); ++i) {
        local_[i] = pose[i];
        local_[i].rotation = normalize(local_[i].rotation);
    }
    updateGlobals();
}

void SkeletonInstance::sample(const AnimationClip& clip, double time, Playback playback) {
    if (skeleton_ != clip.skeleton_) throw std::invalid_argument("clip skeleton mismatch");
    const auto t = clip.sampleTime(time, playback);
    for (std::size_t i = 0; i < local_.size(); ++i) local_[i] = clip.sampleJoint(i, t);
    updateGlobals();
}

void SkeletonInstance::sampleBlend(const AnimationClip& first, double first_time,
                                   const AnimationClip& second, double second_time,
                                   double alpha, Playback playback) {
    if (skeleton_ != first.skeleton_ || skeleton_ != second.skeleton_) {
        throw std::invalid_argument("clip skeleton mismatch");
    }
    if (!std::isfinite(alpha) || alpha < 0 || alpha > 1) {
        throw std::invalid_argument("invalid pose blend weight");
    }
    const auto t = first.sampleTime(first_time, playback);
    const auto u = second.sampleTime(second_time, playback);
    for (std::size_t i = 0; i < local_.size(); ++i) {
        if (alpha == 0) {
            local_[i] = first.sampleJoint(i, t);
        } else if (alpha == 1) {
            local_[i] = second.sampleJoint(i, u);
        } else {
            const auto a = first.sampleJoint(i, t);
            const auto b = second.sampleJoint(i, u);
            local_[i] = {lerp(a.translation, b.translation, alpha),
                         slerp(a.rotation, b.rotation, alpha),
                         lerp(a.scale, b.scale, alpha)};
        }
    }
    updateGlobals();
}

void SkeletonInstance::updateGlobals() noexcept {
    for (const auto i : skeleton_->parent_first_) {
        const auto local = fromNormalizedTRS(local_[i]);
        const int parent = skeleton_->joints_[i].parent;
        globals_[i] = parent < 0 ? local : globals_[static_cast<std::size_t>(parent)] * local;
    }
}

SkinBinding::SkinBinding(std::shared_ptr<const Skeleton> skeleton, Mat4 model_from_rig,
                         std::vector<Mat4> inverse_bind, std::vector<SkinVertex> vertices,
                         std::vector<MorphTarget> morph_targets)
    : skeleton_(std::move(skeleton)), model_from_rig_(model_from_rig),
      inverse_bind_(std::move(inverse_bind)), vertices_(std::move(vertices)),
      morph_targets_(std::move(morph_targets)) {
    if (!skeleton_ || inverse_bind_.size() != skeleton_->joints().size() ||
        !affine(model_from_rig_) || !std::all_of(inverse_bind_.begin(), inverse_bind_.end(), affine)) {
        throw std::invalid_argument("invalid inverse bind or rig-to-model transform");
    }
    for (auto& v : vertices_) {
        if (!finite(v.position)) throw std::invalid_argument("non-finite skin vertex");
        if (!finite(v.normal)) throw std::invalid_argument("non-finite skin normal");
        const auto max_normal = std::max({std::abs(v.normal.x),std::abs(v.normal.y),std::abs(v.normal.z)});
        if (max_normal > 0) {
            auto& n = v.normal;
            n = {n.x/max_normal,n.y/max_normal,n.z/max_normal};
            const double length = std::hypot(n.x,n.y,n.z);
            n = {n.x/length,n.y/length,n.z/length};
            has_normals_ = true;
        }
        if (v.influences.empty()) continue;
        double max_weight = 0;
        for (const auto& influence : v.influences) {
            if (influence.joint >= inverse_bind_.size() || !std::isfinite(influence.weight) ||
                influence.weight < 0) {
                throw std::invalid_argument("invalid joint influence");
            }
            max_weight = std::max(max_weight, influence.weight);
        }
        if (max_weight == 0) throw std::invalid_argument("zero total skin weight");
        double sum = 0;
        for (auto& influence : v.influences) {
            influence.weight /= max_weight;
            sum += influence.weight;
        }
        for (auto& influence : v.influences) influence.weight /= sum;
    }
    for (const auto& morph : morph_targets_) {
        const auto& deltas = morph.position_deltas;
        const auto& indices = morph.vertex_indices;
        if (!indices.empty() && (indices.size() != deltas.size() || indices.back() >= vertices_.size() ||
                std::adjacent_find(indices.begin(), indices.end(), std::greater_equal<std::size_t>{}) != indices.end())) {
            throw std::invalid_argument("invalid sparse morph indices");
        }
        if ((indices.empty() && deltas.size() != vertices_.size()) ||
            !std::all_of(deltas.begin(), deltas.end(), finite)) {
            throw std::invalid_argument("invalid morph position deltas");
        }
        std::size_t previous = no_index;
        for (const auto& [vertex, delta] : morph.normal_deltas) {
            if (vertex >= vertices_.size() || (previous != no_index && previous >= vertex) ||
                (!indices.empty() && !std::binary_search(indices.begin(), indices.end(), vertex)) || !finite(delta) ||
                (vertices_[vertex].normal.x == 0 && vertices_[vertex].normal.y == 0 && vertices_[vertex].normal.z == 0)) {
                throw std::invalid_argument("invalid morph normal delta or base normal");
            }
            previous = vertex;
            has_normal_morphs_ = true;
        }
    }
}

void SkinBinding::makePalette(const SkeletonInstance& pose, std::vector<Mat4>& palette) const {
    if (&pose.skeleton() != skeleton_.get()) throw std::invalid_argument("skin skeleton mismatch");
    const auto& globals = pose.jointGlobals();
    palette.resize(inverse_bind_.size());
    for (std::size_t i = 0; i < palette.size(); ++i) {
        palette[i] = model_from_rig_ * globals[i] * inverse_bind_[i];
    }
}

void SkinBinding::evaluate(const SkeletonInstance& pose, const std::vector<double>& morph_weights,
                           std::vector<Mat4>& palette, std::vector<Vec3>& positions) const {
    if (morph_weights.size() != morph_targets_.size() ||
        !std::all_of(morph_weights.begin(), morph_weights.end(), [](double w) { return std::isfinite(w); })) {
        throw std::invalid_argument("invalid morph weights");
    }
    makePalette(pose, palette);
    positions.resize(vertices_.size());
    for (std::size_t i = 0; i < positions.size(); ++i) positions[i] = vertices_[i].position;
    for (std::size_t j = 0; j < morph_weights.size(); ++j) {
        if (morph_weights[j] == 0) continue;
        const auto& morph = morph_targets_[j];
        if (morph.vertex_indices.empty()) {
            for (std::size_t i = 0; i < positions.size(); ++i) {
                addScaled(positions[i], morph.position_deltas[i], morph_weights[j]);
            }
        } else {
            for (std::size_t i = 0; i < morph.vertex_indices.size(); ++i) {
                addScaled(positions[morph.vertex_indices[i]], morph.position_deltas[i], morph_weights[j]);
            }
        }
    }
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const auto& influences = vertices_[i].influences;
        if (influences.empty()) continue;
        Vec3 sum{};
        for (const auto& influence : influences) {
            if (influence.weight != 0) {
                addScaled(sum, palette[influence.joint].transformPoint(positions[i]), influence.weight);
            }
        }
        positions[i] = sum;
    }
}

void SkinBinding::evaluateNormals(const std::vector<Mat4>& palette, const std::vector<double>& morph_weights,
                                  std::vector<Vec3>& normals) const {
    if (!has_normals_) { normals.clear(); return; }
    if (palette.size() != inverse_bind_.size()) throw std::invalid_argument("skin palette size mismatch");
    normals.resize(vertices_.size());
    bool blended = false;
    if (has_normal_morphs_) {
        if (morph_weights.size() != morph_targets_.size() ||
            !std::all_of(morph_weights.begin(), morph_weights.end(), [](double w) { return std::isfinite(w); })) {
            throw std::invalid_argument("invalid morph weights");
        }
        for (std::size_t j = 0; j < morph_weights.size(); ++j) {
            const auto& deltas = morph_targets_[j].normal_deltas;
            if (morph_weights[j] == 0 || deltas.empty()) continue;
            if (!blended) {
                for (std::size_t i = 0; i < normals.size(); ++i) normals[i] = vertices_[i].normal;
                blended = true;
            }
            for (const auto& [vertex, delta] : deltas) addScaled(normals[vertex], delta, morph_weights[j]);
        }
    }
    // Per-palette memo for single-influence normals, with bounded stack storage
    // independent of the rig size. The tag guards direct-map collisions.
    constexpr std::size_t cache_size = 64;
    struct JointNormal { std::size_t joint = no_index; NormalTransform transform; };
    std::array<JointNormal, cache_size> joint_normals;
    for (std::size_t i = 0; i < vertices_.size(); ++i) {
        const auto& v = vertices_[i];
        auto normal = v.normal;
        if (blended) {
            const auto n = normals[i];
            if ((n.x != normal.x || n.y != normal.y || n.z != normal.z) && finite(n)) {
                const auto scale = maxAbs(n);
                // A cancelled (zero) or overflowed direction retains the valid bind normal.
                if (scale > 0) {
                    const Vec3 scaled{n.x/scale,n.y/scale,n.z/scale};
                    const auto length = std::hypot(scaled.x,scaled.y,scaled.z);
                    normal = {scaled.x/length,scaled.y/length,scaled.z/length};
                }
            }
        }
        if (v.influences.empty() || (normal.x == 0 && normal.y == 0 && normal.z == 0)) {
            normals[i] = normal;
            continue;
        }
        if (v.influences.size() == 1) {
            const auto joint = v.influences.front().joint;
            auto& cached = joint_normals[joint % cache_size];
            if (cached.joint != joint) {
                cached.transform = palette[joint].normalTransform();
                cached.joint = joint;
            }
            normals[i] = cached.transform.apply(normal);
            continue;
        }
        // The local Jacobian with the vertex's influences held fixed is the
        // weighted linear palette, not a weighted sum of inverse-transposes.
        Vec3 x{}, y{}, z{};
        for (const auto& influence : v.influences) {
            if (influence.weight == 0) continue;
            const auto& m = palette[influence.joint].elements;
            addScaled(x, {m[0],m[1],m[2]}, influence.weight);
            addScaled(y, {m[4],m[5],m[6]}, influence.weight);
            addScaled(z, {m[8],m[9],m[10]}, influence.weight);
        }
        normals[i] = makeNormalTransform(x,y,z).apply(normal);
    }
}

} // namespace domiro::animation
