// SPDX-License-Identifier: MIT
#include "interactive_rig.hpp"
#include "rig_math.hpp"

#include <limits>
#include <utility>

namespace domiro::dynamics {
using namespace rig_math;
namespace {

constexpr std::size_t max_entries = 8192;
constexpr double max_return = 10;

Vec3 toSim(domiro::Vec3 p) { return {p.x, p.y, p.z}; }

domiro::Vec3 toRender(Vec3 p) {
    constexpr double bound = std::numeric_limits<float>::max();
    if (!finite(p) || std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)}) > bound) {
        throw std::overflow_error("interactive triangle outside render range");
    }
    return {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
}

std::size_t end(TriangleRange span) { return span.offset + span.count; }
void validateSpans(std::vector<TriangleRange>& spans, std::size_t size) {
    if (spans.empty() || spans.size() > max_entries) throw std::invalid_argument("invalid interaction range count");
    std::sort(spans.begin(), spans.end(), [](auto a, auto b) { return a.offset < b.offset; });
    std::size_t previous_end = 0;
    for (auto span : spans) {
        if (span.count == 0 || span.offset < previous_end || span.offset > size || span.count > size - span.offset) {
            throw std::invalid_argument("invalid or overlapping interaction triangle ranges");
        }
        previous_end = end(span);
    }
}

bool contains(TriangleRange span, std::size_t index) { return index >= span.offset && index < end(span); }
bool overlap(TriangleRange a, TriangleRange b) { return a.offset < end(b) && b.offset < end(a); }

animation::Mat4 matrix(const std::array<double, 12>& flat) {
    animation::Mat4 m;
    std::copy(flat.begin(), flat.end(), m.elements.begin());
    if (!std::all_of(flat.begin(), flat.end(), [](double v) { return std::isfinite(v); })) {
        throw std::invalid_argument("nonfinite interactive occurrence transform");
    }
    return m;
}

// Only the inverse linear map is needed: world displacements don't include
// translation. Normalize columns uniformly to avoid determinant overflow.
std::array<Vec3, 3> inverseLinear(const animation::Mat4& m) {
    const auto& v = m.elements;
    if (v[12] != 0 || v[13] != 0 || v[14] != 0 || v[15] != 1) {
        throw std::invalid_argument("interaction requires an affine model transform");
    }
    const Vec3 a{v[0], v[4], v[8]}, b{v[1], v[5], v[9]}, c{v[2], v[6], v[10]};
    const double scale = std::max({norm(a), norm(b), norm(c)});
    if (!(scale > 0) || !std::isfinite(scale)) throw std::invalid_argument("invalid rig occurrence scale");
    const auto ra = cross(b / scale, c / scale), rb = cross(c / scale, a / scale), rc = cross(a / scale, b / scale);
    const double det = dot(a / scale, ra);
    if (std::abs(det) < 1e-12 || !std::isfinite(det)) throw std::invalid_argument("singular rig occurrence transform");
    return {checked(ra / det / scale), checked(rb / det / scale), checked(rc / det / scale)};
}

std::optional<double> hitTriangle(Vec3 origin, Vec3 direction, const domiro::Triangle& t) {
    const Vec3 a = toSim(t[0]), e1 = toSim(t[1]) - a, e2 = toSim(t[2]) - a;
    const Vec3 r = cross(direction, e2);
    const double det = dot(e1, r);
    if (!(std::abs(det) > norm(e1) * norm(e2) * 1e-12)) return std::nullopt;
    const Vec3 d = origin - a;
    const double u = dot(d, r) / det;
    if (!(0 <= u && u <= 1)) return std::nullopt;
    const Vec3 q = cross(d, e1);
    const double v = dot(direction, q) / det;
    if (!(0 <= v && u + v <= 1)) return std::nullopt;
    return dot(e2, q) / det;
}

std::optional<Vec3> hitPlane(const PickRay& ray, Vec3 point, Vec3 normal) {
    const Vec3 origin = toSim(ray.origin), direction = toSim(ray.direction);
    const double cosine = dot(direction, normal);
    if (std::abs(cosine) < 1e-8) return std::nullopt;
    const double t = dot(point - origin, normal) / cosine;
    if (!(ray.t_min <= t && t <= ray.t_max)) return std::nullopt;
    return origin + direction * t;
}

} // namespace

