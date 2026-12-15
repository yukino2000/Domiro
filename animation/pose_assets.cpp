// SPDX-License-Identifier: MIT
#include "pose_assets.hpp"
#include "two_bone_ik.hpp"
#include "../runtime/packed_mesh.hpp"
#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace domiro::animation {
namespace {

using Json = nlohmann::json;
using OrderedIds = std::map<std::string, std::size_t, std::less<>>;
constexpr std::string_view coordinate_system = "right-handed-y-up";
constexpr std::size_t packed_pose_bytes = 64*1024*1024;
constexpr std::size_t packed_pose_vertices = 3'000'000;
constexpr std::size_t packed_pose_triangles = 1'000'000;

[[noreturn]] void invalid(std::string_view field, std::string_view message) {
    throw std::runtime_error(std::string(field) + ": " + std::string(message));
}

void object(const Json& value, std::string_view field,
            std::initializer_list<std::string_view> allowed) {
    if (!value.is_object()) invalid(field, "expected an object");
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (std::find(allowed.begin(), allowed.end(), it.key()) == allowed.end()) {
            invalid(field, "unknown field " + it.key());
        }
    }
}

const Json& array(const Json& value, std::string_view field) {
    if (!value.is_array()) invalid(field, "expected an array");
    return value;
}

const std::string& text(const Json& value, std::string_view field) {
    if (!value.is_string()) invalid(field, "expected a nonempty string");
    const auto& result = value.get_ref<const std::string&>();
    if (result.empty() || std::any_of(result.begin(), result.end(), [](unsigned char c) {
            return c < 32 || c == 127;
        })) invalid(field, "expected a nonempty string without control characters");
    return result;
}

double number(const Json& value, std::string_view field) {
    if (!value.is_number()) invalid(field, "expected a finite number");
    const double result = value.get<double>();
    if (!std::isfinite(result)) invalid(field, "expected a finite number");
    return result;
}

template<std::size_t N>
std::array<double, N> tuple(const Json& value, std::string_view field) {
    if (array(value, field).size() != N) invalid(field, "wrong number of components");
    std::array<double, N> result{};
    for (std::size_t i = 0; i < N; ++i) result[i] = number(value[i], field);
    return result;
}

Vec3 vec3(const Json& value, std::string_view field) {
    const auto [x, y, z] = tuple<3>(value, field);
    return {x, y, z};
}

Quaternion quaternion(const Json& value, std::string_view field) {
    const auto [x, y, z, w] = tuple<4>(value, field);
    return {x, y, z, w};
}

TRS readRest(const Json& value) {
    object(value, "joint.rest", {"translation", "rotation", "scale"});
    TRS rest;
    if (value.contains("translation")) rest.translation = vec3(value.at("translation"), "rest.translation");
    if (value.contains("rotation")) rest.rotation = quaternion(value.at("rotation"), "rest.rotation");
    if (value.contains("scale")) rest.scale = vec3(value.at("scale"), "rest.scale");
    return rest;
}

std::size_t resolveId(const OrderedIds& ids, const std::string& id, std::string_view field) {
    const auto it = ids.find(id);
    if (it == ids.end()) invalid(field, "unknown ID " + id);
    return it->second;
}

void expectFormat(const Json& doc, const char* expected) {
    if (doc.at("format") != expected) invalid("format", std::string("expected ") + expected);
}

struct Rig {
    std::string id;
    OrderedIds ids;
    std::shared_ptr<const Skeleton> skeleton;
};

Rig readRig(const Json& doc) {
    object(doc, "rig", {"format", "id", "joints"});
    expectFormat(doc, "domiro.rig/1");
    Rig rig{text(doc.at("id"), "rig.id"), {}, {}};
    const auto& source = array(doc.at("joints"), "rig.joints");
    if (source.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        invalid("rig.joints", "too many joints");
    }
    for (std::size_t i = 0; i < source.size(); ++i) {
        object(source[i], "joint", {"id", "parent", "rest"});
        const auto& id = text(source[i].at("id"), "joint.id");
        if (!rig.ids.emplace(id, i).second) invalid("joint.id", "duplicate ID " + id);
    }
    std::vector<Joint> joints;
    joints.reserve(source.size());
    for (const auto& item : source) {
        const auto& p = item.at("parent");
        const auto parent = p.is_null() ? -1 : static_cast<int>(resolveId(rig.ids, text(p, "joint.parent"), "joint.parent"));
        joints.push_back({parent, item.contains("rest") ? readRest(item.at("rest")) : TRS{}});
    }
    rig.skeleton = std::make_shared<const Skeleton>(std::move(joints));
    return rig;
}

struct BindingMatrices {
    Mat4 model_from_rig;
    std::vector<Mat4> inverse_bind;
};

BindingMatrices readBinding(const Json& doc, const Rig& rig, const std::string& mesh_path) {
    object(doc, "skin", {"format", "rig", "mesh", "modelFromRig", "inverseBind"});
    expectFormat(doc, "domiro.skin/1");
    if (doc.at("rig") != rig.id) invalid("skin.rig", "does not match rig.id");
    if (doc.at("mesh") != mesh_path) invalid("skin.mesh", "does not match compiled mesh path");
    BindingMatrices result{{tuple<16>(doc.at("modelFromRig"), "skin.modelFromRig")},
                           std::vector<Mat4>(rig.ids.size())};
    const auto& inverse = doc.at("inverseBind");
    if (!inverse.is_object() || inverse.size() != rig.ids.size()) {
        invalid("skin.inverseBind", "expected one matrix per joint ID");
    }
    for (auto it = inverse.begin(); it != inverse.end(); ++it) {
        result.inverse_bind[resolveId(rig.ids, it.key(), "skin.inverseBind")] = {
            tuple<16>(it.value(), "skin.inverseBind matrix")};
    }
    return result;
}

template<class T, class Read>
std::vector<Key<T>> readKeys(const Json& source, std::string_view field, Read read) {
    std::vector<Key<T>> keys;
    keys.reserve(array(source, field).size());
    for (const auto& item : source) {
        object(item, field, {"time", "value"});
        keys.push_back({number(item.at("time"), field), read(item.at("value"), field)});
    }
    return keys;
}

template<class T, class Read>
void readJointKeys(const Json& track, const Json& modes, const char* path,
                   std::vector<Key<T>>& keys, JointChannelInterpolation<T>& interpolation, Read read) {
    const auto field = std::string("track.") + path;
    const auto mode = modes.find(path);
    const bool explicit_mode = mode != modes.end();
    if (explicit_mode) {
        if (*mode == "STEP") interpolation.mode = JointInterpolation::Step;
        else if (*mode == "CUBICSPLINE") interpolation.mode = JointInterpolation::CubicSpline;
        else if (*mode != "LINEAR") invalid(field, "expected LINEAR, STEP or CUBICSPLINE");
    }
    const auto channel = track.find(path);
    if (channel == track.end()) {
        if (explicit_mode) invalid(field, "interpolation requires a keyed channel");
        return;
    }
    if (explicit_mode && array(*channel, field).empty()) invalid(field, "interpolation requires a keyed channel");
    if (interpolation.mode != JointInterpolation::CubicSpline) {
        keys = readKeys<T>(*channel, field, read);
        return;
    }
    const auto count = channel->size();
    if (count < 2) invalid(field, "CUBICSPLINE requires at least two keys");
    keys.reserve(count);
    interpolation.tangents.reserve(count);
    for (const auto& item : *channel) {
        object(item, field, {"time", "value", "inTangent", "outTangent"});
        if (!item.contains("inTangent") || !item.contains("outTangent")) {
            invalid(field, "cubic keys require inTangent and outTangent");
        }
        keys.push_back({number(item.at("time"), field), read(item.at("value"), field)});
        interpolation.tangents.push_back({read(item.at("inTangent"), field), read(item.at("outTangent"), field)});
    }
}

