// SPDX-License-Identifier: MIT
#include "interactive_rig.hpp"
#include "../player/playback.hpp"

#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {
namespace an = domiro::animation;
namespace d = domiro::dynamics;
using domiro::CameraView;
using domiro::Triangle;
using domiro::Vec3;

constexpr std::string_view compiled = R"json({
  "format":"domiro.pose/1",
  "mesh":{
    "path":"limbs.mesh.json",
    "vertices":[
      {"sourceVertexId":"l0","position":[-0.6,-0.2,0],"uv":[0,0],"weights":{"left":1}},
      {"sourceVertexId":"l1","position":[0,-0.2,0],"uv":[1,0],"weights":{"left":1}},
      {"sourceVertexId":"l2","position":[-0.3,0.3,0],"uv":[0.5,1],"weights":{"left":1},"morphs":{"curl":[0,0.2,0]}},
      {"sourceVertexId":"r0","position":[1,-0.2,0],"uv":[0,0],"weights":{"right":1}},
      {"sourceVertexId":"r1","position":[1.6,-0.2,0],"uv":[1,0],"weights":{"right":1}},
      {"sourceVertexId":"r2","position":[1.3,0.3,0],"uv":[0.5,1],"weights":{"right":1}}
    ],
    "triangles":[{"faceId":"leftFace","indices":[0,1,2]},{"faceId":"rightFace","indices":[3,4,5]}]
  },
  "rig":{"format":"domiro.rig/1","id":"fixture","joints":[
    {"id":"root","parent":null},
    {"id":"left","parent":"root","rest":{"translation":[-0.8,0,0]}},
    {"id":"right","parent":"root","rest":{"translation":[0.8,0,0]}}
  ]},
  "skin":{"format":"domiro.skin/1","rig":"fixture","mesh":"limbs.mesh.json",
    "modelFromRig":[1,0,0,0.5, 0,1,0,0, 0,0,1,0, 0,0,0,1],
    "inverseBind":{
      "root":[1,0,0,-0.5, 0,1,0,0, 0,0,1,0, 0,0,0,1],
      "left":[1,0,0,0.3, 0,1,0,0, 0,0,1,0, 0,0,0,1],
      "right":[1,0,0,-1.3, 0,1,0,0, 0,0,1,0, 0,0,0,1]
    }
  },
  "clips":{"rise":{"format":"domiro.clip/1","rig":"fixture","duration":1,
    "tracks":[{"joint":"left","translation":[{"time":0,"value":[-0.8,0,0]},{"time":1,"value":[-0.8,0.5,0]}]}],
    "morphWeights":{"curl":[{"time":0,"value":0},{"time":1,"value":1}]}}}
})json";

void check(bool pass, const char* why) {
    if (!pass) throw std::runtime_error(why);
}
void near(Vec3 a, Vec3 b, const char* why) {
    if (!(std::hypot(double(a.x) - b.x, double(a.y) - b.y, double(a.z) - b.z) < 2e-5)) {
        std::cerr << why << ": got " << a.x << ',' << a.y << ',' << a.z << "; expected " << b.x << ',' << b.y << ',' << b.z << '\n';
        throw std::runtime_error(why);
    }
}

std::vector<Triangle> worldTriangles(const an::PoseAsset& asset, const an::PoseInstance& pose,
                                     const std::array<double, 12>& m) {
    std::vector<Triangle> result;
    for (const auto& indices : asset.triangles()) {
        Triangle t{};
        for (std::size_t i = 0; i < 3; ++i) {
            const auto p = pose.positions()[indices[i]];
            const auto coord = [&](std::size_t n) {
                return float(m[n] * p.x + m[n+1] * p.y + m[n+2] * p.z + m[n+3]);
            };
            t[i] = {coord(0), coord(4), coord(8)};
        }
        result.push_back(t);
    }
    return result;
}

d::InteractiveRigConfig authored(const an::PoseAsset& asset) {
    const auto root = *asset.jointIndex("root"), left = *asset.jointIndex("left"), right = *asset.jointIndex("right");
    d::InteractiveRigConfig config;
    config.settings = {0.01, {}, 10, 40};
    config.return_seconds = 0.04;
    config.bodies = {{0}, {1}, {2}};
    config.bindings.resize(asset.skeleton()->joints().size());
    config.bindings[root] = d::RigBinding{0};
    config.bindings[left] = d::RigBinding{1};
    config.bindings[right] = d::RigBinding{2};
    d::JointLimits limits;
    limits.linear = {d::Interval{-8, 8}, d::Interval{-8, 8}, d::Interval{}};
    limits.angular.fill(d::Interval{});
    config.joints = {{0, 1, {{-0.8, 0, 0}}, {}, limits}, {0, 2, {{0.8, 0, 0}}, {}, limits}};
    config.regions = {{{0, 1}, 1, {0.1, -0.14, 0}}, {{1, 1}, 2, {-0.2, 0.09, 0}}};
    return config;
}

