// SPDX-License-Identifier: MIT
#pragma once

#include "presentation.hpp"
#include "../dynamics/interactive_rig.hpp"
#include "../dynamics/rig_math.hpp"
#include "scene_shader.hpp"

#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace domiro::player {

struct GripOccurrence {
    std::string_view instance, mesh;
    const std::shared_ptr<const animation::PoseAsset>& asset;
    animation::PoseInstance& pose;
    const std::array<double, 12>& transform;
    dynamics::TriangleRange span;
};

namespace grip_detail {
using dynamics::TriangleRange;

inline std::size_t index(const Json& value) {
    check(value.is_number_unsigned() || (value.is_number_integer() && value.get<std::int64_t>() >= 0),
          "interaction range indices must be nonnegative integers");
    const auto n = value.get<std::uint64_t>();
    check(n <= std::numeric_limits<std::size_t>::max(), "interaction range index out of range");
    return static_cast<std::size_t>(n);
}

inline std::vector<TriangleRange> ranges(const Json& rows, std::size_t size) {
    check(rows.is_array() && !rows.empty() && rows.size() <= 8192, "invalid interaction range list");
    std::vector<TriangleRange> result;
    result.reserve(rows.size());
    for (const auto& row : rows) {
        keys(row, {"offset", "count"});
        const auto offset = index(row.at("offset")), count = index(row.at("count"));
        check(offset <= size && count > 0 && count <= size - offset, "interaction range outside scene");
        result.push_back({offset, count});
    }
    std::sort(result.begin(), result.end(), [](auto a, auto b) { return a.offset < b.offset; });
    for (std::size_t i = 1; i < result.size(); ++i) {
        check(result[i-1].offset + result[i-1].count <= result[i].offset, "overlapping interaction ranges");
    }
    return result;
}

inline bool sameRanges(const std::vector<TriangleRange>& a, const std::vector<TriangleRange>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](auto x, auto y) {
        return x.offset == y.offset && x.count == y.count;
    });
}

inline bool overlaps(TriangleRange a, TriangleRange b) {
    return a.count && b.count && a.offset < b.offset + b.count && b.offset < a.offset + a.count;
}

inline double number(const Json& value) {
    check(value.is_number(), "interaction value must be a number");
    const double n = value.get<double>();
    check(std::isfinite(n), "nonfinite interaction value");
    return n;
}

inline dynamics::Vec3 point(const Json& value) {
    check(value.is_array() && value.size() == 3, "interaction point must have three coordinates");
    return {number(value[0]), number(value[1]), number(value[2])};
}

inline dynamics::TRS anchor(const Json& row, const char* field) {
    dynamics::TRS value;
    if (const auto it = row.find(field); it != row.end()) {
        keys(*it, {"translation", "rotation"});
        if (it->contains("translation")) value.translation = point(it->at("translation"));
        if (it->contains("rotation")) {
            const auto& r = it->at("rotation");
            check(r.is_array() && r.size() == 4, "interaction anchor rotation must be an XYZW quaternion");
            value.rotation = {number(r[0]), number(r[1]), number(r[2]), number(r[3])};
        }
    }
    return value;
}

inline dynamics::Interval limit(const Json& value) {
    check(value.is_array() && value.size() == 2, "interaction limit must have lower and upper endpoints");
    return {number(value[0]), number(value[1])};
}

inline dynamics::JointLimits limits(const Json& value) {
    keys(value, {"linear", "angular", "swing", "twist"});
    dynamics::JointLimits result;
    const auto parse_axes = [&](const char* name, auto& target) {
        const auto it = value.find(name);
        if (it == value.end()) return;
        check(it->is_array() && it->size() == target.size(), "interaction axis limits must have three entries");
        for (std::size_t i = 0; i < target.size(); ++i) {
            if (!(*it)[i].is_null()) target[i] = limit((*it)[i]);
        }
    };
    parse_axes("linear", result.linear);
    parse_axes("angular", result.angular);
    if (value.contains("swing")) result.swing_half_angle = number(value.at("swing"));
    if (value.contains("twist")) result.twist = limit(value.at("twist"));
    return result;
}

inline std::string selector(const Json& value) {
    check(value.is_string(), "grip mesh/face selector must be a string");
    const auto& text = value.get_ref<const std::string&>();
    check(!text.empty() && text.find('\0') == std::string::npos, "empty or invalid grip mesh/face selector");
    return text;
}

struct Rig {
    const GripOccurrence* occurrence;
    dynamics::InteractiveRigConfig config;
    std::map<std::string, std::size_t, std::less<>> bodies;

    std::size_t body(const Json& field) const {
        const auto found = bodies.find(id(field));
        check(found != bodies.end(), "unknown interaction body ID");
        return found->second;
    }
};