const Json& selectMesh(const Json& doc, std::string_view requested) {
    if (!doc.is_object()) invalid("mesh", "expected compiled render mesh or scene inspection object");
    if (!doc.contains("meshes")) {
        const auto& path = text(doc.at("path"), "mesh.path");
        if (!requested.empty() && requested != path) invalid("--mesh-path", "does not match compiled mesh path");
        return doc;
    }
    if (text(doc.at("coordinateSystem"), "scene.coordinateSystem") != coordinate_system || doc.at("pose") != "rest") {
        invalid("scene inspection", "expected right-handed Y-up rest geometry");
    }
    const auto& meshes = array(doc.at("meshes"), "scene.meshes");
    if (requested.empty() && meshes.size() == 1) return meshes[0];
    if (requested.empty()) invalid("scene.meshes", "provide --mesh-path unless exactly one mesh is present");
    const Json* found = nullptr;
    for (const auto& mesh : meshes) {
        if (text(mesh.at("path"), "mesh.path") != requested) continue;
        if (found) invalid("--mesh-path", "ambiguous compiled mesh path");
        found = &mesh;
    }
    if (!found) invalid("--mesh-path", "compiled mesh path not found");
    return *found;
}

struct MorphChannel {
    std::size_t target;
    std::vector<Key<double>> keys;
};

struct PreparedClip {
    AnimationClip skeleton;
    std::vector<MorphChannel> channels;
};

std::vector<ClipMarker> readMarkers(const Json& doc, double duration) {
    if (!doc.contains("markers")) return {};
    const auto& items = array(doc.at("markers"), "clip.markers");
    if (items.size() > max_clip_markers) invalid("clip.markers", "marker limit exceeded");
    std::vector<ClipMarker> markers;
    markers.reserve(items.size());
    std::size_t same_time_start = 0;
    for (const auto& item : items) {
        object(item, "clip marker", {"time", "name"});
        const double time = number(item.at("time"), "clip marker time");
        const auto& name = text(item.at("name"), "clip marker name");
        if (name.size() > max_clip_marker_name_bytes) invalid("clip marker", "name too long");
        if (time < 0 || time > duration || (!markers.empty() && time < markers.back().time)) {
            invalid("clip marker", "times must be nondecreasing and within clip duration");
        }
        if (!markers.empty() && time != markers.back().time) same_time_start = markers.size();
        if (std::any_of(markers.begin() + same_time_start, markers.end(),
                        [&](const ClipMarker& m) { return m.name == name; })) {
            invalid("clip marker", "duplicate name at the same time");
        }
        markers.push_back({time, name});
    }
    return markers;
}

PreparedClip readClip(const Json& doc, const Rig& rig, OrderedIds& morph_ids, double& duration) {
    object(doc, "clip", {"format", "rig", "duration", "tracks", "morphWeights", "markers"});
    const bool version2 = doc.at("format") == "domiro.clip/2";
    if (!version2) expectFormat(doc, "domiro.clip/1");
    if (doc.at("rig") != rig.id) invalid("clip.rig", "does not match rig.id");
    duration = number(doc.at("duration"), "clip.duration");
    const auto& source = array(doc.at("tracks"), "clip.tracks");
    std::vector<JointTrack> tracks;
    tracks.reserve(source.size());
    for (const auto& item : source) {
        if (version2) object(item, "track", {"joint", "translation", "rotation", "scale", "interpolation"});
        else object(item, "track", {"joint", "translation", "rotation", "scale"});
        const auto found_modes = item.find("interpolation");
        const Json empty_modes = nullptr;
        const auto& modes = found_modes == item.end() ? empty_modes : *found_modes;
        if (found_modes != item.end()) object(modes, "track.interpolation", {"translation", "rotation", "scale"});
        JointTrack track{resolveId(rig.ids, text(item.at("joint"), "track.joint"), "track.joint"), {}, {}, {}};
        readJointKeys(item, modes, "translation", track.translations, track.translationInterpolation, vec3);
        readJointKeys(item, modes, "rotation", track.rotations, track.rotationInterpolation, quaternion);
        readJointKeys(item, modes, "scale", track.scales, track.scaleInterpolation, vec3);
        tracks.push_back(std::move(track));
    }
    PreparedClip clip{AnimationClip(rig.skeleton, duration, std::move(tracks)), {}};
    if (doc.contains("morphWeights")) {
        const auto& channels = doc.at("morphWeights");
        if (!channels.is_object()) invalid("clip.morphWeights", "expected an object keyed by morph ID");
        clip.channels.reserve(channels.size());
        for (auto it = channels.begin(); it != channels.end(); ++it) {
            if (it.key().empty()) invalid("clip.morphWeights", "empty morph ID");
            auto keys = readKeys<double>(it.value(), "clip.morphWeights channel", number);
            if (keys.empty()) invalid("clip.morphWeights", "expected at least one key per channel");
            double last = -1;
            for (const auto& key : keys) {
                if (key.time < 0 || key.time > duration || key.time <= last) {
                    invalid("clip.morphWeights", "expected strictly increasing key times within the clip");
                }
                last = key.time;
            }
            const auto target = morph_ids.try_emplace(it.key(), morph_ids.size()).first->second;
            clip.channels.push_back({target, std::move(keys)});
        }
    }
    return clip;
}

double sampleMorph(const std::vector<Key<double>>& keys, double t) noexcept {
    if (t <= keys.front().time) return keys.front().value;
    if (t >= keys.back().time) return keys.back().value;
    const auto next = std::upper_bound(keys.begin(), keys.end(), t,
                                       [](double time, const auto& key) { return time < key.time; });
    const auto& prev = *(next - 1);
    const double alpha = (t - prev.time) / (next->time - prev.time);
    return (1 - alpha) * prev.value + alpha * next->value;
}

struct Mesh {
    std::vector<SkinVertex> vertices;
    std::vector<std::string> source_ids;
    std::vector<PoseUV> uvs;
    std::vector<MorphTarget> morphs;
    std::vector<PoseTriangle> triangles;
};