void interactiveFixture() {
    const auto asset = an::preparePoseAsset(compiled);
    an::PoseInstance a(asset), b(asset);
    constexpr std::array<double, 12> first{1,0,0,-1.5, 0,1,0,0.1, 0,0,1,0};
    constexpr std::array<double, 12> second{1.25,0,0,1.3, 0,0.8,0,-0.4, 0,0,1,0};
    auto scene = worldTriangles(*asset, a, first);
    const auto b_triangles = worldTriangles(*asset, b, second);
    scene.insert(scene.end(), b_triangles.begin(), b_triangles.end());
    d::InteractiveScene interaction(scene);
    interaction.addRig("character-A", asset, a, first, {0, 2}, authored(*asset));
    interaction.addRig("character-B", asset, b, second, {2, 2}, authored(*asset));
    domiro::Camera camera;
    camera.ortho_height = 8;
    const CameraView view(camera, {400, 400});
    const auto point = [&](float x, float y) { return view.project({x, y, 0}); };
    constexpr d::PointerKey mouse{10, 1}, wrong_surface{11, 1}, another{10, 2};
    const auto a_left = point(-1.8f, 0.1f);
    const auto b_right = point(2.925f, -0.4f);
    const auto left = *asset->jointIndex("left");
    const auto jointPosition = [left](const an::SkeletonInstance& pose) {
        const auto root = pose.jointGlobals()[left].transformPoint({});
        return Vec3{float(root.x), float(root.y), float(root.z)};
    };
    check(interaction.press(mouse, view, a_left.x, a_left.y), "rendered left limb receives press");
    check(interaction.capture()->instance == "character-A" && interaction.capture()->body == 1,
          "left authored face selects its instance and left body");
    const auto* posed = interaction.displayedPose("character-A", a);
    check(posed && !interaction.displayedPose("character-A", b), "press exposes only the captured occurrence's pose");
    near(jointPosition(*posed), {-0.8f, 0, 0}, "pose remains at last display before first fixed tick");
    check(!interaction.press(another, view, b_right.x, b_right.y), "one native surface cannot steal an ongoing grab");
    check(!interaction.move(wrong_surface, view, a_left.x + 50, a_left.y), "same pointer ID on wrong source cannot move");
    check(!interaction.release(wrong_surface), "wrong source cannot release capture");
    check(!interaction.advance(0.004), "substep does not publish prematurely");
    check(interaction.advance(0.006), "accepted press advances a fixed step");
    near(scene[0][0], {-2.1f, -0.1f, 0}, "authored point offset produces no jump on press");
    check(interaction.move(mouse, view, a_left.x + 20, a_left.y - 40), "matching mouse controls selected limb");
    check(interaction.advance(0.01), "held rig writes world render triangles");
    const Vec3 first_held = scene[0][0];
    near(first_held, {-1.7f, 0.7f, 0}, "left face deforms to follow pointer delta");
    near(jointPosition(*interaction.displayedPose("character-A", a)), {-0.4f, 0.8f, 0},
         "held joint pose explains the published surface");
    near(scene[1][0], {-0.5f, -0.1f, 0}, "other limb in selected instance stays at rest");
    near(scene[3][0], b_triangles[1][0], "same immutable asset, other instance unchanged");
    a.sample("rise", 1);
    check(interaction.advance(0.01), "fresh source sample feeds held skin evaluation");
    near(scene[0][2], {-1.4f, 1.4f, 0}, "fresh morphs compose with held pose instead of being dropped");
    check(interaction.move(mouse, view, a_left.x + 20, -10), "captured pointer continues outside viewport");
    interaction.advance(0.01);
    const Vec3 outside = scene[0][0];
    near(outside, {-1.7f, 4.0f, 0}, "outside viewport updates rendered world triangle");
    check(interaction.release(mouse) && !interaction.capture(), "releasing immediately clears pointer ownership");
    check(interaction.ownsPose("character-A") && !interaction.move(mouse, view, a_left.x, a_left.y),
          "release starts pose return but stale pointer cannot move");
    check(interaction.displayedPose("character-A", a) != nullptr, "return still owns displayed joint pose");
    interaction.advance(0.01);
    near(jointPosition(*interaction.displayedPose("character-A", a)), {-0.5f, 3.2f, 0},
         "return pose is the current fixed-step blend, not the live source or last held pose");
    check(interaction.press(another, view, b_right.x, b_right.y), "second instance can acquire while first returns");
    check(interaction.capture()->instance == "character-B" && interaction.capture()->body == 2,
          "right authored face selects the other instance and right body");
    check(interaction.move(another, view, b_right.x + 25, b_right.y + 15), "other limb moves through scaled model transform");
    interaction.advance(0.05);
    const Vec3 second_held = scene[3][0];
    near(second_held, {3.05f, -0.86f, 0}, "right limb follows pointer in world units under nonuniform occurrence scale");
    near(scene[2][0], b_triangles[0][0], "other limb in second instance stays at rest");
    near(scene[0][0], {-2.1f, 0.4f, 0}, "first instance returns to live clip, not cached rest");
    check(!interaction.displayedPose("character-A", a) && interaction.displayedPose("character-B", b),
          "completed return gives back pose ownership without affecting the second grab");
    check(interaction.cancelAll() && !interaction.capture(), "focus-loss cancel removes capture");
    check(!interaction.cancel(another) && !interaction.move(another, view, b_right.x, b_right.y), "cancel rejects delayed input");
    interaction.advance(0.05);
    near(scene[3][0], b_triangles[1][0], "second instance restores sampled animation after cancel");
    check(!interaction.active(), "render loop can idle once both returns finish");
    std::cout << std::fixed << std::setprecision(4)
              << "A-left held=" << first_held.x << ',' << first_held.y << " outside=" << outside.x << ',' << outside.y
              << " returned=" << scene[0][0].x << ',' << scene[0][0].y
              << "; B-right held=" << second_held.x << ',' << second_held.y
              << " canceled=" << scene[3][0].x << ',' << scene[3][0].y << '\n';
}

Triangle patch(float x, float z) {
    return {{{x - 0.2f, -0.2f, z}, {x + 0.2f, -0.2f, z}, {x, 0.2f, z}}};
}