struct InteractiveScene::RigState {
    std::shared_ptr<const animation::PoseAsset> asset;
    animation::PoseInstance& sampled;
    animation::SkeletonInstance presented;
    animation::Mat4 world_from_model;
    std::array<Vec3, 3> rig_from_world;
    std::optional<AnimatedRig> bridge;
    std::vector<JointChain> chains;
    std::vector<TRS> composed;
    std::vector<GrabRegion> regions;
    std::vector<animation::Mat4> palette;
    std::vector<Vec3> positions;
    std::vector<domiro::Vec3> world_positions;
    ChainFrame previous{}, target{};
    bool seeded = false, settled = false;
    std::vector<TRS> resting_source;
    std::vector<double> resting_weights;
    double elapsed = 0, return_seconds, dt;

    RigState(std::shared_ptr<const animation::PoseAsset> a, animation::PoseInstance& pose,
             const std::array<double, 12>& transform, InteractiveRigConfig config)
        : asset(std::move(a)), sampled(pose), presented(asset->skeleton()), world_from_model(matrix(transform)),
          regions(std::move(config.regions)), return_seconds(config.return_seconds), dt(config.settings.step_seconds) {
        const auto& bones = asset->skeleton()->joints();
        if (!config.joint_chains.empty()) {
            if (config.joint_chains.size() > 64) throw std::invalid_argument("too many joint chains");
            std::vector<bool> claimed(bones.size()), writes(bones.size());
            for (auto& chain : config.joint_chains) {
                chains.emplace_back(*asset->skeleton(), std::move(chain), dt);
                const auto& joints = chains.back().joints();
                for (std::size_t i = 0; i < joints.size(); ++i) {
                    if (claimed[joints[i]]) throw std::invalid_argument("overlapping joint chains");
                    claimed[joints[i]] = true;
                    if (i+1 < joints.size() || chains.back().writesTip()) writes[joints[i]] = true;
                }
            }
            const auto checkAncestors = [&](int p) {
                for (; p >= 0; p = bones[static_cast<std::size_t>(p)].parent) {
                    if (writes[static_cast<std::size_t>(p)]) throw std::invalid_argument("joint chain overlaps another pose writer");
                }
            };
            for (const auto& chain : chains) checkAncestors(bones[chain.joints().front()].parent);
            for (std::size_t i = 0; i < config.bindings.size() && i < bones.size(); ++i) {
                if (config.bindings[i]) checkAncestors(static_cast<int>(i));
            }
            presented.setLocalPose(sampled.sampledSkeleton().localPose());
        }
        if (config.bodies.empty() && !chains.empty() && regions.empty()) return;
        rig_from_world = inverseLinear(world_from_model * asset->modelFromRig());
        bridge.emplace(asset->skeleton(), RigidRig(std::move(config.bodies), std::move(config.joints), config.settings),
                       std::move(config.bindings));
        if (!std::isfinite(return_seconds) || return_seconds < 0 || return_seconds > max_return) {
            throw std::invalid_argument("invalid interactive rig return duration");
        }
        std::sort(regions.begin(), regions.end(), [](const auto& a, const auto& b) {
            return a.local_triangles.offset < b.local_triangles.offset;
        });
        std::vector<TriangleRange> spans;
        spans.reserve(regions.size());
        for (const auto& region : regions) {
            if (region.body >= bridge->rig().bodyCount() || bridge->rig().isKinematic(region.body) || !finite(region.local_point)) {
                throw std::invalid_argument("invalid interactive grab body or attachment");
            }
            spans.push_back(region.local_triangles);
        }
        validateSpans(spans, asset->triangles().size());
    }

    bool rigidOwns() const noexcept { return bridge && bridge->mode() != AnimatedRig::Mode::Animation; }
    bool owns() const noexcept { return !chains.empty() || rigidOwns(); }

    void discard() noexcept {
        if (bridge) bridge->discardSimulation();
        for (auto& chain : chains) chain.reset();
        elapsed = 0;
        seeded = settled = false;
    }

    void reseedDisplay() {
        if (!chains.empty()) presented.setLocalPose(sampled.sampledSkeleton().localPose());
    }

    bool unchanged() const noexcept {
        if (!settled || rigidOwns()) return false;
        const auto& pose = sampled.sampledSkeleton().localPose();
        const auto same = [](Vec3 a, Vec3 b) { return a.x==b.x && a.y==b.y && a.z==b.z; };
        return std::equal(pose.begin(), pose.end(), resting_source.begin(), [&](const TRS& a, const TRS& b) {
            return same(a.translation,b.translation) && same(a.scale,b.scale) &&
                   same(xyz(a.rotation),xyz(b.rotation)) && a.rotation.w==b.rotation.w;
        }) && sampled.sampledMorphWeights() == resting_weights;
    }