Mesh readMesh(const Json& doc, const Rig& rig, OrderedIds& morph_ids, bool allow_normal_morphs) {
    Mesh mesh;
    const auto& source = array(doc.at("vertices"), "mesh.vertices");
    mesh.vertices.reserve(source.size());
    mesh.source_ids.reserve(source.size());
    mesh.uvs.reserve(source.size());
    mesh.morphs.resize(morph_ids.size());
    for (std::size_t i = 0; i < source.size(); ++i) {
        const auto& vertex = source[i];
        mesh.source_ids.push_back(text(vertex.at("sourceVertexId"), "vertex.sourceVertexId"));
        mesh.uvs.push_back(tuple<2>(vertex.at("uv"), "vertex.uv"));
        SkinVertex skin{vec3(vertex.at("position"), "vertex.position"), {}};
        if (vertex.contains("normal")) {
            skin.normal = vec3(vertex.at("normal"), "vertex.normal");
            if (skin.normal.x == 0 && skin.normal.y == 0 && skin.normal.z == 0) {
                invalid("vertex.normal", "expected a nonzero authored direction or an omitted normal");
            }
        }
        if (vertex.contains("weights")) {
            const auto& weights = vertex.at("weights");
            if (!weights.is_object()) invalid("vertex.weights", "expected an object keyed by joint ID");
            skin.influences.reserve(weights.size());
            for (auto it = weights.begin(); it != weights.end(); ++it) {
                skin.influences.push_back({resolveId(rig.ids, it.key(), "vertex.weights"), number(it.value(), "vertex weight")});
            }
        }
        if (vertex.contains("morphs")) {
            const auto& morphs = vertex.at("morphs");
            if (!morphs.is_object()) invalid("vertex.morphs", "expected an object keyed by morph ID");
            for (auto it = morphs.begin(); it != morphs.end(); ++it) {
                const auto slot = morph_ids.try_emplace(text(Json(it.key()), "morph ID"), morph_ids.size()).first;
                if (slot->second == mesh.morphs.size()) mesh.morphs.emplace_back();
                auto& target = mesh.morphs[slot->second];
                target.position_deltas.push_back(vec3(it.value(), "vertex morph delta"));
                target.vertex_indices.push_back(i);
            }
        }
        if (vertex.contains("morphNormals")) {
            if (!allow_normal_morphs) invalid("vertex.morphNormals", "requires domiro.pose/2");
            const auto& deltas = vertex.at("morphNormals");
            if (!deltas.is_object()) invalid("vertex.morphNormals", "expected an object keyed by morph ID");
            for (auto it = deltas.begin(); it != deltas.end(); ++it) {
                if (!vertex.contains("morphs") || !vertex.at("morphs").contains(it.key())) {
                    invalid("vertex.morphNormals", "target not present in this vertex's morphs: " + it.key());
                }
                if (skin.normal.x == 0 && skin.normal.y == 0 && skin.normal.z == 0)
                    invalid("vertex.morphNormals", "requires a nonzero base normal on the render vertex");
                const auto delta = vec3(it.value(), "vertex.morphNormals delta");
                if (std::max({std::abs(delta.x), std::abs(delta.y), std::abs(delta.z)}) > 9007199254740991.0)
                    invalid("vertex.morphNormals", "expected a delta within the safe numeric range");
                mesh.morphs[morph_ids.at(it.key())].normal_deltas.push_back({i, delta});
            }
        }
        mesh.vertices.push_back(std::move(skin));
    }
    for (const auto& entry : morph_ids) {
        if (mesh.morphs[entry.second].position_deltas.empty()) {
            invalid("clip.morphWeights", "target not present in selected mesh: " + entry.first);
        }
    }
    const auto& triangles = array(doc.at("triangles"), "mesh.triangles");
    mesh.triangles.reserve(triangles.size());
    for (const auto& triangle : triangles) {
        const auto& src_indices = array(triangle.at("indices"), "triangle.indices");
        if (src_indices.size() != 3) invalid("triangle.indices", "expected three indices");
        PoseTriangle indices{};
        for (std::size_t i = 0; i < indices.size(); ++i) {
            const auto& index = src_indices[i];
            if (!index.is_number_integer() || (!index.is_number_unsigned() && index.get<std::int64_t>() < 0) ||
                index.get<std::uint64_t>() >= source.size()) invalid("triangle.indices", "expected integer index within the render vertex array");
            indices[i] = index.get<std::size_t>();
        }
        mesh.triangles.push_back(indices);
    }
    return mesh;
}

// Decode canonical RFC 4648 base64 as needed, without a second whole-payload buffer.
class PoseVertexReader {
    std::string_view encoded_;
    std::size_t cursor_ = 0;
    std::size_t remaining_ = 0;
    uint32_t block_ = 0;
    unsigned available_ = 0;

    static uint32_t sextet(unsigned char c) {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        invalid("mesh.vertexData", "invalid base64 character");
    }
public:
    explicit PoseVertexReader(std::string_view text) : encoded_(text) {
        if (text.size() % 4) invalid("mesh.vertexData", "invalid base64 size");
        remaining_ = text.size()/4*3;
        if (!text.empty() && text.back() == '=') {
            --remaining_;
            if (text[text.size()-2] == '=') --remaining_;
        }
    }
    std::size_t remaining() const noexcept { return remaining_; }
    uint32_t byte() {
        if (!remaining_) invalid("mesh.vertexData", "truncated data");
        if (!available_) {
            const auto first = sextet(encoded_[cursor_++]);
            const auto second = sextet(encoded_[cursor_++]);
            uint32_t third = 0, fourth = 0;
            if (remaining_ >= 2) third = sextet(encoded_[cursor_+0]);
            if (remaining_ >= 3) fourth = sextet(encoded_[cursor_+1]);
            if ((remaining_ == 1 && (second & 15)) || (remaining_ == 2 && (third & 3)))
                invalid("mesh.vertexData", "noncanonical base64 padding");
            cursor_ += 2;
            block_ = (first<<18) | (second<<12) | (third<<6) | fourth;
            available_ = 3;
        }
        --remaining_;
        return (block_ >> (8*--available_)) & 255;
    }
    uint32_t varuint() {
        uint32_t value = 0;
        for (unsigned shift = 0; shift <= 28; shift += 7) {
            const auto b = byte();
            if (shift == 28 && b > 15) break;
            value |= (b & 127) << shift;
            if (!(b & 128)) {
                if (shift && b == 0) invalid("mesh.vertexData", "noncanonical integer");
                return value;
            }
        }
        invalid("mesh.vertexData", "integer overflow");
    }
    double real() {
        static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559, "pose/3 needs IEEE binary64");
        std::uint64_t bits = 0;
        for (unsigned i=0; i<64; i+=8) bits |= std::uint64_t(byte()) << i;
        double value;
        std::memcpy(&value,&bits,sizeof(value));
        if (!std::isfinite(value)) invalid("mesh.vertexData", "nonfinite binary64");
        return value;
    }
    Vec3 delta() { return {real(),real(),real()}; }
};

std::vector<std::string_view> poseDictionary(const Json& value, std::string_view field, std::size_t limit) {
    const auto& rows = array(value, field);
    if (rows.size() > limit) invalid(field, "outside size budget");
    std::unordered_set<std::string_view> unique;
    std::vector<std::string_view> ids;
    ids.reserve(rows.size());
    for (const auto& item : rows) {
        const auto& name = text(item, field);
        if (!unique.emplace(name).second) invalid(field, "duplicate ID");
        ids.emplace_back(name);
    }
    return ids;
}