void staticFixture() {
    // Partially overlapping unregistered foreground inhibits click-through.
    std::vector<Triangle> triangles{patch(-0.7f, 0), patch(-0.7f, 0.2f), patch(0.5f, 0), patch(-0.4f, 0)};
    d::InteractiveScene interaction(triangles);
    interaction.addStatic("furniture", {{0, 1}, {2, 2}}, {{0, 1}, {3, 1}});
    domiro::Camera camera;
    camera.projection = domiro::ProjectionKind::perspective;
    const CameraView view(camera, {300, 300});
    auto occluded = view.project({-0.7f, 0, 0});
    auto not_eligible = view.project({0.5f, 0, 0});
    auto handle = view.project({-0.4f, 0, 0});
    auto cursor = view.project({-0.2f, 0.3f, 0});
    check(!interaction.press({}, view, -1, handle.y), "outside viewport is invalid before capture");
    check(!interaction.press({}, view, occluded.x, occluded.y), "front unregistered face prevents click-through");
    check(!interaction.press({}, view, not_eligible.x, not_eligible.y), "mere membership is not a pick opt-in");
    check(interaction.press({}, view, handle.x, handle.y) && interaction.capture()->instance == "furniture" &&
          !interaction.capture()->body, "authored static handle wins a perspective pick");
    check(interaction.move({}, view, cursor.x, cursor.y), "screen delta maps to static motion plane");
    near(triangles[0][0], {-0.7f, 0.1f, 0}, "static rigid motion includes occluded triangle");
    near(triangles[1][0], {-0.9f, -0.2f, 0.2f}, "occluder remains unchanged");
    near(triangles[2][0], {0.5f, 0.1f, 0}, "static rigid motion includes non-pickable faces");
    check(interaction.cancel({}) && !interaction.move({}, view, handle.x, handle.y), "static cancel releases ownership");
    near(triangles[3][0], {-0.4f, 0.1f, 0}, "static geometry retains last accepted translation on cancel");
}

void playbackFixture() {
    using domiro::Json;
    const auto folder = std::filesystem::absolute("playback-fixture");
    std::filesystem::create_directory(folder); // Test runner provides an isolated working directory.
    const auto resource = "pose-" + std::string(64, 'a') + ".json";
    auto source = Json::parse(compiled);
    source["graph"] = Json::parse(R"({"initial":"live","parameters":{},"states":{"live":{"clip":"rise"}},"transitions":[]})");
    std::ofstream(folder / resource) << source;
    std::ofstream(folder / "scene.tri") << "DOMIRO_TRIANGLES 1\n"
        "-2.1 -0.1 0 -1.5 -0.1 0 -1.8 0.4 0\n-0.5 -0.1 0 0.1 -0.1 0 -0.2 0.4 0\n"
        "0.7 -0.1 0 1.3 -0.1 0 1 0.4 0\n2.3 -0.1 0 2.9 -0.1 0 2.6 0.4 0\n"
        "-0.2 -2.2 0 0.2 -2.2 0 0 -1.8 0\n0.4 -2.2 0 0.8 -2.2 0 0.6 -1.8 0\n"
        "-0.2 -0.2 0.5 0.2 -0.2 0.5 0 0.2 0.5\n"; // Non-grabbable behavior object.
    auto manifest = Json::parse(R"json({
      "deformation":[
        {"resource":"","instance":"A","mesh":"limbs.mesh.json","triangleOffset":0,"triangleCount":2,"transform":[1,0,0,-1.5,0,1,0,0.1,0,0,1,0]},
        {"resource":"","instance":"B","mesh":"limbs.mesh.json","triangleOffset":2,"triangleCount":2,"transform":[1,0,0,1.3,0,1,0,0.1,0,0,1,0]}],
      "interaction":{
        "grabs":[
          {"instance":"A","mesh":"limbs.mesh.json","face":"leftFace","mode":"rig","body":"hand","point":[0.1,-0.14,0],"ranges":[{"offset":0,"count":1}]},
          {"instance":"table","mesh":"table.mesh.json","face":"handle","mode":"static","ranges":[{"offset":4,"count":1}],"moveRanges":[{"offset":4,"count":2}]}],
        "rigs":[{"instance":"A","mesh":"limbs.mesh.json","returnSeconds":0.12,
          "bodies":[{"id":"root","joint":"root","mass":0,"inertia":[1,1,1]},
                    {"id":"hand","joint":"left","mass":1,"inertia":[1,1,1]}],
          "joints":[{"parent":"root","child":"hand","parentAnchor":{"translation":[-0.8,0,0]},
                     "limits":{"linear":[[-4,4],[-4,4],[0,0]],"angular":[[0,0],[0,0],[0,0]]}}]}]}
    })json");
    for (auto& row : manifest["deformation"]) row["resource"] = resource;
    const auto rejects = [&](Json invalid, const char* why) {
        try {
            domiro::player::PlaybackScene scene(folder, invalid);
        } catch (const std::invalid_argument&) {
            return;
        }
        throw std::runtime_error(why);
    };
    {
        auto bad = manifest;
        bad["interaction"]["grabs"][0]["ranges"][0]["offset"] = 2;
        rejects(bad, "rig grant must not reach a different occurrence");
        bad = manifest;
        bad["interaction"]["grabs"][1]["moveRanges"][0]["offset"] = 2;
        rejects(bad, "static grant must not move animated geometry");
        bad = manifest;
        bad["interaction"]["grabs"][0]["ranges"][0]["count"] = -1;
        rejects(bad, "negative packed range must be rejected");
        bad = manifest;
        bad["interaction"]["rigs"][0]["bodies"][1]["joint"] = "missing";
        rejects(bad, "unknown asset joint must be rejected");
    }

    domiro::player::PlaybackScene scene(folder, manifest);
    check(scene.hasAnchor("A", "limbs.mesh.json", "left") &&
          !scene.hasAnchor("A", "missing", "left") && !scene.hasAnchor("B", "limbs.mesh.json", "missing"),
          "startup lookup identifies the exact occurrence and joint");
    const auto leftAnchor = [&](std::string_view occurrence) {
        return scene.worldAnchor(occurrence, "limbs.mesh.json", "left", {-0.3f, -0.2f, 0});
    };
    near(leftAnchor("A"), {-2.1f, -0.1f, 0}, "joint-local offset maps through occurrence transform");
    domiro::Camera camera;
    camera.ortho_height = 8;
    const CameraView view(camera, {400, 400});
    const auto p = view.project({-1.8f, 0.1f, 0}), table = view.project({0, -2, 0});
    const auto tick = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        check(scene.update(), "active graph/held rig published a frame");
    };
    auto displayed = scene.triangles();
    const auto translateOccluder = [&](float dx, float dy, float dz) {
        displayed.back() = scene.triangles().back();
        for (auto& v : displayed.back()) { v.x += dx; v.y += dy; v.z += dz; }
    };
    auto incomplete = displayed;
    incomplete.pop_back();
    try {
        scene.pointerPress(view, p.x, p.y, incomplete);
        throw std::runtime_error("geometry with mismatched triangle topology was accepted");
    } catch (const std::invalid_argument&) {
    }
    translateOccluder(-1.8f, 0.1f, 0);
    check(!scene.pointerPress(view, p.x, p.y, displayed), "moved ungranted foreground occludes the visible limb");
    translateOccluder(-1.8f, 0.1f, -1);
    check(scene.hasGrabs() && scene.pointerPress(view, p.x, p.y, displayed),
          "moving the same object behind the limb makes the nearer grant win");
    near(leftAnchor("A"), scene.triangles()[0][0], "press retains the visible pose before the first tick");
    translateOccluder(-1.8f, 0.1f, 0);
    check(!scene.pointerPress(view, table.x, table.y, displayed),
          "a new hit cannot steal an existing capture after composition changes");
    check(scene.pointerMove(view, p.x + 30, p.y - 20), "moves pack-granted limb");
    tick();
    const auto held = scene.triangles()[0][0];
    near(held, {-1.5f, 0.3f, 0}, "held pose wins over its advancing graph in render buffer");
    near(leftAnchor("A"), held, "held anchor follows the published physics pose");
    near(leftAnchor("B"), scene.triangles()[2][0], "second occurrence keeps its independent animation anchor");
    near(displayed[0][0], {-2.1f, -0.1f, 0}, "solver writes the base scene, not borrowed pick geometry");
    near(scene.triangles().back()[0], {-0.2f, -0.2f, 0.5f}, "behavior offset never leaks into base geometry");
    check(scene.triangles()[2][0].y > -0.099f, "the other occurrence's graph keeps moving");
    check(scene.pointerRelease() && !scene.pointerMove(view, p.x, p.y), "release revokes motion ownership");
    near(leftAnchor("A"), held, "release does not jump ahead of the visible return");
    tick();
    near(leftAnchor("A"), scene.triangles()[0][0], "return anchor follows visible blend");
    check(leftAnchor("A").x > -2.1f && leftAnchor("A").x < held.x, "return independently moves toward animation");
    for (int i = 0; i < 8; ++i) tick();
    const auto returned = scene.triangles()[0][0], comparison = scene.triangles()[2][0];
    near(returned, {comparison.x - 2.8f, comparison.y, comparison.z}, "released pose rejoins live graph phase");
    near(leftAnchor("A"), returned, "anchor hands back to published graph with no coordinate seam");
    displayed = scene.triangles();
    translateOccluder(0, -2, 0);
    check(!scene.pointerPress(view, table.x, table.y, displayed), "moved foreground occludes static grant too");
    translateOccluder(1, -2, 0);
    check(scene.pointerPress(view, table.x, table.y, displayed) && scene.pointerMove(view, table.x + 25, table.y - 10),
          "moving the occluder out of the ray restores the static grant");
    check(scene.pointerCancel() && !scene.pointerRelease(), "focus cancel consumes the static capture");
    domiro::RenderScene draw;
    draw.triangles.resize(scene.triangles().size());
    draw.triangles[5].vertices[0].normal = {0, 0, 1};
    scene.syncDeformedPositions(draw);
    near(draw.triangles[0].vertices[0].position, returned, "rich renderer consumes the same articulated world geometry");
    near(draw.triangles[5].vertices[0].position, {0.9f, -2, 0}, "rich renderer consumes unpicked moved static face");
    near(draw.triangles[5].vertices[0].normal, {0, 0, 1}, "rigid translation preserves static normal");
    std::cout << "player grip held=" << held.x << ',' << held.y << "; live return=" << returned.x << ','
              << returned.y << "; translated unpicked static face="
              << draw.triangles[5].vertices[0].position.x << ',' << draw.triangles[5].vertices[0].position.y << '\n';
}