    void composeChains(bool discontinuity, const ChainFrame& frame) {
        const auto& base = sampled.sampledSkeleton();
        if (rigidOwns()) presented.setLocalPose(bridge->pose());
        const auto& source = rigidOwns() ? presented : base;
        composed = source.localPose();
        for (auto& chain : chains) chain.compose(source, composed, discontinuity, frame);
        presented.setLocalPose(composed);
    }

    void rememberIfSettled() {
        settled = !rigidOwns() && !chains.empty() &&
            std::all_of(chains.begin(), chains.end(), [](const JointChain& c){return c.sleeping();});
        if (settled) {
            resting_source = sampled.sampledSkeleton().localPose();
            resting_weights = sampled.sampledMorphWeights();
        }
    }
    Vec3 toLocalDelta(Vec3 world) const {
        return checked({dot(rig_from_world[0], world), dot(rig_from_world[1], world), dot(rig_from_world[2], world)});
    }
};

InteractiveScene::Object::Object(std::vector<TriangleRange> ranges) : spans(std::move(ranges)) {}
InteractiveScene::Object::~Object() = default;
InteractiveScene::InteractiveScene(std::vector<domiro::Triangle>& triangles)
    : triangles_(triangles), retired_triangles_(triangles.size()) {}
InteractiveScene::~InteractiveScene() = default;

void InteractiveScene::validateRegistration(std::string_view id, std::vector<TriangleRange>& spans) const {
    if (id.empty() || id.size() > 256 || objects_.size() >= max_entries || objects_.find(id) != objects_.end()) {
        throw std::invalid_argument("invalid or duplicate interactive instance ID");
    }
    if (triangles_.size() != retired_triangles_.size()) throw std::invalid_argument("interactive scene topology changed");
    validateSpans(spans, retired_triangles_.size());
    for (const auto& object : objects_) {
        for (const auto a : object.second.spans) {
            const auto next = std::lower_bound(spans.begin(), spans.end(), a.offset,
                                              [](TriangleRange b, std::size_t offset) { return end(b) <= offset; });
            if (next != spans.end() && overlap(a, *next)) throw std::invalid_argument("overlapping interactive instances");
        }
    }
    for (const auto& passive : passive_) {
        for (const auto span : spans) {
            if (overlap(span, passive.span)) throw std::invalid_argument("interaction range overlaps a joint chain");
        }
    }
}

void InteractiveScene::addStatic(std::string id, std::vector<TriangleRange> spans,
                                 std::vector<TriangleRange> picks) {
    validateRegistration(id, spans);
    if (!picks.empty()) {
        validateSpans(picks, triangles_.size());
        std::size_t j = 0;
        for (const auto pick : picks) {
            std::size_t cursor = pick.offset;
            while (cursor < end(pick)) {
                while (j < spans.size() && end(spans[j]) <= cursor) ++j;
                if (j == spans.size() || spans[j].offset > cursor) {
                    throw std::invalid_argument("static pick range outside moved geometry");
                }
                cursor = end(spans[j]);
            }
        }
    }
    objects_.try_emplace(std::move(id), std::move(spans)).first->second.pick_spans = std::move(picks);
}

void InteractiveScene::addRig(std::string id, std::shared_ptr<const animation::PoseAsset> asset,
                              animation::PoseInstance& pose, const std::array<double, 12>& transform,
                              TriangleRange span, InteractiveRigConfig config) {
    std::vector<TriangleRange> spans{span};
    validateRegistration(id, spans);
    if (config.bodies.empty()) throw std::invalid_argument("grabbable rig needs a body");
    if (!asset || &pose.asset() != asset.get() || asset->triangles().size() != span.count) {
        throw std::invalid_argument("interactive rig needs the matching prepared pose and triangle range");
    }
    auto rig = std::make_unique<RigState>(std::move(asset), pose, transform, std::move(config));
    objects_.try_emplace(std::move(id), std::move(spans)).first->second.rig = std::move(rig);
}