Mesh readPackedMesh(const Json& doc, const packed::Mesh& geometry, const Rig& rig, OrderedIds& morph_ids) {
    if (geometry.vertices.size() > packed_pose_vertices || geometry.triangles.size() > packed_pose_triangles)
        invalid("shared geometry", "outside pose size budget");
    const auto& data = doc.at("vertexData");
    if (!data.is_string()) invalid("mesh.vertexData", "expected base64 string");
    PoseVertexReader in(data.get_ref<const std::string&>());
    if (in.remaining()/3 < geometry.vertices.size())
        invalid("mesh.vertexData", "too few bytes for the shared vertex count");
    const auto sources = poseDictionary(doc.at("sourceVertexIds"),"mesh.sourceVertexIds",geometry.vertices.size());
    const auto targetIds = poseDictionary(doc.at("morphIds"),"mesh.morphIds",in.remaining()/2);
    std::vector<std::size_t> jointOrder;
    jointOrder.reserve(rig.ids.size());
    for (const auto& [id, index] : rig.ids) jointOrder.push_back(index);

    Mesh mesh;
    mesh.vertices.reserve(geometry.vertices.size());
    mesh.source_ids.reserve(geometry.vertices.size());
    mesh.uvs.reserve(geometry.vertices.size());
    mesh.morphs.resize(morph_ids.size());
    std::vector<std::size_t> targets(targetIds.size(),0);
    std::size_t nextSource = 0, nextTarget = 0;
    for (std::size_t i = 0; i < geometry.vertices.size(); ++i) {
        const auto source = in.varuint();
        if (source >= sources.size() || source > nextSource) invalid("mesh.vertexData", "invalid source ID index");
        if (source == nextSource) ++nextSource;
        mesh.source_ids.emplace_back(sources[source]);
        const auto& v = geometry.vertices[i];
        SkinVertex skin{{v.position[0],v.position[1],v.position[2]}, {}, {v.normal[0],v.normal[1],v.normal[2]}};
        if (!std::isfinite(v.uv[0]) || !std::isfinite(v.uv[1])) invalid("shared geometry", "nonfinite UV");
        mesh.uvs.push_back({v.uv[0],v.uv[1]});

        const auto weightCount = in.varuint();
        if (weightCount > jointOrder.size() || weightCount > in.remaining()) invalid("mesh.vertexData", "invalid weight count");
        skin.influences.reserve(weightCount);
        uint32_t previousJoint = 0;
        for (uint32_t k = 0; k < weightCount; ++k) {
            const auto code = in.varuint();
            const auto joint = code >> 1;
            if (joint >= jointOrder.size() || (k && joint <= previousJoint))
                invalid("mesh.vertexData", "invalid or duplicate joint index");
            previousJoint = joint;
            skin.influences.push_back({jointOrder[joint], (code & 1) ? 1.0 : in.real()});
        }
        const auto morphCount = in.varuint();
        if (morphCount > targetIds.size() || morphCount > in.remaining()/2)
            invalid("mesh.vertexData", "invalid morph count");
        std::string_view previousTarget;
        for (uint32_t k = 0; k < morphCount; ++k) {
            const auto index = in.varuint();
            if (index >= targetIds.size() || index > nextTarget ||
                (k && targetIds[index] <= previousTarget))
                invalid("mesh.vertexData", "invalid or duplicate morph index");
            previousTarget = targetIds[index];
            if (index == nextTarget) {
                const auto slot = morph_ids.try_emplace(std::string(previousTarget), morph_ids.size()).first->second;
                if (slot == mesh.morphs.size()) mesh.morphs.emplace_back();
                targets[nextTarget++] = slot;
            }
            const auto flags = in.byte();
            if (flags > 3) invalid("mesh.vertexData", "unknown morph flags");
            auto& target = mesh.morphs[targets[index]];
            target.position_deltas.push_back((flags & 1) ? in.delta() : Vec3{});
            target.vertex_indices.push_back(i);
            if (flags & 2) {
                const auto delta = in.delta();
                if (std::max({std::abs(delta.x),std::abs(delta.y),std::abs(delta.z)}) > 9007199254740991.0)
                    invalid("mesh.vertexData", "morph normal outside safe numeric range");
                target.normal_deltas.push_back({i,delta});
            }
        }
        mesh.vertices.push_back(std::move(skin));
    }
    if (in.remaining() || nextSource != sources.size() || nextTarget != targetIds.size())
        invalid("mesh.vertexData", "trailing data or unused IDs");
    for (const auto& entry : morph_ids) {
        if (mesh.morphs[entry.second].position_deltas.empty())
            invalid("clip.morphWeights", "target not present in selected mesh: " + entry.first);
    }
    mesh.triangles.reserve(geometry.triangles.size());
    for (const auto& [a,b,c] : geometry.triangles) {
        if (std::max({a,b,c}) >= geometry.vertices.size())
            invalid("shared geometry", "triangle index outside vertex array");
        mesh.triangles.push_back({a,b,c});
    }
    return mesh;
}

struct Clips {
    std::map<std::string, std::size_t, std::less<>> names;
    std::vector<PoseClipInfo> info;
    std::vector<PreparedClip> data;
    std::size_t rest = std::numeric_limits<std::size_t>::max();

    std::size_t index(std::string_view name) const {
        const auto found = names.find(name);
        if (found == names.end()) invalid("clip", "unknown clip " + std::string(name));
        return found->second;
    }
};

void addClip(Clips& clips, OrderedIds& morph_ids, const Rig& rig, const std::string& name, const Json& doc) {
    double duration = 0;
    auto clip = readClip(doc, rig, morph_ids, duration);
    clips.names.emplace(name, clips.data.size());
    clips.info.push_back({name, duration, readMarkers(doc, duration)});
    clips.data.push_back(std::move(clip));
}

std::size_t lookup(const OrderedIds& ids, std::string_view name, std::string_view field) {
    const auto it = ids.find(name);
    if (it == ids.end()) invalid(field, "unknown ID " + std::string(name));
    return it->second;
}

enum class Comparison { Eq, Ne, Lt, Le, Gt, Ge };
struct Condition {
    std::size_t parameter;
    Comparison op;
    GraphParameter value;

    bool matches(const GraphParameter& actual) const {
        switch (op) {
            case Comparison::Eq: return actual == value;
            case Comparison::Ne: return actual != value;
            case Comparison::Lt: return actual < value;
            case Comparison::Le: return actual <= value;
            case Comparison::Gt: return actual > value;
            case Comparison::Ge: return actual >= value;
        }
        return false;
    }
};
struct Transition {
    std::size_t to;
    double fade;
    std::vector<Condition> conditions;
};
struct State {
    std::string name;
    std::size_t clip;
    Playback playback;
    std::vector<Transition> edges;
};
struct Graph {
    OrderedIds parameters;
    std::vector<GraphParameter> defaults;
    std::vector<State> states;
    std::size_t initial = 0;
};