void authoredGravityFixture() {
    using domiro::Json;
    using domiro::player::GripOccurrence;
    using domiro::player::SceneDynamics;
    const auto asset = an::preparePoseAsset(compiled);
    const Json prototype = Json::parse(R"json({
        "grabs":[
          {"instance":"A","mesh":"limbs.mesh.json","face":"leftFace","mode":"rig","body":"hand","point":[0,0,0],"ranges":[{"offset":0,"count":1}]},
          {"instance":"B","mesh":"limbs.mesh.json","face":"leftFace","mode":"rig","body":"hand","point":[0,0,0],"ranges":[{"offset":2,"count":1}]}
        ],
        "rigs":[{"instance":"A","mesh":"limbs.mesh.json",
          "bodies":[{"id":"root","joint":"root","mass":0,"inertia":[1,1,1]},
                    {"id":"hand","joint":"left","mass":1,"inertia":[1,1,1]},
                    {"id":"other","joint":"right","mass":1,"inertia":[1,1,1]}],
          "joints":[
            {"parent":"root","child":"hand","parentAnchor":{"translation":[-0.8,0,0]},
             "limits":{"linear":[null,null,[0,0]],"angular":[[0,0],[0,0],[0,0]]}},
            {"parent":"root","child":"other","parentAnchor":{"translation":[0.8,0,0]},
             "limits":{"linear":[[0,0],null,[0,0]],"angular":[[0,0],[0,0],[0,0]]}}]
        }]
    })json");
    an::PoseInstance a(asset), b(asset);
    constexpr std::array<double, 12> first{1,0,0,-1.5, 0,1,0,0.1, 0,0,1,0};
    constexpr std::array<double, 12> second{1,0,0,1.3, 0,1,0,0.1, 0,0,1,0};
    const auto a_rest = worldTriangles(*asset, a, first), b_rest = worldTriangles(*asset, b, second);
    const std::vector<GripOccurrence> occurrences{
        {"A","limbs.mesh.json",asset,a,first,{0,2}}, {"B","limbs.mesh.json",asset,b,second,{2,2}}};
    domiro::Camera camera;
    camera.ortho_height = 8;
    const CameraView view(camera, {400, 400});
    const auto click = view.project({-1.8f, 0.1f, 0});
    const auto run = [&](const Json& settings, const char* invalid = nullptr) {
        auto triangles = a_rest;
        triangles.insert(triangles.end(), b_rest.begin(), b_rest.end());
        auto manifest = prototype;
        auto other = prototype["rigs"][0];
        other.update(Json{{"instance","B"},{"gravity",{0,200,0}},{"dampingPerSecond",0}});
        manifest["rigs"][0].update(settings);
        manifest["rigs"].push_back(other);
        try {
            SceneDynamics scene(Json{{"interaction",manifest}}, triangles, occurrences);
            check(!invalid, invalid);
            auto& interaction = scene.interaction;
            check(interaction.press({},view,click.x,click.y) && interaction.move({},view,click.x+25,click.y-10),
                  "identical pointer input selects and moves authored A grip");
            for (int tick = 0; tick < 24; ++tick) interaction.advance(1.0 / 120);
            near(triangles[0][0], {-1.6f,0.1f,0}, "held geometry follows the same input under every gravity");
            near(triangles[2][0], b_rest[0][0], "other instance's hand does not move under A's grab");
            near(triangles[3][0], b_rest[1][0], "independent other instance does not start its gravity");
            return triangles[1][0];
        } catch (const std::invalid_argument&) {
            if (!invalid) throw;
            return Vec3{};
        }
    };
    const auto expected = [](double gravity, double damping) {
        constexpr double dt = 1.0 / 120;
        const double keep = std::exp(-damping * dt);
        double displacement = 0, speed = 0;
        for (int tick = 0; tick < 24; ++tick) {
            speed = speed * keep + gravity * dt;
            displacement += speed * dt;
        }
        return Vec3{-0.5f, float(-0.1 + displacement), 0};
    };
    const auto zero = run(Json{{"gravity",{0,0,0}},{"dampingPerSecond",0}});
    const auto up = run(Json{{"gravity",{0,9.81,0}},{"dampingPerSecond",0}});
    const auto down = run(Json{{"gravity",{0,-9.81,0}},{"dampingPerSecond",0}});
    const auto damped = run(Json{{"gravity",{0,-9.81,0}},{"dampingPerSecond",20}});
    const auto defaults = run(Json::object());
    near(zero, expected(0,0), "zero gravity leaves the free limb in place");
    near(up, expected(9.81,0), "upward gravity raises the free rendered limb");
    near(down, expected(-9.81,0), "downward gravity drops the free rendered limb");
    near(damped, expected(-9.81,20), "authored damping reduces the rendered drop");
    near(defaults, expected(-9.81,5), "omitted gravity and damping use the original trajectory");
    run(Json{{"gravity",{0,0,1000.01}}}, "native parser accepted out-of-range gravity");
    run(Json{{"gravity",{0,std::numeric_limits<double>::infinity(),0}}}, "native parser accepted nonfinite gravity");
    run(Json{{"dampingPerSecond",-0.01}}, "native parser accepted negative damping");
    run(Json{{"dampingPerSecond",1000.01}}, "native parser accepted out-of-range damping");
    std::cout << "authored rig free-limb Y: zero=" << zero.y << ", up=" << up.y
              << ", down=" << down.y << ", damped=" << damped.y << ", defaults=" << defaults.y << '\n';
}