void InteractiveScene::addJointChains(std::string id, std::shared_ptr<const animation::PoseAsset> asset,
                                      animation::PoseInstance& pose, const std::array<double, 12>& transform,
                                      TriangleRange span, std::vector<JointChainConfig> chains) {
    std::vector<TriangleRange> spans{span};
    if (triangles_.size() != retired_triangles_.size()) throw std::invalid_argument("interactive scene topology changed");
    validateSpans(spans, retired_triangles_.size());
    if (id.empty() || id.size() > 256 || passive_.size() >= 64 || chains.empty() ||
        !asset || &pose.asset() != asset.get() || asset->triangles().size() != span.count) {
        throw std::invalid_argument("invalid joint chain occurrence");
    }
    for (const auto& object : objects_) {
        for (const auto a : object.second.spans) {
            if (overlap(a, span)) throw std::invalid_argument("joint chain range overlaps another pose writer");
        }
    }
    for (const auto& item : passive_) {
        if (overlap(item.span, span) || &item.rig->sampled == &pose)
            throw std::invalid_argument("overlapping joint chain occurrences");
    }
    InteractiveRigConfig config;
    config.joint_chains = std::move(chains);
    auto rig = std::make_unique<RigState>(std::move(asset), pose, transform, std::move(config));
    passive_.push_back({std::move(id), span, std::move(rig)});
}

void InteractiveScene::setChainFrame(const animation::PoseInstance& pose, ChainFrame frame) {
    auto apply = [&](RigState& rig) {
        if (&rig.sampled != &pose || rig.chains.empty()) return false;
        frame.translation = checked(frame.translation);
        frame.rotation = normalized(frame.rotation);
        const auto& old = rig.target;
        if (old.translation.x != frame.translation.x || old.translation.y != frame.translation.y ||
            old.translation.z != frame.translation.z || old.rotation.x != frame.rotation.x ||
            old.rotation.y != frame.rotation.y || old.rotation.z != frame.rotation.z ||
            old.rotation.w != frame.rotation.w) {
            rig.target = frame;
            rig.settled = false;
        }
        return true;
    };
    for (auto& p : passive_) if (apply(*p.rig)) return;
    for (auto& entry : objects_) if (entry.second.rig && apply(*entry.second.rig)) return;
    throw std::invalid_argument("motion binding has no joint chain");
}

void InteractiveScene::markRetired(TriangleRange span, bool retired) noexcept {
    for (std::size_t i = span.offset; i < end(span); ++i) retired_triangles_[i] = retired;
}

bool InteractiveScene::retire(std::string_view id) noexcept {
    bool dropped = false;
    const auto it = objects_.find(id);
    if (it != objects_.end() && it->second.enabled) {
        auto& object = it->second;
        if (held_ && held_->object == &object) {
            held_.reset();
            dropped = true;
        }
        object.enabled = false;
        if (object.rig) object.rig->discard();
        object.translation = {};
        object.rest_triangles.clear();
        for (const auto span : object.spans) markRetired(span, true);
    }
    for (auto& p : passive_) {
        if (p.id != id || !p.enabled) continue;
        p.enabled = false;
        p.rig->discard();
        markRetired(p.span, true);
    }
    return dropped;
}

void InteractiveScene::restart(std::string_view id) {
    const auto it = objects_.find(id);
    if (it != objects_.end() && !it->second.enabled) {
        auto& object = it->second;
        if (object.rig) object.rig->reseedDisplay();
        for (const auto span : object.spans) markRetired(span, false);
        object.enabled = true;
    }
    for (auto& p : passive_) {
        if (p.id != id || p.enabled) continue;
        p.rig->reseedDisplay();
        markRetired(p.span, false);
        p.enabled = true;
    }
}

bool InteractiveScene::press(PointerKey pointer, const CameraView& camera, double x, double y) {
    return press(pointer, camera, x, y, triangles_);
}

