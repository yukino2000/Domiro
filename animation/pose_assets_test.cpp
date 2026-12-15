// SPDX-License-Identifier: MIT
#include "pose_assets.hpp"
#include "../runtime/packed_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace domiro::animation;

constexpr auto fixture = R"json(
{
  "format":"domiro.pose/1",
  "mesh":{
    "path":"tail.mesh.json",
    "vertices":[
      {"sourceVertexId":"base","position":[13,0,0],"uv":[0,0],"weights":{"root":1}},
      {"sourceVertexId":"tip","position":[14,0,0],"uv":[1,0],"weights":{"root":1},"morphs":{"curl":[0,2,0]}},
      {"sourceVertexId":"corner","position":[13,1,0],"uv":[0,1]},
      {"sourceVertexId":"tip","position":[14,0,0],"uv":[1,1],"weights":{"root":1},"morphs":{"curl":[0,2,0]}},
      {"sourceVertexId":"edge","position":[14,1,0],"uv":[1,0.5]}
    ],
    "triangles":[{"faceId":"first","indices":[0,1,2]},{"faceId":"second","indices":[2,3,4]}]
  },
  "rig":{"format":"domiro.rig/1","id":"tail","joints":[{"id":"root","parent":null,"rest":{"translation":[3,0,0]}}]},
  "skin":{"format":"domiro.skin/1","rig":"tail","mesh":"tail.mesh.json",
          "modelFromRig":[1,0,0,10, 0,1,0,0, 0,0,1,0, 0,0,0,1],
          "inverseBind":{"root":[1,0,0,-13, 0,1,0,0, 0,0,1,0, 0,0,0,1]}},
  "clips":{
    "idle":{"format":"domiro.clip/1","rig":"tail","duration":0,"tracks":[],
            "markers":[{"time":0,"name":"idle-start"}],
            "morphWeights":{"curl":[{"time":0,"value":0.25}]}},
    "reach":{"format":"domiro.clip/1","rig":"tail","duration":2,
             "markers":[{"time":0,"name":"start"},{"time":0.25,"name":"ready"},
                        {"time":0.25,"name":"hand"},{"time":1,"name":"hold"},{"time":2,"name":"end"}],
             "tracks":[{"joint":"root","translation":[{"time":0,"value":[3,0,0]},{"time":2,"value":[7,0,0]}]}],
             "morphWeights":{"curl":[{"time":0,"value":0.5},{"time":2,"value":1.5}]}},
    "raise":{"format":"domiro.clip/1","rig":"tail","duration":2,
             "markers":[{"time":0,"name":"raise-start"},{"time":0.5,"name":"ready"}],
             "tracks":[{"joint":"root","translation":[{"time":0,"value":[3,0,0]},{"time":2,"value":[3,4,0]}]}]}
  },
  "restClip":"idle"
}
)json";

void expectNear(Vec3 actual, Vec3 expected, const char* message) {
    if (!(std::abs(actual.x - expected.x) < 1e-10 && std::abs(actual.y - expected.y) < 1e-10 &&
          std::abs(actual.z - expected.z) < 1e-10)) throw std::runtime_error(message);
}

void testPersistentPose() {
    // A temporary input proves that clocks/channels do not borrow the JSON bytes.
    auto asset = preparePoseAsset(std::string(fixture));
    const auto uvs = asset->uvs();
    const auto triangles = asset->triangles();
    if (uvs.at(1) != PoseUV{1,0} || uvs.at(3) != PoseUV{1,1} ||
        asset->sourceVertexIds().at(1) != "tip" || asset->sourceVertexIds().at(3) != "tip" ||
        triangles != std::vector<PoseTriangle>{{0,1,2}, {2,3,4}}) {
        throw std::runtime_error("compiled UV seam, source IDs or triangle winding changed");
    }
    PoseInstance a(asset), b(asset);
    asset.reset(); // instances retain shared ownership of the prepared data
    expectNear(a.positions().at(1), {14,0.5,0}, "authored default rest morph not sampled");
    const auto* position_buffer = a.positions().data();
    a.sample("reach", 1);
    expectNear(a.positions().at(1), {16,2,0}, "clip A interpolation failed");
    expectNear(a.positions().at(3), {16,2,0}, "UV seam position not deformed consistently");
    expectNear(a.positions().at(2), {13,1,0}, "sparse morph leaked to an unrelated unweighted vertex");
    expectNear(b.positions().at(1), {14,0.5,0}, "frame A changed frame B");
    b.sample("raise", 0.5);
    expectNear(b.positions().at(1), {14,1,0}, "clip without morph channels retained animated/rest morphs");
    expectNear(a.positions().at(1), {16,2,0}, "frame B changed frame A");
    a.sampleBlend("reach", -1, "raise", 2.5, 0.25, Playback::Loop);
    expectNear(a.positions().at(1), {15.5,1.75,0}, "independent clocks or joint/morph blend failed");
    expectNear(a.positions().at(3), {15.5,1.75,0}, "blended UV seam position drifted");
    expectNear(b.positions().at(1), {14,1,0}, "blend A changed B");
    a.sampleRest();
    expectNear(a.positions().at(1), {14,0.5,0}, "reset did not restore authored default");
    if (a.positions().data() != position_buffer) throw std::runtime_error("steady sampling replaced the position buffer");
}