GraphParameter parameter(const Json& value, std::string_view field) {
    if (value.is_boolean()) return value.get<bool>();
    return number(value, field);
}

Graph readGraph(const Json& doc, const Clips& clips) {
    object(doc, "graph", {"initial", "parameters", "states", "transitions"});
    Graph graph;
    const auto& parameters = doc.at("parameters");
    if (!parameters.is_object()) invalid("graph.parameters", "expected an object");
    for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        graph.parameters.emplace(text(Json(it.key()), "parameter name"), graph.defaults.size());
        graph.defaults.push_back(parameter(it.value(), "parameter default"));
    }
    const auto& states = doc.at("states");
    if (!states.is_object() || states.empty()) invalid("graph.states", "expected a nonempty object");
    OrderedIds indices;
    for (auto it = states.begin(); it != states.end(); ++it) {
        const auto& state = it.value();
        object(state, "graph state", {"clip", "loop"});
        if (state.contains("loop") && !state.at("loop").is_boolean()) invalid("graph state.loop", "expected boolean");
        indices.emplace(text(Json(it.key()), "state name"), graph.states.size());
        graph.states.push_back({it.key(), clips.index(text(state.at("clip"), "state.clip")),
                                state.value("loop", false) ? Playback::Loop : Playback::Clamp, {}});
    }
    graph.initial = lookup(indices, text(doc.at("initial"), "graph.initial"), "graph.initial");
    for (const auto& edge : array(doc.at("transitions"), "graph.transitions")) {
        object(edge, "transition", {"from", "to", "fade", "conditions"});
        const auto from = lookup(indices, text(edge.at("from"), "transition.from"), "transition.from");
        const auto to = lookup(indices, text(edge.at("to"), "transition.to"), "transition.to");
        const double fade = number(edge.at("fade"), "transition.fade");
        if (from == to || fade < 0) invalid("transition", "self edge or negative fade");
        Transition transition{to, fade, {}};
        for (const auto& condition : array(edge.at("conditions"), "transition.conditions")) {
            object(condition, "condition", {"parameter", "op", "value"});
            const auto id = lookup(graph.parameters, text(condition.at("parameter"), "condition.parameter"),
                                   "condition.parameter");
            const auto value = parameter(condition.at("value"), "condition.value");
            const auto& op = text(condition.at("op"), "condition.op");
            constexpr std::array<std::string_view, 6> operators{"eq", "ne", "lt", "le", "gt", "ge"};
            const auto match = std::find(operators.begin(), operators.end(), op);
            if (match == operators.end() || value.index() != graph.defaults[id].index() ||
                (std::holds_alternative<bool>(value) && match - operators.begin() >= 2)) {
                invalid("condition", "unknown operator or incompatible parameter type");
            }
            transition.conditions.push_back({id, static_cast<Comparison>(match - operators.begin()), value});
        }
        graph.states[from].edges.push_back(std::move(transition));
    }
    return graph;
}

struct IkConstraints {
    OrderedIds indices;
    std::vector<detail::IkChain> chains;
    std::vector<std::optional<detail::IkGoal>> defaults;
};

IkConstraints readIk(const Json& doc, const Rig& rig) {
    IkConstraints result;
    for (const auto& entry : array(doc, "ik")) {
        object(entry, "IK constraint", {"id", "root", "mid", "tip", "target", "pole"});
        const auto& id = text(entry.at("id"), "ik.id");
        const detail::IkChain chain{
            resolveId(rig.ids, text(entry.at("root"), "ik.root"), "ik.root"),
            resolveId(rig.ids, text(entry.at("mid"), "ik.mid"), "ik.mid"),
            resolveId(rig.ids, text(entry.at("tip"), "ik.tip"), "ik.tip")
        };
        const auto& joints = rig.skeleton->joints();
        if (joints[chain.mid].parent != static_cast<int>(chain.root) ||
            joints[chain.tip].parent != static_cast<int>(chain.mid)) {
            invalid("ik", "expected a direct root -> mid -> tip chain");
        }
        if (!result.indices.emplace(id, result.chains.size()).second) invalid("ik.id", "duplicate ID " + id);
        if (entry.contains("target") != entry.contains("pole")) invalid("ik", "target and pole are a pair");
        std::optional<detail::IkGoal> goal;
        if (entry.contains("target")) {
            goal = detail::IkGoal{vec3(entry.at("target"), "ik.target"), vec3(entry.at("pole"), "ik.pole")};
        }
        result.chains.push_back(chain);
        result.defaults.push_back(goal);
    }
    return result;
}

bool finitePoint(Vec3 p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

double advanceClock(double time, double delta, double duration, Playback playback) {
    if (playback == Playback::Clamp) return time + std::min(delta, duration - time);
    if (duration == 0) return 0;
    const double wrapped_delta = std::fmod(delta, duration);
    const double remainder = duration - time;
    const double advanced = wrapped_delta >= remainder ? wrapped_delta - remainder : time + wrapped_delta;
    return advanced < duration ? advanced : 0;
}

Json parse(std::string_view json, std::string_view label) {
    if (json.empty()) invalid(label, "empty JSON input");
    try {
        return Json::parse(json.begin(), json.end());
    } catch (const Json::exception& error) {
        invalid(label, error.what());
    }
}

void accumulateMorphs(const PreparedClip& clip, double time, double factor, std::vector<double>& weights) {
    if (factor == 0) return;
    for (const auto& channel : clip.channels) {
        weights[channel.target] += factor * sampleMorph(channel.keys, time);
    }
}

std::shared_ptr<const PoseAsset> requireAsset(std::shared_ptr<const PoseAsset> asset) {
    if (!asset) throw std::invalid_argument("missing pose asset");
    return asset;
}

} // namespace

struct PoseAsset::Data {
    std::string rig_id;
    std::shared_ptr<const Skeleton> skeleton;
    OrderedIds joint_ids;
    SkinBinding skin;
    std::vector<std::string> source_ids;
    std::vector<PoseUV> uvs;
    std::vector<PoseTriangle> triangles;
    Clips clips;
    OrderedIds morph_ids;
    Graph graph;
    IkConstraints ik;

    Data(Rig rig, BindingMatrices binding, Mesh mesh, Clips prepared_clips, OrderedIds morph_names,
         Graph prepared_graph, IkConstraints prepared_ik)
        : rig_id(std::move(rig.id)), skeleton(std::move(rig.skeleton)), joint_ids(std::move(rig.ids)),
          skin(skeleton, binding.model_from_rig, std::move(binding.inverse_bind),
               std::move(mesh.vertices), std::move(mesh.morphs)),
          source_ids(std::move(mesh.source_ids)), uvs(std::move(mesh.uvs)),
          triangles(std::move(mesh.triangles)), clips(std::move(prepared_clips)), morph_ids(std::move(morph_names)),
          graph(std::move(prepared_graph)), ik(std::move(prepared_ik)) {}
};