bool InteractiveScene::press(PointerKey pointer, const CameraView& camera, double x, double y,
                             const std::vector<domiro::Triangle>& pickGeometry,
                             std::optional<std::size_t> rasterOwner) {
    const auto viewport = camera.viewport();
    if (held_ || !(0 <= x && x < viewport.width && 0 <= y && y < viewport.height)) return false;
    if (pickGeometry.size() != triangles_.size() || pickGeometry.size() != retired_triangles_.size()) {
        throw std::invalid_argument("interactive pick geometry does not match scene topology");
    }
    const auto ray = camera.pickRay(x, y);
    const auto origin = toSim(ray.origin), direction = toSim(ray.direction);
    double nearest = ray.t_max;
    std::size_t hit = pickGeometry.size();
    // A presented cutout may expose a deeper triangle. Use its sampled owner;
    // the ray is still needed for the drag plane, not to repeat a textureless pick.
    const auto first = std::min(rasterOwner.value_or(0), pickGeometry.size());
    const auto last = rasterOwner && first < pickGeometry.size() ? first + 1 : pickGeometry.size();
    for (std::size_t i = first; i < last; ++i) {
        if (retired_triangles_[i]) continue;
        const auto t = hitTriangle(origin, direction, pickGeometry[i]);
        if (t && *t >= ray.t_min && (*t < nearest || (*t == nearest && hit == pickGeometry.size()))) {
            nearest = *t;
            hit = i;
        }
    }
    if (hit == pickGeometry.size()) return false;
    const Vec3 plane = origin + direction * nearest;
    const Vec3 normal = toSim(camera.forward());
    for (auto& [id, object] : objects_) {
        if (!object.enabled) continue;
        const auto span = std::find_if(object.spans.begin(), object.spans.end(), [&](auto s) { return contains(s, hit); });
        if (span == object.spans.end()) continue;
        if (!object.pick_spans.empty() &&
            std::none_of(object.pick_spans.begin(), object.pick_spans.end(), [&](auto s) { return contains(s, hit); })) {
            return false;
        }
        Held next{{pointer, id, std::nullopt}, &object, plane, normal, object.translation, {}};
        if (auto& rig = object.rig) {
            const std::size_t local_triangle = hit - span->offset;
            const auto region = std::find_if(rig->regions.begin(), rig->regions.end(), [&](const auto& r) {
                return contains(r.local_triangles, local_triangle);
            });
            if (region == rig->regions.end()) return false;
            if (!rig->owns()) rig->presented.setLocalPose(rig->sampled.sampledSkeleton().localPose());
            rig->bridge->begin(rig->presented);
            if (rig->chains.empty()) rig->elapsed = 0;
            const auto& body = rig->bridge->rig().pose(region->body);
            // Store initial grab point in rig coordinates. Apply the pointer's
            // displacement since press, not its absolute hit position, so an
            // authored body point is never snapped to a remotely picked face.
            next.offset = checked(body.translation + rotate(body.rotation, region->local_point));
            next.local_point = region->local_point;
            next.capture.body = region->body;
            rig->bridge->rig().setGrab(region->body, region->local_point, next.offset);
        } else if (object.rest_triangles.empty()) {
            std::size_t total = 0;
            for (auto s : object.spans) total += s.count;
            object.rest_triangles.reserve(total);
            for (auto s : object.spans) {
                for (std::size_t i = s.offset; i < end(s); ++i) object.rest_triangles.push_back(triangles_[i]);
            }
        }
        held_ = next;
        return true;
    }
    return false;
}

bool InteractiveScene::move(PointerKey pointer, const CameraView& camera, double x, double y) {
    if (!held_ || !(held_->capture.pointer == pointer) || !std::isfinite(x) || !std::isfinite(y)) return false;
    const auto point = hitPlane(camera.pickRay(x, y), held_->plane_point, held_->plane_normal);
    if (!point) return false;
    auto& object = *held_->object;
    const Vec3 delta = *point - held_->plane_point;
    if (object.rig) {
        auto& rig = *object.rig;
        rig.bridge->rig().setGrab(*held_->capture.body, held_->local_point, checked(held_->offset + rig.toLocalDelta(delta)));
    } else {
        writeStatic(object, checked(held_->offset + delta));
    }
    return true;
}

void InteractiveScene::writeStatic(Object& object, Vec3 translation) {
    for (const auto& triangle : object.rest_triangles) {
        for (const auto& p : triangle) toRender(toSim(p) + translation);
    }
    std::size_t rest = 0;
    for (const auto span : object.spans) {
        for (std::size_t t = span.offset; t < end(span); ++t, ++rest) {
            for (std::size_t c = 0; c < 3; ++c) triangles_[t][c] = toRender(toSim(object.rest_triangles[rest][c]) + translation);
        }
    }
    object.translation = translation;
}

bool InteractiveScene::finish() {
    if (!held_) return false;
    if (auto& rig = held_->object->rig) rig->bridge->returnToAnimation(rig->return_seconds);
    held_.reset();
    return true;
}

bool InteractiveScene::release(PointerKey pointer) { return held_ && held_->capture.pointer == pointer && finish(); }
bool InteractiveScene::cancel(PointerKey pointer) { return release(pointer); }
bool InteractiveScene::cancelAll() { return finish(); }

std::optional<PointerCapture> InteractiveScene::capture() const noexcept {
    if (!held_) return std::nullopt;
    return held_->capture;
}