void testImplicitRest() {
    std::string json(fixture);
    constexpr std::string_view rest_field = ",\n  \"restClip\":\"idle\"";
    json.erase(json.find(rest_field), rest_field.size());
    PoseInstance pose(preparePoseAsset(json));
    expectNear(pose.positions().at(1), {14,0,0}, "missing restClip did not use rig rest and zero morphs");
    pose.sample("reach", 1);
    pose.sampleRest();
    expectNear(pose.positions().at(1), {14,0,0}, "implicit rest reset kept a prior pose or morph");
}

void expectMarkers(const ClipMarkerBatch& batch, std::initializer_list<std::string_view> names) {
    if (batch.overflow || batch.count != names.size() ||
        !std::equal(names.begin(), names.end(), batch.names.begin())) {
        throw std::runtime_error("wrong clip marker sequence");
    }
}

void testMarkerPlayback() {
    // Only compiled envelope bytes are used. Sampling/seeking does not deliver
    // or consume markers, even when sampling exactly at authored key times.
    const auto asset = preparePoseAsset(std::string(fixture));
    PoseInstance a(asset), b(asset);
    a.sample("reach", 1);
    expectNear(a.positions().at(1), {16,2,0}, "markers changed clip sampling");
    ClipMarkerCursor first(asset, "reach", Playback::Loop), second(asset, "reach");
    expectMarkers(first.advance(0), {"start"});
    expectMarkers(first.advance(0), {});
    expectMarkers(first.advance(1), {"ready", "hand", "hold"});
    a.sample("reach", 1, Playback::Loop);
    expectMarkers(first.advance(1), {});
    expectNear(b.positions().at(1), {14,0.5,0}, "first playback changed second instance");
    expectMarkers(second.advance(0.25), {"start", "ready", "hand"});
    b.sample("reach", 0.25);
    expectNear(b.positions().at(1), {14.5,1.25,0}, "second playback sampled the wrong time");
    expectMarkers(first.advance(2), {"end", "start"});
    expectMarkers(first.advance(2.25), {"ready", "hand"});
    expectMarkers(first.advance(6.25), {"hold","end","start","ready","hand","hold","end","start","ready","hand"});

    second.seek(1); // Skip hold without emitting it; clamped end remains once.
    expectMarkers(second.advance(1), {});
    expectMarkers(second.advance(3), {"end"});
    expectMarkers(second.advance(13), {});
    second.cancel();
    second.seek(0);
    expectMarkers(second.advance(2), {});
    first = ClipMarkerCursor(asset, "raise");
    expectMarkers(first.advance(0.5), {"raise-start", "ready"});
    expectMarkers(first.advance(2), {});
    first = ClipMarkerCursor(asset, "raise"); // replay starts from zero
    expectMarkers(first.advance(0.5), {"raise-start", "ready"});

    ClipMarkerCursor instant(asset, "idle", Playback::Loop);
    expectMarkers(instant.advance(10), {"idle-start"});
    expectMarkers(instant.advance(100), {});
    ClipMarkerCursor skipped_start(asset, "reach");
    skipped_start.seek(0);
    expectMarkers(skipped_start.advance(0.25), {"ready", "hand"});
}