void liveChainFixture() {
    using domiro::Json;
    using domiro::player::PlaybackScene;
    const auto folder = std::filesystem::absolute("joint-chain-package");
    std::filesystem::create_directory(folder);
    const auto resource = "pose-" + std::string(64, 'b') + ".json";
    auto asset = Json::parse(compiled);
    const auto extension = Json::parse(R"json({
      "vertices":[{"sourceVertexId":"t0","position":[1.4,0.4,0],"uv":[0,0],"weights":{"tip":1}},
                  {"sourceVertexId":"t1","position":[1.5,0.4,0],"uv":[1,0],"weights":{"tip":1}},
                  {"sourceVertexId":"t2","position":[1.4,0.5,0],"uv":[0,1],"weights":{"tip":1}}],
      "bones":[{"id":"hair","parent":"root","rest":{"translation":[0.3,0.4,0]}},
               {"id":"tip","parent":"hair","rest":{"translation":[0.6,0,0]}}],
      "bind":{"hair":[1,0,0,-0.8,0,1,0,-0.4,0,0,1,0,0,0,0,1],
              "tip":[1,0,0,-1.4,0,1,0,-0.4,0,0,1,0,0,0,0,1]},
      "clips":{
        "stay":{"format":"domiro.clip/1","rig":"fixture","duration":0,"tracks":[]},
        "jump":{"format":"domiro.clip/1","rig":"fixture","duration":0,
                "tracks":[{"joint":"root","translation":[{"time":0,"value":[10,0,0]}]}]}},
      "graph":{"initial":"stay","parameters":{"jump":false},"states":{"stay":{"clip":"stay"},"jump":{"clip":"jump"}},
               "transitions":[{"from":"stay","to":"jump","fade":0,"conditions":[{"parameter":"jump","op":"eq","value":true}]}]}
    })json");
    for (const auto& v : extension["vertices"]) asset["mesh"]["vertices"].push_back(v);
    asset["mesh"]["triangles"].push_back(Json{{"faceId","hairFace"},{"indices",{6,7,8}}});
    for (const auto& b : extension["bones"]) asset["rig"]["joints"].push_back(b);
    asset["skin"]["inverseBind"].update(extension["bind"]);
    asset["clips"].update(extension["clips"]);
    asset["graph"] = extension["graph"];
    std::ofstream(folder / resource) << asset;
    std::ofstream(folder / "scene.tri") << "DOMIRO_TRIANGLES 1\n"
        "0 0 0 1 0 0 0 1 0\n0 0 0 1 0 0 0 1 0\n0 0 0 1 0 0 0 1 0\n"
        "0 0 0 1 0 0 0 1 0\n0 0 0 1 0 0 0 1 0\n0 0 0 1 0 0 0 1 0\n";
    auto manifest = Json::parse(R"json({
      "deformation":[
        {"instance":"A","mesh":"limbs.mesh.json","triangleOffset":0,"triangleCount":3,"transform":[1,0,0,-1.5,0,1,0,0.1,0,0,1,0]},
        {"instance":"B","mesh":"limbs.mesh.json","triangleOffset":3,"triangleCount":3,"transform":[1,0,0,1.3,0,1,0,0.1,0,0,1,0]}],
      "interaction":{
        "grabs":[{"instance":"A","mesh":"limbs.mesh.json","face":"leftFace","mode":"rig","body":"hand","point":[0,0,0],
                   "ranges":[{"offset":0,"count":1}]}],
        "rigs":[{"instance":"A","mesh":"limbs.mesh.json","returnSeconds":0.04,"gravity":[0,0,0],
                 "bodies":[{"id":"scalp","joint":"root","mass":0,"inertia":[1,1,1]},{"id":"hand","joint":"left","mass":1,"inertia":[1,1,1]}],
                 "joints":[]}]
      },
      "jointChains":[{"instance":"A","mesh":"limbs.mesh.json","joints":["hair","tip"],"maxSwingRadians":0.5}]
    })json");
    for (auto& o : manifest["deformation"]) o["resource"] = resource;
    {
        auto passive = manifest;
        passive.erase("interaction");
        PlaybackScene scene(folder, passive);
        check(scene.active() && !scene.hasGrabs(), "a joint chain drives ticks without granting capture");
        auto now = domiro::Clock::now() + std::chrono::seconds(1);
        scene.update(now);
        scene.update(now + std::chrono::milliseconds(17));
        check(scene.triangles()[2][0].y < 0.499f, "nongrabbable joint chain advances through PlaybackScene");
    }
    {
        auto passive = manifest;
        passive.erase("interaction");
        auto& row = passive["jointChains"][0];
        row["joints"] = {"hair"};
        row["tip"] = {0.6,0,0};
        row["gravity"] = {0,0,0};
        row["stiffness"] = 240;
        row["dampingPerSecond"] = 12;
        row["motion"] = {{"translation","travel"},{"rotation","heading"},{"pivot",{0,0.4,0}}};
        PlaybackScene scene(folder, passive);
        domiro::RenderScene draw;
        draw.shader_globals = {{"travel",3,domiro::ShaderUniformScope::Global,{}},
                               {"heading",4,domiro::ShaderUniformScope::Global,{0,0,0,1}}};
        scene.bindChainMotion(passive,&draw);
        auto now = domiro::Clock::now() + std::chrono::seconds(1);
        const auto tick = [&] { now+=std::chrono::milliseconds(25); scene.sampleChainMotion(); return scene.update(now); };
        for (int i=0;i<40;++i) tick();
        check(!tick(),"settled springs kept publishing static geometry");
        const auto base = scene.triangles()[2][0];
        const auto peer = scene.triangles()[5][0];
        draw.shader_globals[0].value.set_real(1,0.1f);
        check(tick() && scene.triangles()[2][0].y < base.y - 0.02f,"motion did not wake and deflect single bone");
        near(scene.triangles()[5][0],peer,"motion leaked into sibling");
        for(int i=0;i<160;++i) tick();
        check(!tick() && std::abs(scene.triangles()[2][0].y-base.y)<0.001f, "spring failed to settle after stopping");
        draw.shader_globals[1].value = {0,0,0.2f,0.98f};
        check(tick() && scene.triangles()[2][0].y < base.y - 0.02f,"heading did not wake and deflect single bone");
    }
    for (int invalid = 0; invalid < 5; ++invalid) {
        auto bad = manifest;
        auto& chains = bad["jointChains"];
        if (invalid == 0) { const auto chain = chains[0]; chains.push_back(chain); }
        if (invalid == 1) bad["interaction"]["rigs"][0]["bodies"][1]["joint"] = "tip";
        if (invalid == 2) chains[0]["joints"] = {"root","tip"};
        if (invalid == 3) bad["interaction"]["hairChains"] = chains;
        if (invalid == 4) chains = Json::array();
        bool rejected = false;
        try { PlaybackScene scene(folder, bad); } catch (const std::invalid_argument&) { rejected = true; }
        check(rejected, "invalid or conflicting joint chain writer accepted");
    }

    const auto replay = [&] {
        PlaybackScene scene(folder, manifest);
        domiro::Camera camera;
        camera.ortho_height = 8;
        const CameraView view(camera, {400,400});
        const auto hand = view.project({-1.8f,0.1f,0});
        auto now = domiro::Clock::now() + std::chrono::seconds(1);
        scene.update(now); // Reseed and consume all elapsed time before replay.
        check(scene.pointerPress(view, hand.x, hand.y) && scene.pointerMove(view, hand.x+20, hand.y-20),
              "unrelated limb grabs while passive chain runs");
        const auto tick = [&](int millis) { now += std::chrono::milliseconds(millis); scene.update(now); };
        const auto socket = [&](std::string_view bone) { return scene.worldAnchor("A","limbs.mesh.json",bone,{}); };
        for (int i=0; i<24; ++i) tick(9);
        const auto moved = scene.triangles()[2][0];
        check(moved.y < 0.4f && moved.y >= 0.5f - 0.6f * std::sin(0.5f) - 1e-6f, "held hair moves within authored swing");
        near(socket("root"), {-1,0.1f,0}, "scalp remains on current rigid kinematic head");
        near(socket("hair"), {-0.7f,0.5f,0}, "hair-base point remains attached");
        near(socket("tip"), moved, "socket uses final pose that skinned the hair tip");
        near(scene.triangles()[0][0], {-1.7f,0.3f,0}, "simultaneous held limb moves");
        near(scene.triangles()[5][0], {2.7f,0.5f,0}, "second occurrence sharing asset remains unchanged");
        check(scene.pointerRelease(), "release starts rigid return without dropping the hair writer");
        tick(9);
        const auto returning = socket("tip");
        near(returning, scene.triangles()[2][0], "socket tracks the hair composed over returning rig");
        check(returning.y < 0.4f, "hair is not reset on pointer release");
        tick(3000);
        near(socket("tip"), {-0.1f,0.5f,0}, "resume after a long gap resets hair history");
        tick(9);
        check(socket("tip").y < 0.5f, "ordinary fixed step resumes gravity after pause");
        scene.applyControl({"A","jump",an::GraphParameter{true}});
        tick(9);
        near(socket("root"), {9,0.1f,0}, "graph teleport moves the head immediately at the fixed tick");
        near(socket("tip"), {9.9f,0.5f,0}, "teleport reseeds relative chain without a whip");
        tick(9);
        const auto settled_after_jump = socket("tip");
        check(settled_after_jump.y < 0.5f && settled_after_jump.y > 0.499f, "teleport clears old velocities");
        return std::array<Vec3,3>{moved,returning,settled_after_jump};
    };
    const auto a = replay(), b = replay();
    for (std::size_t i=0; i<a.size(); ++i) near(a[i], b[i], "replay of same pointer/tick sequence matches");
    std::cout << "hair tip Y: held=" << a[0].y << ", returning=" << a[1].y << ", after teleport tick=" << a[2].y << '\n';
}