namespace {
std::shared_ptr<const PoseAsset::Data> prepare(const Json& mesh, const Json& rig_doc, const Json& skin_doc,
                                              const Json& clip_docs, const Json* rest, bool single_clip,
                                              const Json* graph_doc = nullptr, const Json* ik_doc = nullptr,
                                              bool allow_normal_morphs = true, const packed::Mesh* shared = nullptr) {
    auto rig = readRig(rig_doc);
    auto binding = readBinding(skin_doc, rig, text(mesh.at("path"), "mesh.path"));
    OrderedIds morph_ids;
    Clips clips;
    if (single_clip) {
        addClip(clips, morph_ids, rig, "clip", clip_docs);
    } else {
        if (!clip_docs.is_object()) invalid("pose.clips", "expected an object keyed by clip name");
        for (auto it = clip_docs.begin(); it != clip_docs.end(); ++it) {
            addClip(clips, morph_ids, rig, text(Json(it.key()), "pose clip name"), it.value());
        }
        if (rest) clips.rest = clips.index(text(*rest, "pose.restClip"));
    }
    auto graph = graph_doc ? readGraph(*graph_doc, clips) : Graph{};
    auto ik = ik_doc ? readIk(*ik_doc, rig) : IkConstraints{};
    auto geometry = shared ? readPackedMesh(mesh, *shared, rig, morph_ids) : readMesh(mesh, rig, morph_ids, allow_normal_morphs);
    return std::make_shared<const PoseAsset::Data>(std::move(rig), std::move(binding),
                                                   std::move(geometry), std::move(clips), std::move(morph_ids),
                                                   std::move(graph), std::move(ik));
}
} // namespace

PoseAsset::PoseAsset(std::shared_ptr<const Data> data) : data_(std::move(data)) {}
const std::vector<PoseUV>& PoseAsset::uvs() const noexcept { return data_->uvs; }
const std::vector<PoseTriangle>& PoseAsset::triangles() const noexcept { return data_->triangles; }
const std::vector<std::string>& PoseAsset::sourceVertexIds() const noexcept { return data_->source_ids; }
const std::vector<PoseClipInfo>& PoseAsset::clips() const noexcept { return data_->clips.info; }
bool PoseAsset::hasGraph() const noexcept { return !data_->graph.states.empty(); }
const std::shared_ptr<const Skeleton>& PoseAsset::skeleton() const noexcept { return data_->skeleton; }
const Mat4& PoseAsset::modelFromRig() const noexcept { return data_->skin.modelFromRig(); }

bool PoseAsset::sharesRigSpace(const PoseAsset& other) const noexcept {
    if (this == &other) return true;
    if (data_->rig_id != other.data_->rig_id || modelFromRig().elements != other.modelFromRig().elements ||
        data_->joint_ids != other.data_->joint_ids) return false;
    const auto& a = skeleton()->joints();
    const auto& b = other.skeleton()->joints();
    const auto vec = [](Vec3 x, Vec3 y) { return x.x == y.x && x.y == y.y && x.z == y.z; };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](const Joint& x, const Joint& y) {
        const auto r = x.rest.rotation, s = y.rest.rotation;
        return x.parent == y.parent && vec(x.rest.translation, y.rest.translation) &&
            vec(x.rest.scale, y.rest.scale) &&
            ((r.x == s.x && r.y == s.y && r.z == s.z && r.w == s.w) ||
             (r.x == -s.x && r.y == -s.y && r.z == -s.z && r.w == -s.w));
    });
}

std::optional<std::size_t> PoseAsset::jointIndex(std::string_view id) const noexcept {
    const auto found = data_->joint_ids.find(id);
    if (found == data_->joint_ids.end()) return std::nullopt;
    return found->second;
}

std::optional<GraphParameter> PoseAsset::graphParameterDefault(std::string_view name) const noexcept {
    const auto found = data_->graph.parameters.find(name);
    if (found == data_->graph.parameters.end()) return std::nullopt;
    return data_->graph.defaults[found->second];
}
bool PoseAsset::hasIk(std::string_view id) const noexcept { return data_->ik.indices.find(id) != data_->ik.indices.end(); }
bool PoseAsset::hasMorph(std::string_view id) const noexcept { return data_->morph_ids.find(id) != data_->morph_ids.end(); }

ClipMarkerCursor::ClipMarkerCursor(std::shared_ptr<const PoseAsset> asset, std::string_view clip, Playback playback)
    : asset_(requireAsset(std::move(asset))), clip_(asset_->data_->clips.index(clip)), playback_(playback) {
    if (playback != Playback::Clamp && playback != Playback::Loop) throw std::invalid_argument("marker cursor: invalid playback mode");
}

void ClipMarkerCursor::seek(double elapsedSeconds) {
    if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0) {
        throw std::invalid_argument("marker cursor: expected finite nonnegative elapsed seconds");
    }
    elapsed_ = elapsedSeconds;
    fresh_ = false;
}

ClipMarkerBatch ClipMarkerCursor::advance(double elapsedSeconds) {
    ClipMarkerBatch result;
    if (cancelled_ || !asset_) return result;
    if (!std::isfinite(elapsedSeconds) || elapsedSeconds < elapsed_) {
        throw std::invalid_argument("marker cursor: advance requires finite nondecreasing elapsed seconds");
    }
    const auto& clips = asset_->data_->clips;
    const auto& info = clips.info[clip_];
    const double previous = elapsed_;
    const bool fresh = fresh_;
    elapsed_ = elapsedSeconds;
    fresh_ = false;
    if (info.markers.empty() || (!fresh && previous == elapsedSeconds)) return result;

    const auto emitRange = [&](double exclusive, double inclusive) {
        const auto& markers = info.markers;
        auto mark = std::upper_bound(markers.begin(), markers.end(), exclusive,
                                     [](double t, const ClipMarker& entry) { return t < entry.time; });
        while (mark != markers.end() && mark->time <= inclusive) {
            if (result.count == result.names.size()) {
                result.overflow = true;
                break;
            }
            result.names[result.count++] = mark++->name;
        }
    };
    const auto& clock = clips.data[clip_].skeleton;
    const double phase = clock.sampleTime(elapsedSeconds, playback_);
    const double prior_phase = clock.sampleTime(previous, playback_);
    if (playback_ != Playback::Loop || info.duration == 0) {
        emitRange(fresh ? -1 : prior_phase, phase);
        return result;
    }

    // After subtracting the phase change, the elapsed change is a whole
    // number of cycles. Avoid subtracting huge absolute cycle indices or
    // ever converting an unbounded quotient to an integer.
    const double duration = info.duration;
    const double span = (elapsedSeconds - previous) / duration;
    constexpr auto cycle_budget = max_clip_marker_hits + 2;
    const auto cycles = span >= cycle_budget ? cycle_budget :
        static_cast<std::size_t>(std::round(span + (prior_phase - phase) / duration));
    if (cycles == 0) {
        emitRange(fresh ? -1 : prior_phase, phase);
    } else {
        emitRange(fresh ? -1 : prior_phase, duration);
        for (std::size_t cycle = 1; cycle < cycles && !result.overflow; ++cycle) {
            emitRange(-1, duration);
        }
        if (!result.overflow) emitRange(-1, phase);
    }
    return result;
}