void testMarkerLimits() {
    const auto asset = preparePoseAsset(fixture);
    ClipMarkerCursor loop(asset, "reach", Playback::Loop);
    constexpr double large = 0x1p52;
    const auto batch = loop.advance(large);
    if (!batch.overflow || batch.count != max_clip_marker_hits || batch.names[0] != "start" ||
        batch.names[1] != "ready" || batch.names[4] != "end" || batch.names[5] != "start" ||
        batch.names.back() != "start") throw std::runtime_error("unbounded or unstable marker catch-up");
    expectMarkers(loop.advance(large), {});
    expectMarkers(loop.advance(large + 1), {"ready", "hand", "hold"});
    try {
        loop.advance(large);
        throw std::runtime_error("nonmonotonic marker advance accepted");
    } catch (const std::invalid_argument&) {}
    expectMarkers(loop.advance(large + 2), {"end", "start"});

    const auto rejects = [](std::string_view replacement) {
        std::string json(fixture);
        constexpr std::string_view marker = "{\"time\":0,\"name\":\"start\"}";
        json.replace(json.find(marker), marker.size(), replacement);
        try {
            preparePoseAsset(json);
        } catch (const std::exception&) {
            return;
        }
        throw std::runtime_error("invalid marker timeline accepted");
    };
    rejects("{\"time\":-1,\"name\":\"negative\"}");
    rejects("{\"time\":3,\"name\":\"past end\"}");
    rejects("{\"time\":0.3,\"name\":\"out of order\"}");
    rejects("{\"time\":0,\"name\":\"\"}");
    rejects("{\"time\":0,\"name\":\"a\" ,\"unexpected\":true}");
    rejects("{\"time\":0,\"name\":\"start\"},{\"time\":0,\"name\":\"start\"}");
    std::string excessive;
    for (std::size_t i = 0; i < max_clip_markers; ++i) {
        if (i) excessive += ',';
        excessive += "{\"time\":0,\"name\":\"" + std::to_string(i) + "\"}";
    }
    rejects(excessive);
}

void sharedPoseParity(const std::filesystem::path& legacy_path, const std::filesystem::path& packed_path,
                      const std::filesystem::path& geometry_path) {
    const auto read = [](const auto& path) {
        std::ifstream file(path,std::ios::binary);
        if (!file) throw std::runtime_error("missing packed pose test fixture");
        return std::string(std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>());
    };
    const auto legacy = preparePoseAsset(read(legacy_path));
    const auto pose_bytes = read(packed_path);
    const auto geometry = domiro::packed::load(geometry_path);
    if (!geometry || geometry->meshes.size() != 1) throw std::runtime_error("missing shared geometry");
    const auto packed = preparePoseAsset(pose_bytes,geometry->meshes[0],geometry->digest,0);
    if (legacy->sourceVertexIds() != packed->sourceVertexIds() || legacy->uvs() != packed->uvs() ||
        legacy->triangles() != packed->triangles()) throw std::runtime_error("shared geometry lost an ID, seam, UV or index");
    PoseInstance a(legacy), b(packed);
    const auto check = [&] {
        const auto match = [](const std::vector<Vec3>& x, const std::vector<Vec3>& y) {
            return x.size() == y.size() && std::equal(x.begin(),x.end(),y.begin(),[](const Vec3& one,const Vec3& two) {
                return one.x == two.x && one.y == two.y && one.z == two.z;
            });
        };
        if (!match(a.positions(),b.positions()) || !match(a.normals(),b.normals()) ||
            a.sampledMorphWeights() != b.sampledMorphWeights())
            throw std::runtime_error("authored pose and packed pose differ");
    };
    check();
    for (double t : {0.,.25,.7,1.}) {
        a.sample("move",t); b.sample("move",t); check();
    }
    a.setMorphOverride("edge", -1); b.setMorphOverride("edge", -1);
    a.refresh(); b.refresh(); check();
    a.setMorphOverride("edge", std::nullopt); b.setMorphOverride("edge", std::nullopt);
    a.sampleRest(); b.sampleRest(); check();
    const auto rejected = [](auto&& test, std::string_view expected) {
        try { test(); }
        catch (const std::runtime_error& e) {
            if (std::string_view(e.what()).find(expected) != std::string_view::npos) return;
            throw;
        }
        throw std::runtime_error("bad shared binding accepted");
    };
    const auto& m = geometry->meshes[0];
    rejected([&]{preparePoseAsset(pose_bytes,m,std::string(64,'a'),0);},"digest mismatch");
    rejected([&]{preparePoseAsset(pose_bytes,m,geometry->digest,1);},"mesh index mismatch");
    auto malformed_mesh = m;
    malformed_mesh.triangles[0][0] = static_cast<std::uint32_t>(m.vertices.size());
    rejected([&]{preparePoseAsset(pose_bytes,malformed_mesh,geometry->digest,0);},"triangle index");
    malformed_mesh = m;
    malformed_mesh.vertices.pop_back();
    rejected([&]{preparePoseAsset(pose_bytes,malformed_mesh,geometry->digest,0);},"trailing data");
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 4) {
            sharedPoseParity(argv[1],argv[2],argv[3]);
            return 0;
        }
        if (argc != 1) throw std::runtime_error("expected legacy-pose packed-pose scene.tri, or no args");
        testPersistentPose();
        testImplicitRest();
        testMarkerPlayback();
        testMarkerLimits();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