void retirementFixture() {
    const auto asset = an::preparePoseAsset(compiled);
    an::PoseInstance a(asset), b(asset), hair(asset);
    const std::array<double, 12> first{1,0,0,-1.5, 0,1,0,0.1, 0,0,1,0};
    const std::array<double, 12> second{1,0,0,1.3, 0,1,0,0.1, 0,0,1,0};
    const std::array<double, 12> third{1,0,0,-1.5, 0,1,0,-2, 0,0,1,0};
    auto triangles = worldTriangles(*asset, a, first);
    const auto peer = worldTriangles(*asset, b, second);
    const auto passive = worldTriangles(*asset, hair, third);
    triangles.insert(triangles.end(), peer.begin(), peer.end());
    triangles.insert(triangles.end(), passive.begin(), passive.end());
    triangles.push_back(patch(-1.8f, 0.5f));
    d::InteractiveScene scene(triangles);
    scene.addRig("A", asset, a, first, {0,2}, authored(*asset));
    scene.addRig("B", asset, b, second, {2,2}, authored(*asset));
    scene.addJointChains("A", asset, hair, third, {4,2}, {{{*asset->jointIndex("root"), *asset->jointIndex("right")}}});
    scene.addStatic("foreground", {{6,1}});
    domiro::Camera camera;
    camera.ortho_height = 8;
    const CameraView view(camera, {400,400});
    const auto point = [&](float x, float y) { return view.project({x,y,0}); };
    const auto clickA = point(-1.8f,0), clickB = point(1,0.1f);
    constexpr d::PointerKey mouse{2,1}, other{2,3};

    check(scene.press(mouse,view,clickA.x,clickA.y) && scene.capture()->instance == "foreground",
          "nearest mounted static occurrence owns capture");
    check(scene.move(mouse,view,clickA.x+30,clickA.y), "drag foreground before retirement");
    near(triangles[6][0], {-1.4f,-0.2f,0.5f}, "static drag has a nonzero offset");
    const auto staleDisplay = triangles;
    check(scene.retire("foreground") && !scene.capture() && !scene.release(mouse),
          "retire drops exact static capture, including delayed release");
    near(triangles[6][0], staleDisplay[6][0], "retire does not rewrite geometry");
    auto oldOccluder = staleDisplay;
    oldOccluder[6] = patch(-1.8f,0.5f);
    check(scene.press(mouse,view,clickA.x,clickA.y,oldOccluder) && scene.capture()->instance == "A",
          "retired foreground no longer occludes picker even in an old composed buffer");
    scene.advance(1.0/120);
    const auto firstHair = triangles[5][0];
    for (int t=0;t<30;++t) scene.advance(1.0/120);
    check(triangles[5][0].y < firstHair.y-0.04f, "passive chain accumulates history before retirement");
    check(scene.move(mouse,view,clickA.x+25,clickA.y-20) && scene.advance(0.02),
          "articulated geometry moves before retirement");
    const auto moved = triangles[0][0];
    const auto hairBefore = triangles[5][0];
    check(scene.retire("A") && !scene.displayedPose("A",a) && !scene.displayedPose("A",hair),
          "retiring rig capture also disables same-ID passive sibling");
    check(!scene.move(mouse,view,clickA.x,clickA.y) && !scene.cancel(mouse) && !scene.retire("A"),
          "stale pointer and repeated retirement are inert");
    check(!scene.active() && !scene.advance(0.05), "retirement queues no blend or passive writes");
    near(triangles[0][0], moved, "rig remains unwritten until caller restores canonical geometry");
    near(triangles[5][0], hairBefore, "retired hair remains unwritten");
    near(triangles[2][0], peer[0][0], "idle peer unaffected");

    check(scene.press(other,view,clickB.x,clickB.y) && scene.move(other,view,clickB.x+15,clickB.y-15) &&
          scene.advance(0.02), "active peer captures independently");
    const auto heldPeer = triangles[2][0];
    a.sample("rise",1);
    const auto fresh = worldTriangles(*asset,a,first);
    std::copy(fresh.begin(),fresh.end(),triangles.begin());
    std::copy(passive.begin(),passive.end(),triangles.begin()+4);
    scene.restart("A");
    scene.restart("missing");
    check(scene.capture()->instance == "B" && !scene.displayedPose("A",a) &&
          scene.displayedPose("A",hair), "restart seeds passive presentation without restoring old rig capture");
    near(triangles[2][0], heldPeer, "restart does not write held peer geometry");
    near(triangles[0][0], fresh[0][0], "restart does not overwrite resampled animation");
    scene.advance(1.0/120);
    near(triangles[5][0], firstHair, "remounted hair first tick matches fresh solver history");
    check(scene.release(other), "peer capture still independently releasable");
    const auto clickFresh = point(-1.8f,0.6f);
    check(scene.press(mouse,view,clickFresh.x,clickFresh.y) && scene.capture()->instance == "A" &&
          scene.advance(0.02), "fresh same-name press starts from reset sampled pose");
    near(triangles[0][0], fresh[0][0], "fresh press starts without old target or velocity");
    check(scene.release(mouse) && scene.displayedPose("A",a), "start return then retire before its tick");
    check(!scene.retire("A") && !scene.displayedPose("A",a), "retiring a returning rig does not report capture");
    const auto retired = triangles[0][0];
    scene.advance(0.05);
    near(triangles[0][0], retired, "queued return cannot write after retire even when peers keep stepping");

    triangles[6] = patch(0,-0.5f);
    scene.restart("foreground");
    const auto staticAgain = point(0,0);
    check(scene.press(mouse,view,staticAgain.x,staticAgain.y) && scene.capture()->instance == "foreground" &&
          scene.move(mouse,view,staticAgain.x+15,staticAgain.y), "same-name static grant uses remounted geometry");
    near(triangles[6][0], {0.1f,-0.2f,-0.5f}, "same-name static grab has no stale translation or old rest mesh");
}