inline Rig readRig(const Json& row, const GripOccurrence& occurrence) {
    const auto& bodies = row.at("bodies");
    const auto& joints = row.at("joints");
    check(bodies.is_array() && !bodies.empty() && bodies.size() <= 128, "invalid interaction body count");
    check(joints.is_array() && joints.size() <= 256, "invalid interaction joint count");
    Rig rig{&occurrence, {}, {}};
    rig.config.bindings.resize(occurrence.asset->skeleton()->joints().size());
    for (const auto& body : bodies) {
        keys(body, {"id", "joint", "mass", "inertia", "boneFromBody"});
        const auto body_index = rig.config.bodies.size();
        check(rig.bodies.emplace(id(body.at("id")), body_index).second, "duplicate interaction body ID");
        const auto joint = occurrence.asset->jointIndex(selector(body.at("joint")));
        check(joint && !rig.config.bindings[*joint], "unknown or already bound animation joint");
        rig.config.bindings[*joint] = dynamics::RigBinding{body_index, anchor(body, "boneFromBody")};
        rig.config.bodies.push_back({number(body.at("mass")), point(body.at("inertia"))});
    }
    for (const auto& joint : joints) {
        keys(joint, {"parent", "child", "parentAnchor", "childAnchor", "limits"});
        rig.config.joints.push_back({rig.body(joint.at("parent")), rig.body(joint.at("child")),
            anchor(joint, "parentAnchor"), anchor(joint, "childAnchor"), limits(joint.at("limits"))});
    }
    if (row.contains("returnSeconds")) rig.config.return_seconds = number(row.at("returnSeconds"));
    // At the default 120 Hz, these authored caps add at most 8.34 rig
    // units/s per axis per tick and keep exponential retention above zero.
    constexpr double max_gravity = 1000, max_damping = 1000;
    if (row.contains("gravity")) {
        const auto g = point(row.at("gravity"));
        check(std::max({std::abs(g.x), std::abs(g.y), std::abs(g.z)}) <= max_gravity,
              "interaction rig gravity components must be in [-1000, 1000]");
        rig.config.settings.gravity = g;
    }
    if (row.contains("dampingPerSecond")) {
        const double damping = number(row.at("dampingPerSecond"));
        check(damping >= 0 && damping <= max_damping, "interaction rig dampingPerSecond must be in [0, 1000]");
        rig.config.settings.damping_per_second = damping;
    }
    return rig;
}
} // namespace grip_detail