void PoseInstance::setMorphOverride(std::string_view id, std::optional<double> weight) {
    const auto index = lookup(asset_->data_->morph_ids, id, "morph");
    if (weight && !std::isfinite(*weight)) invalid("morph", "expected finite weight");
    morph_overrides_[index] = weight;
    graph_sample_valid_ = false;
}

void PoseInstance::refresh() {
    // Sample times were normalized by the original clip evaluation. Preserve
    // clocks and replay from the source, never from an already solved IK pose.
    const auto previous = last_sample_;
    if (previous.second) {
        blendClips(*previous.first, previous.first_time, Playback::Clamp,
                   *previous.second, previous.second_time, Playback::Clamp, previous.alpha);
    } else if (previous.first) {
        sampleClip(*previous.first, previous.first_time, Playback::Clamp);
    } else {
        sampleRest();
    }
}

void PoseInstance::swapState(PoseInstance& staged) noexcept {
    // The player only commits a snapshot copied from this occurrence.
    using std::swap;
    swap(last_sample_, staged.last_sample_);
    swap(graph_sample_valid_, staged.graph_sample_valid_);
    swap(morph_overrides_, staged.morph_overrides_);
    swap(clock_, staged.clock_);
    swap(parameters_, staged.parameters_);
    swap(goals_, staged.goals_);
    swap(pose_, staged.pose_);
    swap(morph_weights_, staged.morph_weights_);
    swap(published_pose_, staged.published_pose_);
    swap(published_morph_weights_, staged.published_morph_weights_);
    swap(palette_, staged.palette_);
    swap(positions_, staged.positions_);
    swap(normals_, staged.normals_);
}

std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view compiled_json) {
    const auto doc = parse(compiled_json, "compiled pose");
    object(doc, "pose", {"format", "mesh", "rig", "skin", "clips", "restClip", "graph", "ik"});
    if (doc.at("format") == "domiro.pose/3") invalid("pose", "domiro.pose/3 requires explicit shared geometry");
    const bool version2 = doc.at("format") == "domiro.pose/2";
    if (!version2) expectFormat(doc, "domiro.pose/1");
    const Json* rest = doc.contains("restClip") ? &doc.at("restClip") : nullptr;
    return std::shared_ptr<const PoseAsset>(new PoseAsset(prepare(
        doc.at("mesh"), doc.at("rig"), doc.at("skin"), doc.at("clips"), rest, false,
        doc.contains("graph") ? &doc.at("graph") : nullptr, doc.contains("ik") ? &doc.at("ik") : nullptr, version2)));
}

namespace {
Json parsePackedPose(std::string_view input, std::string_view geometrySha256) {
    if (input.size() > packed_pose_bytes) invalid("pose", "outside size budget");
    auto doc = parse(input,"compiled packed pose");
    object(doc,"pose",{"format","mesh","rig","skin","clips","restClip","graph","ik"});
    expectFormat(doc,"domiro.pose/3");
    const auto& mesh = doc.at("mesh");
    object(mesh,"mesh",{"path","geometrySha256","meshIndex","sourceVertexIds","morphIds","vertexData"});
    if (geometrySha256.size() != 64 || geometrySha256.find_first_not_of("0123456789abcdef") != std::string_view::npos ||
        text(mesh.at("geometrySha256"),"mesh.geometrySha256") != geometrySha256)
        invalid("mesh.geometrySha256", "shared geometry digest mismatch");
    return doc;
}

std::uint32_t boundMeshIndex(const Json& doc) {
    const auto& value = doc.at("mesh").at("meshIndex");
    if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0) ||
        value.get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max())
        invalid("mesh.meshIndex","expected uint32");
    return value.get<std::uint32_t>();
}

std::shared_ptr<const PoseAsset::Data> preparePacked(const Json& doc, const packed::Mesh& mesh) {
    const auto* rest = doc.contains("restClip") ? &doc.at("restClip") : nullptr;
    return prepare(doc.at("mesh"), doc.at("rig"), doc.at("skin"), doc.at("clips"), rest, false,
        doc.contains("graph") ? &doc.at("graph") : nullptr, doc.contains("ik") ? &doc.at("ik") : nullptr, true, &mesh);
}
} // namespace

std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view compiled_json, const packed::Mesh& mesh,
                                                 std::string_view geometrySha256, std::uint32_t meshIndex) {
    const auto doc = parsePackedPose(compiled_json,geometrySha256);
    if (boundMeshIndex(doc) != meshIndex) invalid("mesh.meshIndex","shared geometry mesh index mismatch");
    return std::shared_ptr<const PoseAsset>(new PoseAsset(preparePacked(doc,mesh)));
}

std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view compiled_json, const std::vector<packed::Mesh>& meshes,
                                                 std::string_view geometrySha256) {
    const auto doc = parsePackedPose(compiled_json,geometrySha256);
    const auto index = boundMeshIndex(doc);
    if (index >= meshes.size()) invalid("mesh.meshIndex", "outside shared geometry mesh array");
    return std::shared_ptr<const PoseAsset>(new PoseAsset(preparePacked(doc,meshes[index])));
}

std::shared_ptr<const PoseAsset> preparePoseAsset(std::string_view mesh_json, std::string_view rig_json,
                                                 std::string_view skin_json, std::string_view clip_json,
                                                 std::string_view mesh_path) {
    const auto mesh = parse(mesh_json, "mesh JSON");
    return std::shared_ptr<const PoseAsset>(new PoseAsset(prepare(
        selectMesh(mesh, mesh_path), parse(rig_json, "rig JSON"), parse(skin_json, "skin JSON"),
        parse(clip_json, "clip JSON"), nullptr, true)));
}

PoseInstance::PoseInstance(std::shared_ptr<const PoseAsset> asset)
    : asset_(requireAsset(std::move(asset))), pose_(asset_->data_->skeleton),
      morph_weights_(asset_->data_->morph_ids.size()), published_pose_(asset_->data_->skeleton),
      published_morph_weights_(asset_->data_->morph_ids.size()) {
    const auto& data = *asset_->data_;
    morph_overrides_.resize(data.morph_ids.size());
    parameters_ = data.graph.defaults;
    goals_.reserve(data.ik.defaults.size());
    for (const auto& goal : data.ik.defaults) {
        goals_.push_back(goal ? std::optional<IkGoal>{{goal->target, goal->pole}} : std::nullopt);
    }
    if (asset_->hasGraph()) {
        clock_.state = data.graph.initial;
        const auto& initial = data.graph.states[clock_.state];
        sampleClip(initial.clip, 0, initial.playback);
        graph_sample_valid_ = true;
    } else {
        sampleRest();
    }
}

void PoseInstance::sampleRest() {
    graph_sample_valid_ = false;
    const auto& data = *asset_->data_;
    if (data.clips.rest != std::numeric_limits<std::size_t>::max()) {
        sampleClip(data.clips.rest, 0, Playback::Clamp);
        return;
    }
    pose_.resetToRest();
    std::fill(morph_weights_.begin(), morph_weights_.end(), 0);
    deform();
    last_sample_ = {};
}