void authoredChainApps(const std::filesystem::path& ribbon, const std::filesystem::path& whale) {
    using domiro::Json;
    using domiro::player::PlaybackScene;
    const auto manifest = [](const auto& folder) {
        std::ifstream in(folder / "app.manifest.json");
        return Json::parse(in);
    };
    const auto drive = [](PlaybackScene& scene, domiro::Clock::time_point time) {
        scene.update(time);
        for (int i=1; i<=48; ++i) scene.update(time + std::chrono::milliseconds(i*9));
    };
    const auto now = domiro::Clock::now() + std::chrono::seconds(1);
    auto r = manifest(ribbon);
    check(!r.contains("interaction"), "ribbon package must have no input grants");
    PlaybackScene strips(ribbon,r);
    check(strips.active() && !strips.hasGrabs(), "joint chain runs without granting pointer capture");
    const auto end = [&] { return strips.worldAnchor("ribbon","ribbon.mesh.json","end",{}); };
    near(end(),{2,0,0},"ribbon starts horizontal");
    drive(strips,now);
    const auto dropped = end();
    check(dropped.y < -0.5f && dropped.x < 1.9f, "ribbon does not fall without a grab");
    near(strips.worldAnchor("ribbon","ribbon.mesh.json","pin",{}),{},"ribbon pin drifted");
    bool rendered = false;
    for (const auto& t : strips.triangles()) for (const auto& v : t)
        if (std::hypot(v.x-dropped.x,v.y-dropped.y,v.z-dropped.z)<1e-5) rendered = true;
    check(rendered,"ribbon tip pose was not published to the skinned mesh");

    auto w = manifest(whale);
    PlaybackScene pet(whale,w);
    auto without = w;
    without.erase("jointChains");
    PlaybackScene plain(whale,without);
    check(pet.hasGrabs() && plain.hasGrabs(),"whale lost its authored grab");
    drive(pet, now); drive(plain, now);
    const auto tip = [](const PlaybackScene& s) {
        return s.worldAnchor("whale","meshes/whale-tail.mesh.json","tail-tip",{});
    };
    const auto ta = tip(pet), tb = tip(plain);
    const double motion = std::hypot(ta.x-tb.x,ta.y-tb.y,ta.z-tb.z);
    check(motion>0.01 && motion<0.2,"joint chain failed to move the whale tail follower within its swing cap");
    domiro::Camera camera; camera.eye={0,1.26f,7}; camera.target={0,1.26f,0}; camera.ortho_height=3.25;
    CameraView view(camera,{384,384});
    double x=0,y=0;
    bool hit=false;
    for (const auto& g : w.at("interaction").at("grabs")) {
        for (const auto& range : g.at("ranges")) {
            const auto& t = pet.triangles().at(range.at("offset").get<std::size_t>());
            const auto pt = view.project({(t[0].x+t[1].x+t[2].x)/3,(t[0].y+t[1].y+t[2].y)/3,(t[0].z+t[1].z+t[2].z)/3});
            if (pt.inside && pet.pointerPress(view,pt.x,pt.y)) { hit=true;x=pt.x;y=pt.y;break; }
        }
        if (hit) break;
    }
    check(hit && pet.capturedInstance()==std::optional<std::string_view>("whale"), "whale grant no longer captures the body");
    const auto body = [&] { return pet.worldAnchor("whale","meshes/whale.mesh.json","root",{}); };
    const auto before = body();
    check(pet.pointerMove(view,x+25,y-12),"whale accepted no drag");
    drive(pet,now+std::chrono::milliseconds(450));
    const auto held = body();
    check(held.x > before.x+0.03f && pet.pointerRelease() && !pet.capturedInstance(),"whale drag/release no longer moves the body");
    drive(pet,now+std::chrono::milliseconds(950));
    const auto returning = body();
    check(std::abs(returning.x-before.x)<std::abs(held.x-before.x),"whale body did not return toward animation");
    std::cout << "ribbon endpoint Y=" << dropped.y << "; whale tail displacement=" << motion
              << "; whale body X held=" << held.x << " returning=" << returning.x << '\n';
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc==3) { authoredChainApps(argv[1],argv[2]); return 0; }
        check(argc==1,"expected optional packed ribbon and whale directories");
        interactiveFixture();
        staticFixture();
        playbackFixture();
        authoredGravityFixture();
        liveChainFixture();
        retirementFixture();
        std::cout << "interactive rig tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "interactive rig test failed: " << error.what() << '\n';
        return 1;
    }
}