class SceneDynamics {
    struct Motion {
        const animation::PoseInstance& pose;
        std::size_t row;
        dynamics::Vec3 pivot{};
        const ShaderUniform *translation = nullptr, *rotation = nullptr;
        ShaderSlot lastPosition{}, lastRotation{};
        animation::Quaternion orientation{};
        bool sampled = false;
    };
    std::vector<Motion> motions_;
public:
    SceneDynamics(const Json& manifest, std::vector<Triangle>& triangles,
               const std::vector<GripOccurrence>& occurrences) : interaction(triangles) {
        using namespace grip_detail;
        const auto input = manifest.find("interaction"), chains = manifest.find("jointChains");
        const Json empty = Json::array();
        const Json noInteraction = Json::object();
        const auto& authored = input == manifest.end() ? noInteraction : *input;
        keys(authored, {"grabs", "rigs"});
        const auto& grabs = authored.contains("grabs") ? authored.at("grabs") : empty;
        const auto& chainRows = chains == manifest.end() ? empty : *chains;
        check(input == manifest.end() || (grabs.is_array() && !grabs.empty() && grabs.size() <= 256),
              "interaction requires 1 to 256 grip grants");
        check(chains == manifest.end() || (chainRows.is_array() && !chainRows.empty() && chainRows.size() <= 64),
              "expected 1 to 64 joint chains");
        pointer_grants = !grabs.empty();

        std::map<std::string_view, std::vector<const GripOccurrence*>, std::less<>> deformed;
        for (const auto& o : occurrences) deformed[o.instance].push_back(&o);
        std::map<std::string, Rig, std::less<>> rigs;
        if (const auto declared = authored.find("rigs"); declared != authored.end()) {
            check(declared->is_array() && declared->size() <= 64, "expected at most 64 interaction rigs");
            for (const auto& row : *declared) {
                keys(row, {"instance", "mesh", "bodies", "joints", "returnSeconds", "gravity", "dampingPerSecond"});
                const auto name = id(row.at("instance"));
                const auto mesh = selector(row.at("mesh"));
                const auto found = deformed.find(name);
                check(found != deformed.end(), "unknown interaction rig instance");
                const auto target = std::find_if(found->second.begin(), found->second.end(),
                    [&](const auto* o) { return o->mesh == mesh; });
                check(target != found->second.end(), "unknown interaction rig mesh occurrence");
                check(rigs.emplace(name, readRig(row, **target)).second, "duplicate interaction rig");
            }
        }

        struct Static { std::vector<TriangleRange> move, pick; };
        std::map<std::string, Static, std::less<>> statics;
        std::set<std::tuple<std::string, std::string, std::string>> seen;
        for (const auto& row : grabs) {
            const auto name = id(row.at("instance"));
            const auto mesh = selector(row.at("mesh")), face = selector(row.at("face"));
            check(seen.emplace(name, mesh, face).second, "duplicate interaction face selector");
            const auto picked = ranges(row.at("ranges"), triangles.size());
            if (row.at("mode") == "static") {
                keys(row, {"instance", "mesh", "face", "mode", "ranges", "moveRanges"});
                check(deformed.find(name) == deformed.end(), "static grip cannot own an animated instance");
                auto move = ranges(row.at("moveRanges"), triangles.size());
                auto& target = statics[name];
                if (target.move.empty()) {
                    for (const auto span : move) {
                        for (const auto& o : occurrences) {
                            check(!overlaps(span, o.span), "static grip overlaps animated geometry");
                        }
                    }
                    target.move = std::move(move);
                } else {
                    check(sameRanges(target.move, move), "inconsistent movement ranges for static instance");
                }
                check(picked.size() <= 8192 - target.pick.size(), "too many static pick ranges");
                target.pick.insert(target.pick.end(), picked.begin(), picked.end());
            } else {
                keys(row, {"instance", "mesh", "face", "mode", "ranges", "body", "point"});
                check(row.at("mode") == "rig", "unknown interaction grip mode");
                const auto rig = rigs.find(name);
                check(rig != rigs.end() && rig->second.occurrence->mesh == mesh, "grip does not reference its declared interaction rig");
                auto& target = rig->second;
                const auto span = target.occurrence->span;
                const auto body = target.body(row.at("body"));
                const auto at = point(row.at("point"));
                check(picked.size() <= 8192 - target.config.regions.size(), "too many rig pick ranges");
                for (const auto r : picked) {
                    check(r.offset >= span.offset && r.offset - span.offset <= span.count &&
                          r.count <= span.count - (r.offset - span.offset), "rig pick outside deformed mesh");
                    target.config.regions.push_back({{r.offset - span.offset, r.count}, body, at});
                }
            }
        }
        std::map<const GripOccurrence*, std::vector<dynamics::JointChainConfig>> passive;
        std::map<const GripOccurrence*,const Json*> frames;
        for (std::size_t rowIndex=0; rowIndex<chainRows.size(); ++rowIndex) {
            const auto& row = chainRows[rowIndex];
            keys(row, {"instance", "mesh", "joints", "gravity", "dampingPerSecond", "maxSwingRadians",
                       "tip", "stiffness", "motion"});
            const auto name = id(row.at("instance")), mesh = selector(row.at("mesh"));
            const auto found = deformed.find(name);
            check(found != deformed.end(), "unknown joint chain instance");
            const auto it = std::find_if(found->second.begin(), found->second.end(),
                [&](const auto* o) { return o->mesh == mesh; });
            check(it != found->second.end(), "unknown joint chain mesh occurrence");
            const auto& o = **it;
            const auto& joints = row.at("joints");
            check(joints.is_array() && joints.size() >= (row.contains("tip") ? 1u : 2u) && joints.size() <= 16,
                  "joint chain requires 2 to 16 joints or 1 to 16 with a local tip");
            dynamics::JointChainConfig config;
            if (row.contains("tip")) config.tip = point(row.at("tip"));
            if (row.contains("stiffness")) config.stiffness = number(row.at("stiffness"));
            const auto* frame = row.contains("motion") ? &row.at("motion") : nullptr;
            if (frame) {
                keys(*frame, {"translation", "rotation", "pivot"});
                check(frame->contains("translation") || frame->contains("rotation"), "missing joint chain motion source");
                for (auto key : {"translation","rotation"}) if (frame->contains(key)) selector(frame->at(key));
                if (frame->contains("pivot")) {
                    const auto p = point(frame->at("pivot"));
                    check(std::max({std::abs(p.x),std::abs(p.y),std::abs(p.z)}) <= 10000, "invalid joint chain pivot");
                }
            }
            const auto [bound, first] = frames.emplace(&o, frame);
            if (!first) {
                const auto* prior = bound->second;
                const Json zero = Json::array({0,0,0});
                check((!prior && !frame) || (prior && frame &&
                    prior->value("translation","")==frame->value("translation","") &&
                    prior->value("rotation","")==frame->value("rotation","") &&
                    prior->value("pivot",zero)==frame->value("pivot",zero)), "conflicting joint chain motion bindings");
            }
            if (first && frame) {
                Motion motion{o.pose,rowIndex};
                if (frame->contains("pivot")) motion.pivot = point(frame->at("pivot"));
                motions_.push_back(motion);
            }
            for (const auto& j : joints) {
                const auto index = o.asset->jointIndex(selector(j));
                check(index.has_value(), "unknown joint chain joint ID");
                config.joints.push_back(*index);
            }
            if (row.contains("gravity")) {
                const auto g = point(row.at("gravity"));
                check(std::max({std::abs(g.x), std::abs(g.y), std::abs(g.z)}) <= 1000, "joint chain gravity outside [-1000, 1000]");
                config.gravity = g;
            }
            if (row.contains("dampingPerSecond")) {
                const auto d = number(row.at("dampingPerSecond"));
                check(d >= 0 && d <= 1000, "joint chain damping outside [0, 1000]");
                config.damping_per_second = d;
            }
            if (row.contains("maxSwingRadians")) config.swing_radians = number(row.at("maxSwingRadians"));
            const auto rig = rigs.find(name);
            if (rig != rigs.end() && rig->second.occurrence == &o) rig->second.config.joint_chains.push_back(std::move(config));
            else passive[&o].push_back(std::move(config));
        }
        for (auto& [name, target] : statics) {
            static_spans.insert(static_spans.end(), target.move.begin(), target.move.end());
            static_occurrences.emplace(name, target.move);
            interaction.addStatic(name, std::move(target.move), std::move(target.pick));
        }
        for (auto& [name, rig] : rigs) {
            check(!rig.config.regions.empty(), "interaction rig has no grab grant");
            const auto& o = *rig.occurrence;
            interaction.addRig(name, o.asset, o.pose, o.transform, o.span, std::move(rig.config));
            pose_writers.emplace_back(o.instance, o.mesh);
        }
        for (auto& [o, chains] : passive) {
            interaction.addJointChains(std::string(o->instance), o->asset, o->pose, o->transform, o->span, std::move(chains));
            pose_writers.emplace_back(o->instance, o->mesh);
        }
    }