void PoseInstance::sample(std::string_view clip, double seconds, Playback playback) {
    sampleClip(asset_->data_->clips.index(clip), seconds, playback);
}

void PoseInstance::sampleClip(std::size_t clip, double seconds, Playback playback) {
    sampleClipAt(clip, asset_->data_->clips.data[clip].skeleton.sampleTime(seconds, playback));
}

void PoseInstance::sampleClipAt(std::size_t clip, double time) {
    graph_sample_valid_ = false;
    const auto& selected = asset_->data_->clips.data[clip];
    pose_.sample(selected.skeleton, time);
    std::fill(morph_weights_.begin(), morph_weights_.end(), 0);
    accumulateMorphs(selected, time, 1, morph_weights_);
    deform();
    last_sample_ = {clip, std::nullopt, time, 0, 0};
}

void PoseInstance::sampleBlend(std::string_view first, double first_time, std::string_view second,
                               double second_time, double alpha, Playback playback) {
    const auto& clips = asset_->data_->clips;
    blendClips(clips.index(first), first_time, playback, clips.index(second), second_time, playback, alpha);
}

void PoseInstance::blendClips(std::size_t first, double first_time, Playback first_playback,
                              std::size_t second, double second_time, Playback second_playback, double alpha) {
    graph_sample_valid_ = false;
    const auto& clips = asset_->data_->clips.data;
    const auto& a = clips[first];
    const auto& b = clips[second];
    const double ta = a.skeleton.sampleTime(first_time, first_playback);
    const double tb = b.skeleton.sampleTime(second_time, second_playback);
    pose_.sampleBlend(a.skeleton, ta, b.skeleton, tb, alpha);
    std::fill(morph_weights_.begin(), morph_weights_.end(), 0);
    accumulateMorphs(a, ta, 1 - alpha, morph_weights_);
    accumulateMorphs(b, tb, alpha, morph_weights_);
    deform();
    last_sample_ = {first, second, ta, tb, alpha};
}

void PoseInstance::deform() {
    const auto& data = *asset_->data_;
    for (std::size_t i = 0; i < goals_.size(); ++i) {
        if (!goals_[i]) continue;
        try {
            detail::solveTwoBone(pose_, data.ik.chains[i], {goals_[i]->target, goals_[i]->pole});
        } catch (const std::invalid_argument& error) {
            const auto id = std::find_if(data.ik.indices.begin(), data.ik.indices.end(),
                                         [i](const auto& entry) { return entry.second == i; });
            throw PoseEvaluationError("ik " + id->first + ": " + error.what());
        }
    }
    for (std::size_t i = 0; i < morph_overrides_.size(); ++i) {
        if (morph_overrides_[i]) morph_weights_[i] = *morph_overrides_[i];
    }
    data.skin.evaluate(pose_, morph_weights_, palette_, positions_);
    data.skin.evaluateNormals(palette_, morph_weights_, normals_);
    // All fallible evaluation precedes publication. Exchange preallocated
    // scratch so failed samples cannot change the externally visible source.
    std::swap(published_pose_, pose_);
    published_morph_weights_.swap(morph_weights_);
}

void PoseInstance::evaluatePose(const SkeletonInstance& override_pose,
                                std::vector<Mat4>& palette, std::vector<Vec3>& positions) const {
    asset_->data_->skin.evaluate(override_pose, published_morph_weights_, palette, positions);
}

void PoseInstance::evaluatePoseNormals(const SkeletonInstance& override_pose,
                                       std::vector<Mat4>& palette, std::vector<Vec3>& normals) const {
    const auto& skin = asset_->data_->skin;
    skin.makePalette(override_pose, palette);
    skin.evaluateNormals(palette, published_morph_weights_, normals);
}

std::string_view PoseInstance::graphState() const noexcept {
    if (!asset_->hasGraph()) return {};
    return asset_->data_->graph.states[clock_.state].name;
}

void PoseInstance::setGraphParameter(std::string_view name, GraphParameter value) {
    const auto index = lookup(asset_->data_->graph.parameters, name, "graph parameter");
    const auto* numeric = std::get_if<double>(&value);
    if (value.index() != parameters_[index].index() || (numeric && !std::isfinite(*numeric))) {
        invalid("graph parameter", "wrong type or non-finite value");
    }
    parameters_[index] = value;
    graph_sample_valid_ = false;
}

void PoseInstance::stepGraph(double delta_seconds) {
    stepGraphChanged(delta_seconds);
}

bool PoseInstance::stepGraphChanged(double delta_seconds) {
    if (!asset_->hasGraph()) invalid("graph", "asset has no graph");
    if (!std::isfinite(delta_seconds) || delta_seconds < 0) invalid("graph delta", "expected nonnegative finite seconds");
    const auto& data = *asset_->data_;
    const auto& graph = data.graph;
    auto next = clock_;
    if (next.fade == 0) {
        for (const auto& edge : graph.states[next.state].edges) {
            if (!std::all_of(edge.conditions.begin(), edge.conditions.end(),
                             [this](const Condition& c) { return c.matches(parameters_[c.parameter]); })) continue;
            next.previous = next.state;
            next.previous_time = next.time;
            next.state = edge.to;
            next.time = 0;
            next.fade = edge.fade;
            next.elapsed = 0;
            break;
        }
    }
    const auto& current = graph.states[next.state];
    next.time = advanceClock(next.time, delta_seconds, data.clips.info[current.clip].duration, current.playback);
    if (next.fade > 0) {
        next.elapsed += std::min(delta_seconds, next.fade - next.elapsed);
        if (next.elapsed >= next.fade) next.fade = 0;
    }
    if (next.fade > 0) {
        const auto& previous = graph.states[next.previous];
        next.previous_time = advanceClock(next.previous_time, delta_seconds, data.clips.info[previous.clip].duration,
                                          previous.playback);
        blendClips(previous.clip, next.previous_time, previous.playback,
                   current.clip, next.time, current.playback, next.elapsed / next.fade);
    } else {
        const auto time = data.clips.data[current.clip].skeleton.sampleTime(next.time, current.playback);
        // Do not reuse across a transition, including cuts between states
        // sharing the same clip or a fade that just reached its endpoint.
        if (graph_sample_valid_ && clock_.fade == 0 && next.state == clock_.state &&
            last_sample_.first == current.clip && time == last_sample_.first_time) {
            clock_ = next;
            return false;
        }
        sampleClipAt(current.clip, time);
        graph_sample_valid_ = true;
    }
    clock_ = next;
    return true;
}

void PoseInstance::setIkGoal(std::string_view id, Vec3 target, Vec3 pole) {
    const auto index = lookup(asset_->data_->ik.indices, id, "IK");
    if (!finitePoint(target) || !finitePoint(pole)) invalid("IK", "target and pole must be finite rig-space points");
    goals_[index] = IkGoal{target, pole};
    graph_sample_valid_ = false;
}

void PoseInstance::clearIkGoal(std::string_view id) {
    goals_[lookup(asset_->data_->ik.indices, id, "IK")].reset();
    graph_sample_valid_ = false;
}
} // namespace domiro::animation