void InteractiveScene::writeRig(RigState& rig, TriangleRange span) {
    const auto* positions = &rig.sampled.positions();
    if (rig.owns()) {
        if (rig.chains.empty()) rig.presented.setLocalPose(rig.bridge->pose());
        rig.sampled.evaluatePose(rig.presented, rig.palette, rig.positions);
        positions = &rig.positions;
    }
    rig.world_positions.resize(positions->size());
    for (std::size_t i = 0; i < positions->size(); ++i) {
        rig.world_positions[i] = toRender(rig.world_from_model.transformPoint((*positions)[i]));
    }
    const auto& indices = rig.asset->triangles();
    for (std::size_t t = 0; t < indices.size(); ++t) {
        for (std::size_t c = 0; c < 3; ++c) triangles_[span.offset + t][c] = rig.world_positions[indices[t][c]];
    }
}

bool InteractiveScene::advanceRig(RigState& rig, TriangleRange span, double seconds) {
    if (!rig.owns() || rig.unchanged()) return false;
    const double dt = rig.dt;
    const bool discontinuity = seconds > 8 * dt;
    rig.elapsed = std::min(rig.elapsed + std::min(seconds, 8 * dt), 8 * dt);
    const auto steps = std::min(8, static_cast<int>(rig.elapsed/dt + 1e-12));
    if (!steps) return false;
    if (!rig.seeded || discontinuity) rig.previous = rig.target;
    for (int i = 1; i <= steps && rig.owns(); ++i) {
        if (rig.rigidOwns()) rig.bridge->advance(rig.sampled.sampledSkeleton());
        // A long gap invalidates all inferred tail velocity. Advance the rigid
        // bridge as usual, then seed once from its final pose without free fall.
        if (!rig.chains.empty() && (!discontinuity || i==steps)) {
            // Spread a render-frame displacement over its fixed ticks. Applying
            // the whole jump to tick one produces spurious repeated impulses.
            ChainFrame frame = rig.target;
            if (i < steps) {
                const auto& a = rig.previous;
                const auto& b = rig.target;
                const auto mid = blend({a.translation,a.rotation}, {b.translation,b.rotation}, double(i)/steps);
                frame = {mid.translation,mid.rotation};
            }
            rig.composeChains(discontinuity, frame);
        }
        rig.elapsed = std::max(0.0, rig.elapsed - dt);
    }
    rig.previous = rig.target;
    rig.seeded = true;
    writeRig(rig, span);
    rig.rememberIfSettled();
    return true;
}

bool InteractiveScene::advance(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) throw std::invalid_argument("invalid interaction elapsed time");
    bool dirty = false;
    for (auto& pair : objects_) {
        auto& object = pair.second;
        if (object.enabled && object.rig) dirty |= advanceRig(*object.rig, object.spans.front(), seconds);
    }
    for (auto& p : passive_) {
        if (p.enabled) dirty |= advanceRig(*p.rig, p.span, seconds);
    }
    return dirty;
}

bool InteractiveScene::ownsPose(std::string_view id) const {
    const auto it = objects_.find(id);
    return (it != objects_.end() && it->second.enabled && it->second.rig && it->second.rig->owns()) ||
           std::any_of(passive_.begin(), passive_.end(), [&](const auto& p) { return p.enabled && p.id == id; });
}

const animation::SkeletonInstance* InteractiveScene::displayedPose(
    std::string_view id, const animation::PoseInstance& occurrence) const {
    const auto it = objects_.find(id);
    if (it != objects_.end() && it->second.enabled) {
        const auto& rig = it->second.rig;
        if (rig && rig->owns() && &rig->sampled == &occurrence) return &rig->presented;
    }
    for (const auto& p : passive_) {
        if (p.enabled && p.id == id && &p.rig->sampled == &occurrence) return &p.rig->presented;
    }
    return nullptr;
}

Vec3 InteractiveScene::staticTranslation(std::string_view id) const {
    const auto item = objects_.find(id);
    return item != objects_.end() && item->second.enabled && !item->second.rig
        ? item->second.translation : Vec3{};
}

bool InteractiveScene::active() const noexcept {
    if (held_ || std::any_of(passive_.begin(), passive_.end(), [](const auto& p) {
        return p.enabled && !p.rig->unchanged();
    })) return true;
    return std::any_of(objects_.begin(), objects_.end(), [](const auto& pair) {
        const auto& o = pair.second;
        return o.enabled && o.rig && o.rig->owns() && !o.rig->unchanged();
    });
}

} // namespace domiro::dynamics