    // Global uniform slots are owned by Live's immutable scene inventory.
    // Bind once; sample only changed values, never re-resolve by name per tick.
    void bindMotion(const Json& manifest, const std::vector<ShaderUniform>* globals) {
        if (motions_.empty()) return;
        check(globals, "joint chain motion requires a rendered scene");
        for (auto& motion : motions_) {
            const auto& spec = manifest.at("jointChains").at(motion.row).at("motion");
            auto find = [&](const char* field, unsigned n) -> const ShaderUniform* {
                if (!spec.contains(field)) return nullptr;
                const auto& name=spec.at(field).get_ref<const std::string&>();
                const auto it=std::find_if(globals->begin(),globals->end(),[&](const auto& u){return u.name==name;});
                check(it!=globals->end() && it->columns==1 && it->scalar==ShaderScalar::Float &&
                      it->components==n && !it->source_color, "invalid joint chain motion global");
                return &*it;
            };
            motion.translation=find("translation",3);
            motion.rotation=find("rotation",4);
        }
        sampleMotion();
    }

    void sampleMotion() {
        using namespace dynamics::rig_math;
        for (auto& m : motions_) {
            const auto& p=m.translation ? m.translation->value.slots[0] : m.lastPosition;
            const auto& q=m.rotation ? m.rotation->value.slots[0] : m.lastRotation;
            if (m.sampled && p==m.lastPosition && q==m.lastRotation) continue;
            if (m.rotation) {
                const animation::Quaternion raw{q.real(0),q.real(1),q.real(2),q.real(3)};
                if (raw.x || raw.y || raw.z || raw.w) m.orientation=normalized(raw);
                else check(m.sampled, "joint chain initial rotation must be nonzero");
            }
            const dynamics::Vec3 translation{p.real(0),p.real(1),p.real(2)};
            interaction.setChainFrame(m.pose,{translation + (m.pivot - rotate(m.orientation,m.pivot)),m.orientation});
            m.lastPosition=p;
            m.lastRotation=q;
            m.sampled=true;
        }
    }

    dynamics::InteractiveScene interaction;
    // One entry per exact mesh that can publish a composed skeleton.
    std::vector<std::pair<std::string_view, std::string_view>> pose_writers;
    std::vector<dynamics::TriangleRange> static_spans;
    std::map<std::string, std::vector<dynamics::TriangleRange>, std::less<>> static_occurrences;
    bool pointer_grants = false;
};

} // namespace domiro::player
