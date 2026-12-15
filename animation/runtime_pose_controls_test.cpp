// SPDX-License-Identifier: MIT
#include "../player/playback.hpp"
#include "../player/property_playback.hpp"

#ifdef near
#undef near // Windows popup headers expose the legacy Win16 memory-model macro.
#endif

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace domiro;
using namespace domiro::player;

constexpr auto source = R"json({
  "format":"domiro.pose/1",
  "mesh":{"path":"arm.mesh.json","vertices":[
    {"sourceVertexId":"hand","position":[2,0,0],"uv":[0,0],"weights":{"hand":1}},
    {"sourceVertexId":"a","position":[2.5,0,0],"uv":[1,0],"weights":{"hand":1},"morphs":{"lift":[0,0,2]}},
    {"sourceVertexId":"b","position":[2,0.5,0],"uv":[0,1],"weights":{"hand":1}}
  ],"triangles":[{"faceId":"hand","indices":[0,1,2]}]},
  "rig":{"format":"domiro.rig/1","id":"arm","joints":[{"id":"root","parent":null},
    {"id":"elbow","parent":"root","rest":{"translation":[1,0,0]}},
    {"id":"hand","parent":"elbow","rest":{"translation":[1,0,0]}}]},
  "skin":{"format":"domiro.skin/1","rig":"arm","mesh":"arm.mesh.json",
    "modelFromRig":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],
    "inverseBind":{"root":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],
      "elbow":[1,0,0,-1,0,1,0,0,0,0,1,0,0,0,0,1],"hand":[1,0,0,-2,0,1,0,0,0,0,1,0,0,0,0,1]}},
  "clips":{"idle":{"format":"domiro.clip/1","rig":"arm","duration":0,"tracks":[]},
    "raised":{"format":"domiro.clip/1","rig":"arm","duration":0,
      "tracks":[{"joint":"root","translation":[{"time":0,"value":[0,0.5,0]}]}]}},
  "graph":{"initial":"idle","parameters":{"go":false},"states":{"idle":{"clip":"idle"},"up":{"clip":"raised"}},
    "transitions":[{"from":"idle","to":"up","fade":0,"conditions":[{"parameter":"go","op":"eq","value":true}]}]},
  "ik":[{"id":"reach","root":"root","mid":"elbow","tip":"hand"}]
})json";

void expect(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}
void near(Vec3 value, Vec3 want, const char* reason) {
    expect(std::hypot(double(value.x)-want.x, double(value.y)-want.y, double(value.z)-want.z) < 1e-4, reason);
}

template<class F>
void rejects(F action, std::string_view reason) {
    try {
        action();
    } catch (const std::invalid_argument& error) {
        if (std::string_view(error.what()).find(reason) != std::string_view::npos) return;
        throw;
    }
    throw std::runtime_error("expected rejected pose control");
}

Json occurrence(const std::string& resource, const char* mesh, int offset, int x) {
    return {{"resource",resource},{"instance","arm"},{"mesh",mesh},{"triangleOffset",offset},
            {"triangleCount",1},{"transform",{1,0,0,x,0,1,0,0,0,0,1,0}}};
}
Json makeTool() {
    return Json::parse(R"({"name":"control","plan":{"root":{"op":"emit","marker":"commit"}},
      "inputSchema":{"type":"object","required":["flag","weight","target","pole"],"properties":{
       "flag":{"type":"boolean"},"weight":{"type":"number"},
       "target":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
       "pole":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}}}})");
}
PoseControlBinding binding(PlaybackScene& scene, const char* fields) {
    auto row = Json::parse(fields);
    row["action"] = "control";
    row["marker"] = "commit";
    row["instance"] = "arm";
    return parse_pose_control(row, makeTool(), scene);
}
void apply(PlaybackScene& scene, const PoseControlBinding& control, const Json& args = Json::object()) {
    const auto command = control.project(args);
    expect(command.has_value(), "valid marker inputs were not projected");
    scene.applyControl(*command);
}

void unchangedGraphReuse(const std::filesystem::path& root) {
    auto body = Json::parse(source);
    body["graph"]["transitions"][0]["fade"] = .5;
    body["graph"]["transitions"].push_back(Json::parse(
        R"({"from":"up","to":"idle","fade":0.5,"conditions":[{"parameter":"go","op":"eq","value":false}]})"));
    body["clips"]["raised"]["duration"] = .5;
    body["clips"]["raised"]["tracks"][0]["translation"].push_back({{"time",.5},{"value",{0,1,0}}});
    body["clips"]["explicit"] = Json::parse(R"({
      "format":"domiro.clip/1","rig":"arm","duration":0,
      "tracks":[{"joint":"root","translation":[{"time":0,"value":[0,-0.75,0]}]}]})");
    const auto file = "pose-" + std::string(64,'6') + ".json";
    std::ofstream(root/file) << body;
    PlaybackScene scene(root,{{"deformation",{occurrence(file,"arm.mesh.json",0,0)}}});
    auto now = Clock::now();
    const auto tick = [&](int ms) { return scene.update(now += std::chrono::milliseconds(ms)); };
    const auto rootY = [&](float y,const char* why) { near(scene.triangles()[0][0],{2,y,0},why); };
    const auto go = binding(scene,R"({"op":"animation.parameter","parameter":"go","valueFrom":"flag"})");
    rootY(0,"graph initial pose was not published");
    expect(!tick(17) && !tick(17),"unchanged zero-length graph dirtied the scene");
    apply(scene,go,{{"flag",true}});
    expect(tick(250),"fade midpoint did not dirty the scene");
    rootY(.375f,"fade midpoint lost the destination clock");
    expect(tick(250),"fade endpoint did not publish");
    rootY(1,"incorrect clamped destination");
    expect(!tick(100) && !tick(100),"unchanged graph endpoint dirtied the scene");

    const auto morph = binding(scene,R"({"op":"animation.morph","morph":"lift","weightFrom":"weight"})");
    const auto clearMorph = binding(scene,R"({"op":"animation.morph","morph":"lift","clear":true})");
    apply(scene,morph,{{"weight",.5}});
    expect(tick(10),"morph override did not invalidate the held frame");
    near(scene.triangles()[0][1],{2.5f,1,1},"graph lost the morph override");
    expect(!tick(10),"held morph kept the unchanged graph dirty");
    apply(scene,clearMorph);
    expect(tick(10),"cleared morph override did not dirty the scene");
    near(scene.triangles()[0][1],{2.5f,1,0},"morph clear did not restore authored weight");

    const auto ik = binding(scene,R"({"op":"animation.ik","ik":"reach","targetFrom":"target","poleFrom":"pole"})");
    const auto clearIk = binding(scene,R"({"op":"animation.ik","ik":"reach","clear":true})");
    apply(scene,ik,{{"target",{1,1,0}},{"pole",{0,0,1}}});
    expect(tick(10),"IK did not invalidate the held frame");
    near(scene.triangles()[0][0],{1,1,0},"graph lost the IK override");
    expect(!tick(10),"held IK kept the unchanged graph dirty");
    apply(scene,clearIk);
    expect(tick(10),"cleared IK did not dirty the scene");
    rootY(1,"IK clear did not restore the graph pose");

    scene.play("arm","explicit",false,now);
    expect(tick(0),"explicit clip did not publish");
    rootY(-.75f,"explicit clip did not replace graph display");
    expect(tick(10),"graph did not publish after the explicit clip");
    rootY(1,"explicit clip masked the unchanged graph endpoint");
    expect(!tick(10),"recovered endpoint did not become idle");

    apply(scene,go,{{"flag",false}});
    expect(tick(250),"return fade did not dirty scene");
    rootY(.5f,"return fade lost the held source pose");
    expect(tick(250) && !tick(10),"return fade endpoint did not settle");
    rootY(0,"return fade did not reach idle");
    apply(scene,go,{{"flag",true}});
    expect(tick(250),"restarted fade did not dirty scene");
    rootY(.375f,"restarted fade did not restart destination at zero");
}

void multiMesh(const std::filesystem::path& root, const std::string& a, const std::string& b) {
    PlaybackScene scene(root, {{"deformation",{occurrence(a,"arm.mesh.json",0,0),occurrence(b,"other.mesh.json",1,3)}}});
    const auto morph = binding(scene, R"({"op":"animation.morph","morph":"lift","weightFrom":"weight"})");
    const auto clearMorph = binding(scene, R"({"op":"animation.morph","morph":"lift","clear":true})");
    const auto ik = binding(scene, R"({"op":"animation.ik","ik":"reach","targetFrom":"target","poleFrom":"pole"})");
    const auto clearIk = binding(scene, R"({"op":"animation.ik","ik":"reach","clear":true})");
    const auto parameter = binding(scene, R"({"op":"animation.parameter","parameter":"go","valueFrom":"flag"})");
    expect(!parameter.project({{"flag", 1}}), "boolean accepted a numeric marker input");
    expect(!ik.project({{"target",{1,2}}, {"pole",{0,0,1}}}), "IK accepted short coordinate array");
    rejects([&] { binding(scene, R"({"op":"animation.morph","morph":"missing","clear":true})"); }, "missing");
    apply(scene, morph, {{"weight", -0.5}});
    near(scene.triangles()[0][1], {2.5f,0,-1}, "unkeyed morph override did not deform first mesh");
    near(scene.triangles()[1][1], {5,0,-1}, "unkeyed morph override did not deform sibling mesh");
    rejects([&] { apply(scene, ik, {{"target",{0,1.75,0}},{"pole",{1,0,0}}}); }, "unreachable");
    // Mesh A can reach this goal; B has a shorter chain. Neither publishes.
    near(scene.triangles()[0][0], {2,0,0}, "later failure published earlier mesh IK");
    near(scene.triangles()[1][0], {4.5f,0,0}, "failed IK changed second mesh");
    scene.update();
    near(scene.triangles()[0][0], {2,0,0}, "unreachable goal persisted after rollback");
    apply(scene, ik, {{"target",{1,1,0}},{"pole",{1,0,0}}});
    near(scene.triangles()[0][0], {1,1,0}, "first mesh did not reach valid target");
    near(scene.triangles()[1][0], {4,1,0}, "second mesh did not reach valid target");
    apply(scene, clearIk);
    apply(scene, parameter, {{"flag", true}});
    near(scene.triangles()[0][0], {2,0.5f,0}, "parameter did not publish graph pose");
    near(scene.triangles()[1][1], {5,0.5f,-1}, "graph changed persistent morph override");
    apply(scene, clearMorph);
    near(scene.triangles()[1][1], {5,0.5f,0}, "clear did not restore authored morph weight");
}

Json lantern() {
    // Bind triangle was baked with worldFromModel=translate(10,2,-3).
    return Json::parse(R"({
      "instance":"lantern","mesh":"light.mesh.json","ranges":[{"offset":2,"count":1}],
      "source":{"instance":"arm","mesh":"arm.mesh.json","joint":"hand"},
      "jointFromModel":[1,0,0,0,0,1,0,0,0,0,1,-0.5],
      "modelFromWorld":[1,0,0,-10,0,1,0,-2,0,0,1,3]})");
}

void rigidSocket(const std::filesystem::path& root, Json body) {
    body.erase("graph"); // Finished clips hold their last sample when no graph is configured.
    body["clips"]["swing"] = Json::parse(R"({
      "format":"domiro.clip/1","rig":"arm","duration":1,"tracks":[{"joint":"hand",
      "translation":[{"time":0,"value":[1,0,0]},{"time":1,"value":[1,0.5,0]}],
      "rotation":[{"time":0,"value":[0,0,0,1]},{"time":1,"value":[0,0,0.7071067811865476,0.7071067811865476]}]}]})");
    const auto file = "pose-" + std::string(64,'9') + ".json";
    std::ofstream(root/file) << body;
    auto arm = occurrence(file,"arm.mesh.json",0,0);
    arm["transform"] = {0,-2,0,1, 1,0,0,-2, 0,0,1,1};
    auto peer = arm;
    peer["instance"] = "other";
    peer["triangleOffset"] = 1;
    peer["transform"][3] = -4;
    Json m{{"deformation",{arm,peer}},{"attachments",{lantern()}}};
    PlaybackScene scene(root,m);
    const auto time = Clock::now();
    scene.play("arm","swing",false,time);
    near(scene.triangles()[2][0], {3,1,0.5f}, "authored inverse did not recover local bind origin");
    near(scene.triangles()[2][2], {1,1,1.5f}, "rest pose did not apply source nonuniform scale");
    scene.update(time+std::chrono::seconds(1));
    near(scene.triangles()[2][0], {2,1,0.5f}, "lantern did not follow joint translation");
    near(scene.triangles()[2][1], {0,1,0.5f}, "lantern did not follow rotation in scaled source frame");
    near(scene.triangles()[2][2], {2,0,1.5f}, "lantern used the wrong composition order");
    near(scene.triangles()[1][0], {-2,1,1}, "lantern updated independent pose occurrence");
    near(scene.triangles()[3][0], {-8,-8,0}, "attachment changed untargeted static mesh");
    scene.update(time+std::chrono::seconds(2));
    near(scene.triangles()[2][2], {2,0,1.5f}, "lantern accumulated a pose");
    RenderScene rich;
    rich.triangles.resize(4);
    auto& t = rich.triangles[2];
    t.material = 7;
    t.vertices[0].uv = {0.125f,0.75f};
    t.model = t.model_vertices = 0;
    rich.models.push_back({{1,0,0,10, 0,1,0,2, 0,0,1,-3},2});
    rich.model_vertices.push_back({SceneModelVertex{{0,0,0}},SceneModelVertex{{1,0,0}},SceneModelVertex{{0,1,1}}});
    scene.bindShaderModels(rich);
    scene.syncDeformedPositions(rich);
    near(t.vertices[2].position, {2,0,1.5f}, "rich display diverged from pick triangles");
    const auto local = rich.model_vertices[0][2].position;
    const auto transformed = attachment_detail::affine(rich.models[0].world_from_model)
        .transformPoint({local.x,local.y,local.z});
    near(attachment_detail::renderPoint(transformed), t.vertices[2].position, "shader attachment affine still uses bind pose");
    for (const auto& v : t.vertices)
        near(v.normal, {0,0.70710678f,0.70710678f}, "world normal lost rotation or nonuniform scale");
    expect(t.material == 7 && t.vertices[0].uv.u == 0.125f, "attachment rewrote material input");
    expect(scene.conflictsWithAttachmentWriter("arm") && scene.conflictsWithAttachmentWriter("lantern") &&
           !scene.conflictsWithAttachmentWriter("other"), "writer conflicts did not respect exact names");

    const auto reject = [&](const auto& mutate, std::string_view reason) {
        auto bad = m;
        mutate(bad,bad["attachments"][0]);
        rejects([&]{ PlaybackScene invalid(root,bad); },reason);
    };
    reject([](auto&,auto& a){ a["source"]["mesh"] = "missing.mesh.json"; },"source mesh");
    reject([](auto&,auto& a){ a["source"]["joint"] = "missing"; },"source joint");
    reject([](auto&,auto& a){ a["instance"] = "arm"; },"different instances");
    reject([](auto&,auto& a){ a["instance"] = "other"; a["mesh"] = "arm.mesh.json"; },"is deformed");
    reject([](auto&,auto& a){ a["ranges"][0]["offset"] = 1; },"overlaps another");
    reject([](auto&,auto& a){ a["ranges"][0]["offset"] = 4; },"outside scene");
    reject([](auto&,auto& a){ a["modelFromWorld"][0] = 0; },"singular");
    reject([](auto& all,auto& a){ auto duplicate = a; all["attachments"].push_back(duplicate); },"duplicate attachment");
    const auto addGrab = [](auto& all, const char* name, int slot) {
        all["interaction"] = Json{{"grabs",Json::array({{{"instance",name},{"mesh","static.mesh.json"},
          {"face","triangle"},{"mode","static"},{"ranges",Json::array({{{"offset",slot},{"count",1}}})},
          {"moveRanges",Json::array({{{"offset",slot},{"count",1}}})}}})}};
    };
    reject([&](auto& all,auto&){ addGrab(all,"different",2); },"overlaps another");
    reject([&](auto& all,auto&){ addGrab(all,"lantern",3); },"static grab writer");
}

void grabbed(const std::filesystem::path& root, const std::string& a) {
    const auto interaction = Json::parse(R"({"rigs":[{"instance":"arm","mesh":"arm.mesh.json","returnSeconds":0.05,
       "bodies":[{"id":"hand","joint":"hand","mass":1,"inertia":[1,1,1]}],"joints":[]}],
       "grabs":[{"instance":"arm","mesh":"arm.mesh.json","face":"hand","mode":"rig","body":"hand",
          "point":[0.1,0.1,0],"ranges":[{"offset":0,"count":1}]}]})");
    // Both occurrences use the same compiled resource (cached by PlaybackScene).
    auto first = occurrence(a, "arm.mesh.json", 0, 0);
    first["transform"] = {0,-2,0,1, 1,0,0,-2, 0,0,1,1};
    auto second = first;
    second["instance"] = "other";
    second["triangleOffset"] = 1;
    second["transform"][3] = -4;
    PlaybackScene scene(root, {{"deformation",{first,second}},{"interaction",interaction},{"attachments",{lantern()}}});
    near(scene.triangles()[0][0], {3,1,1}, "nonidentity rig bind changed the authored hand in rest");
    near(scene.triangles()[1][0], {-2,1,1}, "second occurrence lost its world transform");

    Camera camera;
    camera.projection = ProjectionKind::perspective;
    camera.eye = {0,2,7};
    constexpr int width = 640, height = 400;
    const CameraView view(camera,{width,height});
    const auto hand = scene.worldAnchor("arm","arm.mesh.json","hand",{0.1f,0.1f,0});
    near(hand, {2.8f,1.1f,1}, "joint-local point did not reach rendered face");
    const auto point = view.project(hand);
    expect(point.inside, "hand projection lies outside the perspective viewport");
    const auto ray = view.pickRay(point.x,point.y);
    const double t = (hand.z-ray.origin.z)/ray.direction.z;
    expect(ray.t_min < t && t < ray.t_max, "hand lies outside the visible ray segment");
    near({float(ray.origin.x+t*ray.direction.x),float(ray.origin.y+t*ray.direction.y),
          float(ray.origin.z+t*ray.direction.z)}, hand, "projected pick ray missed the hand plane");
    const auto frame = render(scene.triangles(),width,height,camera);
    expect(frame.pixels.at(std::size_t(point.y)*width+std::size_t(point.x)).a == 255,
           "projected hand point missed rendered coverage");
    const auto other = view.project(scene.worldAnchor("other","arm.mesh.json","hand",{0.1f,0.1f,0}));
    expect(other.inside && !scene.pointerPress(view,other.x,other.y), "pick grant leaked to other occurrence");
    expect(scene.pointerPress(view,point.x,point.y), "projected rendered hand did not acquire physics ownership");
    std::cout << "T03 hand world=(" << hand.x << ',' << hand.y << ',' << hand.z << ") pixel=("
              << point.x << ',' << point.y << ") ray t=" << t << '\n';
    const auto seekAt = Clock::now();
    scene.play("arm","raised",false,seekAt);
    expect(scene.seekClip("arm","raised",0,seekAt),"held pose rejected a valid seek");
    near(scene.triangles()[0][0],{3,1,1},"seek overwrote held physics geometry");
    scene.stopClip("arm");
    const auto parameter = binding(scene, R"({"op":"animation.parameter","parameter":"go","valueFrom":"flag"})");
    const auto morph = binding(scene, R"({"op":"animation.morph","morph":"lift","weightFrom":"weight"})");
    apply(scene, parameter, {{"flag",true}});
    apply(scene, morph, {{"weight",0.5}});
    near(scene.triangles()[0][0], {3,1,1}, "graph parameter overwrote held physics geometry");
    near(scene.triangles()[2][0], {3,1,0.5f}, "accessory did not retain the held pose");
    near(scene.triangles()[0][1], {3,1.5f,2}, "held geometry did not receive live override morph");
    expect(scene.pointerRelease(), "held instance did not release");
    for (int i = 0; i < 10; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        scene.update();
    }
    near(scene.triangles()[0][0], {2,1,1}, "release did not rejoin the updated graph");
    near(scene.triangles()[2][0], {2,1,0.5f}, "accessory did not follow physics return");
    near(scene.triangles()[0][1], {2,1.5f,2}, "return dropped the morph override");
    near(scene.triangles()[1][0], {-2,1,1}, "posed occurrence changed sibling hand");
    near(scene.triangles()[1][1], {-2,1.5f,1}, "posed occurrence changed sibling morph");
}

void clipTransport(const std::filesystem::path& root) {
    auto asset = Json::parse(source);
    asset.erase("graph");
    asset["clips"]["reach"] = Json::parse(R"({
      "format":"domiro.clip/1","rig":"arm","duration":4,
      "tracks":[{"joint":"root","translation":[{"time":0,"value":[0,0,0]},{"time":4,"value":[0,2,0]}]}],
      "markers":[{"time":1,"name":"passed"},{"time":4,"name":"end"}]})");
    auto sibling = asset;
    sibling["mesh"]["path"] = sibling["skin"]["mesh"] = "other.mesh.json";
    const auto a = "pose-" + std::string(64,'1') + ".json";
    const auto b = "pose-" + std::string(64,'2') + ".json";
    std::ofstream(root/a) << asset;
    std::ofstream(root/b) << sibling;
    auto peer = occurrence(a,"arm.mesh.json",2,5);
    peer["instance"] = "peer";
    const auto makeScene = [&] { return Json{{"deformation",{
        occurrence(a,"arm.mesh.json",0,0),occurrence(b,"other.mesh.json",1,3),peer}}}; };
    PlaybackScene scene(root,makeScene());
    const auto start = Clock::now();
    const auto at = [&](int millis){return start+std::chrono::milliseconds(millis);};
    const auto time = [&](double want, int millis) {
        expect(scene.playbackTime("arm","reach",at(millis)) == want,"transport clock did not match sampled time");
    };
    const auto y = [&](float height) {
        near(scene.triangles()[0][0],{2,height,0},"transport sampled incorrect body joint");
        near(scene.triangles()[1][0],{5,height,0},"transport did not align sibling mesh");
    };
    scene.play("arm","reach",true,start);
    scene.play("peer","reach",false,start);
    scene.update(at(1000));
    y(0.5f);
    expect(scene.pauseClip("arm","reach",at(1250)),"running clip failed to pause");
    scene.update(at(2000));
    y(0.625f);
    time(1.25,2000);
    near(scene.triangles()[2][0],{7,1,0},"pause affected independent playing occurrence");
    scene.stopClip("peer");
    expect(!scene.update(at(3000)) && !scene.active(),"frozen scene kept requesting or publishing frames");
    expect(!scene.seekClip("arm","idle",1,at(3000)) && !scene.seekClip("arm","reach",5,at(3000)) &&
           !scene.setClipRate("arm","reach",0,at(3000)) && !scene.resumeClip("arm","reach",at(2999)),
           "invalid transport operation was accepted");
    time(1.25,3000);
    animation::ClipMarkerCursor wait(scene.markedClip("arm","reach","passed"),"reach",animation::Playback::Loop);
    const auto hit = wait.advance(1.25);
    expect(hit.count == 1 && hit.names[0] == "passed","initial marker did not fire");
    expect(scene.seekClip("arm","reach",4,at(3000)),"loop endpoint seek failed");
    wait.seek(*scene.playbackTime("arm","reach",at(3000)));
    expect(wait.advance(4).count == 0,"seek emitted a skipped marker");
    y(2);
    scene.update(at(3500));
    y(2);
    expect(scene.setClipRate("arm","reach",2,at(3500)) && scene.resumeClip("arm","reach",at(4000)),
           "rate/resume did not accept paused clip");
    time(4.5,4250);
    scene.update(at(4250));
    y(0.25f);
    expect(scene.setClipRate("arm","reach",0.5,at(4500)), "running rate change failed");
    time(5.25,5000);
    scene.update(at(5000));
    y(0.625f);
    scene.stopClip("arm");
    expect(!scene.playbackTime("arm","reach",at(5100)) && !scene.pauseClip("arm","reach",at(5100)),
           "stop retained live transport state");
    scene.play("arm","reach",false,at(5100));
    time(0.5,5600);
    scene.update(at(5600));
    y(0.25f);
    time(4,9100);
    scene.update(at(9100));
    y(2);
    expect(!scene.playbackTime("arm","reach",at(9100)),"non-loop endpoint did not complete");
    scene.play("arm","raised",true,at(9100));
    scene.update(at(9100));
    y(0.5f);
    expect(!scene.playbackTime("arm","raised",at(9100)),"zero-duration loop did not complete");

    // A later mesh can reject the sampled pose even with aligned clocks.
    sibling["clips"]["reach"]["tracks"][0]["translation"][1]["value"] = {0,4,0};
    std::ofstream(root/b) << sibling;
    PlaybackScene canFail(root,makeScene());
    const auto failStart = Clock::now();
    const auto ik = binding(canFail,R"({"op":"animation.ik","ik":"reach","targetFrom":"target","poleFrom":"pole"})");
    apply(canFail,ik,{{"target",{0,1.5,0}},{"pole",{1,0,0}}});
    canFail.play("arm","reach",false,failStart);
    const auto before = canFail.triangles();
    expect(!canFail.seekClip("arm","reach",4,failStart),"seek accepted unreachable second mesh");
    expect(canFail.playbackTime("arm","reach",failStart)==0,"failed seek mutated the clock");
    expect(canFail.pauseClip("arm","reach",failStart),"could not freeze rejected seek fixture");
    const auto rejected = canFail.queryClip("arm","reach");
    expect(rejected && rejected->seconds == 0 && rejected->paused,"failed seek leaked into status");
    near(canFail.triangles()[0][1],before[0][1],"failed second mesh seek published first mesh");
    near(canFail.triangles()[1][1],before[1][1],"failed seek changed second mesh");

    sibling["clips"]["reach"]["duration"] = 8;
    std::ofstream(root/b) << sibling;
    PlaybackScene legacy(root,makeScene());
    const auto legacyStart = Clock::now();
    expect(legacy.canPlay("arm","reach") && !legacy.commonClipDuration("arm","reach"),"legacy mixed durations rejected or aligned");
    legacy.play("arm","reach",false,legacyStart);
    expect(!legacy.queryClip("arm","reach"),"unaligned mesh clocks exposed a status");
    expect(!legacy.pauseClip("arm","reach",legacyStart) && !legacy.seekClip("arm","reach",1,legacyStart),
           "transport accepted mismatched mesh durations");
    legacy.update(legacyStart+std::chrono::seconds(4));
    expect(legacy.playbackTime("arm","reach",legacyStart+std::chrono::seconds(5)) == 5,
           "shorter mesh incorrectly ended legacy sibling playback");
    std::cout << "clip transport: frozen y=0.625, loop endpoint y=2, wrapped resume y=0.25\n";

    auto manifest = makeScene();
    manifest["lifecycleModels"] = Json::array({{{"id","arm"},{"triangleOffset",0},{"triangleCount",2}}});
    PlaybackScene status(root,manifest);
    expect(!status.queryClip("arm","reach"),"idle arm has an active clip snapshot");
    const auto real = Clock::now();
    status.play("peer","reach",true,real-std::chrono::seconds(5));
    const auto wrapped = status.queryClip("peer","reach");
    expect(wrapped && wrapped->seconds >= 1 && wrapped->seconds < 4 && wrapped->duration == 4 &&
           wrapped->rate == 1 && wrapped->loop && !wrapped->paused,"query did not wrap running clock");
    expect(status.pauseClip("peer","reach",real),"could not freeze wrapped clock");
    const auto frozen = status.queryClip("peer","reach");
    expect(frozen && frozen->paused && frozen->seconds == 1,"wrapped phase did not freeze");
    status.stopClip("peer");
    // Synthetic UI time keeps the query's wall clock before the anchor, so
    // exact committed state is testable without timing-sensitive sleeps.
    const auto anchor = real+std::chrono::hours(1);
    status.play("arm","raised",false,anchor);
    const auto instant = status.queryClip("arm","raised");
    expect(instant && instant->duration == 0,"scheduled zero-duration clip missing");
    status.update(anchor);
    expect(!status.queryClip("arm","raised"),"completed zero-duration clip still published");

    sibling["clips"]["reach"] = asset["clips"]["reach"];
    std::ofstream(root/b) << sibling;
    PlaybackScene threaded(root,manifest);
    const auto clip = "reach";
    const auto model = "arm";
    threaded.play(model,clip,true,anchor);
    threaded.play("peer",clip,true,anchor);
    expect(threaded.queryClip(model,clip).has_value(),"aligned clip did not publish a snapshot");
    std::atomic<bool> ready{false}, done{false};
    bool coherent = true;
    bool sawActive = false;
    std::thread serving([&] {
        while (!done.load()) {
            const auto snap = threaded.queryClip(model,clip);
            coherent &= !snap || (snap->duration == 4 && (snap->seconds == 0 || snap->seconds == 4) &&
                        (snap->rate == 1 || snap->rate == 2) && snap->loop);
            coherent &= !threaded.queryClip(model,"unrelated");
            sawActive |= snap.has_value();
            ready.store(true);
            std::this_thread::yield();
        }
    });
    while (!ready.load()) std::this_thread::yield();
    try {
        for (int i = 0; i < 200; ++i) {
            threaded.play(model,clip,true,anchor);
            expect(threaded.pauseClip(model,clip,anchor) && threaded.setClipRate(model,clip,2,anchor) &&
                   threaded.seekClip(model,clip,4,anchor),"snapshot transport command was rejected");
            const auto snap = threaded.queryClip(model,clip);
            expect(snap && snap->paused && snap->rate == 2 && snap->seconds == 4 && snap->loop,
                   "paused loop end seek did not publish the inclusive endpoint");
            expect(threaded.resumeClip(model,clip,anchor),"snapshot resume was rejected");
            const auto resumed = threaded.queryClip(model,clip);
            expect(resumed && !resumed->paused,"resume was not published");
            if (i % 2 == 0) {
                threaded.play(model,"idle",false,anchor);
                expect(!threaded.queryClip(model,clip) && threaded.queryClip(model,"idle"),
                       "replaced clip remained queryable");
                threaded.stopClip(model);
            } else {
                expect(threaded.deactivate(model) && threaded.reactivate(model),"snapshot remount failed");
                expect(!threaded.queryClip(model,clip),"inactive clip remained queryable");
            }
            expect(!threaded.queryClip(model,clip),"stop or remount leaked old clip status");
            expect(!threaded.queryClip(model,"idle"),"explicit stop leaked clip status");
        }
    } catch (...) {
        done.store(true);
        serving.join();
        throw;
    }
    done.store(true);
    serving.join();
    expect(coherent && sawActive,"serving thread did not see coherent live transport state");
    expect(threaded.queryClip("peer",clip).has_value(),"arm transitions cleared the peer snapshot");
    threaded.play(model,clip,false,anchor);
    threaded.update(anchor+std::chrono::seconds(4));
    expect(!threaded.queryClip(model,clip),"natural completion leaked clip status");
}

void occurrenceLifecycle(const std::filesystem::path& root, const std::string& asset) {
    auto a = occurrence(asset,"arm.mesh.json",0,-2);
    auto b = occurrence(asset,"arm.mesh.json",1,0);
    b["instance"] = "other";
    auto interaction = Json::parse(R"({"rigs":[{"instance":"arm","mesh":"arm.mesh.json","returnSeconds":0.3,
       "gravity":[0,0,0],"bodies":[{"id":"hand","joint":"hand","mass":1,"inertia":[1,1,1]}],"joints":[]}],
       "grabs":[{"instance":"arm","mesh":"arm.mesh.json","face":"hand","mode":"rig","body":"hand",
          "point":[0.1,0.1,0],"ranges":[{"offset":0,"count":1}]}]})");
    auto rig = interaction["rigs"][0], grab = interaction["grabs"][0];
    rig["instance"] = grab["instance"] = "other";
    grab["ranges"][0]["offset"] = 1;
    interaction["rigs"].push_back(rig);
    interaction["grabs"].push_back(grab);
    Json m{{"deformation",{a,b}},{"interaction",interaction},{"lifecycleModels",Json::array({
        {{"id","arm"},{"triangleOffset",0},{"triangleCount",1}},
        {{"id","other"},{"triangleOffset",1},{"triangleCount",1}}
    })}};
    PlaybackScene scene(root,m);
    const auto go = binding(scene,R"({"op":"animation.parameter","parameter":"go","valueFrom":"flag"})");
    const auto morph = binding(scene,R"({"op":"animation.morph","morph":"lift","weightFrom":"weight"})");
    Camera camera;
    camera.eye = {2,0,6};
    camera.target = {2,0,0};
    const CameraView view(camera,{640,400});
    auto pick = [&](std::string_view id) {
        const auto p = view.project(scene.worldAnchor(id,"arm.mesh.json","hand",{0.12f,0.12f,0}));
        expect(p.inside && scene.pointerPress(view,p.x,p.y), "lifecycle fixture did not grab target");
        expect(scene.capturedInstance() == id, "lifecycle captured the wrong target");
        return p;
    };
    const auto nearRest = [&] {
        near(scene.triangles()[0][0], {1,-1,0}, "remount retained a previous joint pose");
        near(scene.triangles()[0][1], {1.5f,-1,0}, "remount retained a previous morph");
    };
    apply(scene,go,{{"flag",true}});
    apply(scene,morph,{{"weight",0.5}});
    near(scene.triangles()[0][1], {1.5f,-0.5f,1}, "animated precondition absent");
    const auto held = pick("arm");
    const auto oldTriangles = scene.triangles();
    expect(scene.deactivate("arm") && !scene.mounted("arm") && !scene.capturedInstance(), "deactivation retained held pointer");
    expect(!scene.pointerRelease() && !scene.pointerMove(view,held.x,held.y), "retired capture received stale input");
    expect(!scene.pointerPress(view,held.x,held.y,oldTriangles), "retired geometry accepted a stale pick");
    expect(!scene.canPlay("arm","raised") && !scene.applyControl(*go.project({{"flag",true}})) &&
           !scene.hasAnchor("arm","arm.mesh.json","hand"), "inactive animation accepted an action");
    auto rich = RenderScene{};
    rich.triangles.resize(scene.triangles().size());
    scene.syncDeformedPositions(rich);
    const auto frame = render(scene.triangles(),640,400,camera);
    expect(frame.pixels.at(std::size_t(held.y)*640+std::size_t(held.x)).a == 0, "retired slot left visible pixels");
    for (const auto& v : rich.triangles[0].vertices) near(v.position,{},"rich slot stayed visible");
    expect(scene.reactivate("arm"), "arm failed to remount at its reserved slot");
    nearRest();
    scene.update();
    nearRest();
    const auto drag = pick("arm");
    expect(scene.pointerMove(view,drag.x+40,drag.y), "could not displace the remounted hand");
    auto tick = Clock::now();
    for (int i = 0; i < 8; ++i) scene.update(tick += std::chrono::milliseconds(17));
    const float displaced = scene.triangles()[0][0].x;
    expect(displaced > 1.1f, "remounted rig did not simulate after fresh capture");
    expect(scene.pointerRelease(), "return did not start");
    scene.update(tick + std::chrono::milliseconds(40));
    const auto returning = scene.triangles()[0][0];
    expect(returning.x > 1 && returning.x < displaced, "did not observe an intermediate return");
    pick("other");
    expect(scene.deactivate("arm") && scene.capturedInstance() == "other", "retirement disturbed independent held occurrence");
    expect(scene.reactivate("arm") && scene.capturedInstance() == "other", "remount disturbed independent held occurrence");
    nearRest();
    expect(scene.pointerRelease(), "surviving capture could not release");
    near(scene.triangles()[1][0], {3,-1,0}, "peer geometry changed during retirement and remount");
    expect(!scene.allowsStaticTransform("unknown",0,1,m), "property transform accepted lifecycle span alias");
    auto invalid = m;
    invalid["lifecycleModels"][0]["triangleOffset"] = 2;
    rejects([&] { PlaybackScene bad(root,invalid); },"contain");
    invalid = m;
    invalid["attachments"] = Json::array({lantern()});
    rejects([&] { PlaybackScene bad(root,invalid); },"attachment source");
    std::cout << "lifecycle: held/no pixels, reset, mid-return x=" << returning.x << ", peer capture retained\n";
}

void sharedSkins(const std::filesystem::path& root, Json body) {
    body["clips"]["reach"] = Json::parse(R"({
      "format":"domiro.clip/1","rig":"arm","duration":2,
      "tracks":[{"joint":"hand","translation":[{"time":0,"value":[1,0,0]},{"time":2,"value":[1,2,0]}]}],
      "morphWeights":{"cloth":[{"time":0,"value":0.25},{"time":2,"value":0.25}]}})");
    body["clips"]["idle"]["morphWeights"] = Json::parse(R"({"cloth":[{"time":0,"value":0.25}]})");
    body["restClip"] = "idle";
    body["mesh"]["vertices"][1]["morphs"]["cloth"] = {0,0,-1};
    auto garment = body;
    garment["mesh"]["path"] = garment["skin"]["mesh"] = "garment.mesh.json";
    garment["skin"]["inverseBind"]["hand"][3] = -2.5;
    for (auto& vertex : garment["mesh"]["vertices"]) {
        vertex["position"][1] = vertex["position"][1].get<double>() + 1;
        vertex["weights"] = {{"root", 0.5}, {"hand", 0.5}};
    }
    garment["mesh"]["vertices"][0]["morphs"] = {{"cloth", {0,0,2}}};
    auto incompatible = garment;
    incompatible["mesh"]["path"] = incompatible["skin"]["mesh"] = "independent.mesh.json";
    incompatible["rig"]["joints"][1]["rest"]["translation"][0] = 0.5;
    const std::string d = "pose-" + std::string(64, 'd') + ".json";
    const std::string e = "pose-" + std::string(64, 'e') + ".json";
    const std::string f = "pose-" + std::string(64, 'f') + ".json";
    std::ofstream(root / d) << body;
    std::ofstream(root / e) << garment;
    std::ofstream(root / f) << incompatible;
    std::ofstream layout(root / "scene.tri");
    layout << "DOMIRO_TRIANGLES 1\n";
    for (int i = 0; i < 5; ++i) layout << "0 0 0 1 0 0 0 1 0\n";
    layout.close();

    auto bodyRow = occurrence(d, "arm.mesh.json", 0, -2);
    bodyRow["transform"][7] = 1;
    bodyRow["transform"][11] = 1;
    auto row = [&](const std::string& file, const char* mesh, int offset, bool idle) {
        auto result = bodyRow;
        result["resource"] = file;
        result["mesh"] = mesh;
        result["triangleOffset"] = offset;
        if (idle) {
            result["instance"] = "idle";
            result["transform"][3] = -5;
        }
        return result;
    };
    Json manifest = {{"deformation",{bodyRow,row(e,"garment.mesh.json",1,false),
        row(d,"arm.mesh.json",2,true),row(e,"garment.mesh.json",3,true),
        row(f,"independent.mesh.json",4,false)}}};
    const auto checkAnimation = [&](PlaybackScene& scene, Clock::time_point time) {
        scene.play("arm","reach",false,time);
        scene.update(time + std::chrono::milliseconds(500));
        near(scene.triangles()[0][0], {1,0.5f,1}, "partial hand track did not move body");
        near(scene.triangles()[1][0], {1.25f,1.25f,1.5f}, "garment lost its half weight, inverse bind or morph");
        near(scene.worldAnchor("arm","garment.mesh.json","hand",{}), {1,0.5f,1}, "garment socket disagrees with body");
        near(scene.triangles()[2][0], {-2,0,1}, "body clip leaked to idle occurrence");
        near(scene.triangles()[3][0], {-1.75f,1,1.5f}, "garment clip leaked to idle occurrence");
    };
    {
        PlaybackScene scene(root,manifest);
        checkAnimation(scene,Clock::now());
    }
    manifest["interaction"] = Json::parse(R"({"rigs":[{"instance":"arm","mesh":"arm.mesh.json",
      "returnSeconds":0.2,"gravity":[0,0,0],"bodies":[{"id":"hand","joint":"hand","mass":1,"inertia":[1,1,1]}],
      "joints":[]}],"grabs":[{"instance":"arm","mesh":"arm.mesh.json","face":"hand","mode":"rig","body":"hand",
      "point":[0.1,0.1,0],"ranges":[{"offset":0,"count":1}]}]})");
    PlaybackScene scene(root,manifest);
    const auto time = Clock::now();
    checkAnimation(scene,time);
    Camera camera;
    camera.eye = {0,2,7};
    camera.projection = ProjectionKind::perspective;
    const CameraView view(camera,{640,400});
    const auto pick = view.project(scene.worldAnchor("arm","arm.mesh.json","hand",{0.1f,0.1f,0}));
    expect(pick.inside && scene.pointerPress(view,pick.x,pick.y), "could not pick the body writer");
    expect(scene.pointerMove(view,pick.x+35,pick.y), "could not drag the body writer");
    auto frame = time + std::chrono::milliseconds(500);
    scene.play("arm","idle",false,frame);
    RenderScene shader;
    shader.triangles.resize(scene.triangles().size());
    shader.models.push_back({bodyRow.at("transform").get<std::array<double,12>>(),1});
    shader.model_vertices.resize(1);
    shader.triangles[1].model = shader.triangles[1].model_vertices = 0; // Follower only, not the granted face.
    scene.bindShaderModels(shader);
    const auto checkComposed = [&] {
        const auto hand = scene.worldAnchor("arm","arm.mesh.json","hand",{});
        near(scene.triangles()[0][0], hand, "body geometry does not match held socket");
        near(scene.worldAnchor("arm","garment.mesh.json","hand",{}), hand, "garment did not follow held socket");
        const auto h = scene.worldAnchor("arm","arm.mesh.json","hand",{0.5f,1,0.5f});
        near(scene.triangles()[1][0], {0.5f*(1+h.x),0.5f*(1+h.y),0.5f*(1.5f+h.z)},
             "garment did not apply its own half weights and single morph to the displayed pose");
        scene.syncDeformedPositions(shader);
        const auto local = shader.model_vertices[0][0].position;
        const auto world = attachment_detail::affine(shader.models[0].world_from_model)
            .transformPoint({local.x,local.y,local.z});
        near(attachment_detail::renderPoint(world), scene.triangles()[1][0],
             "shader follower used the sampled skeleton instead of the displayed solver pose");
        near(scene.worldAnchor("arm","independent.mesh.json","hand",{}), {0.5f,0,1},
             "unmatched rig rest followed a foreign display pose");
        near(scene.triangles()[3][0], {-1.75f,1,1.5f}, "ragdoll changed an independent idle occurrence");
        return hand;
    };
    for (int i = 0; i < 10; ++i) scene.update(frame += std::chrono::milliseconds(17));
    const auto held = checkComposed();
    expect(held.x > 1.1f, "grab did not displace the visible joint");
    expect(scene.pointerRelease(), "body writer did not release");
    scene.update(frame += std::chrono::milliseconds(50));
    const auto returning = checkComposed();
    expect(returning.x > 1 && returning.x < held.x, "no intermediate shared return frame");
    for (int i = 0; i < 16; ++i) scene.update(frame += std::chrono::milliseconds(17));
    near(checkComposed(), {1,0,1}, "body and garment did not hand back together");

    manifest["jointChains"] = Json::parse(R"([
      {"instance":"arm","mesh":"garment.mesh.json","joints":["elbow","hand"]}])");
    try {
        PlaybackScene competing(root,manifest);
        throw std::runtime_error("expected compatible competing pose writers to be rejected");
    } catch (const std::invalid_argument& error) {
        expect(std::string_view(error.what()).find("pose writers") != std::string_view::npos,
               "competing writer rejected for an unexpected reason");
    }
    std::cout << "multi-skin held x=" << held.x << ", return x=" << returning.x << '\n';
}

void authoredSkinNormals(const std::filesystem::path& root) {
    auto body = Json::parse(source);
    body.erase("graph");
    auto& mesh = body["mesh"];
    mesh["vertices"][0]["normal"] = {1,0,0};
    mesh["vertices"][1]["normal"] = {1,0,0};
    mesh["vertices"][1]["weights"] = {{"root",1},{"hand",1}};
    auto split = mesh["vertices"][0];
    split["normal"] = {0,1,1};
    split["uv"] = {0.5,0.5};
    mesh["vertices"].push_back(split);
    mesh["triangles"].push_back({{"faceId","split"},{"indices",{3,1,2}}});
    body["clips"]["swing"] = Json::parse(R"({
      "format":"domiro.clip/1","rig":"arm","duration":1,"tracks":[{"joint":"hand",
      "rotation":[{"time":0,"value":[0,0,0,1]},{"time":1,"value":[0,0,0.7071067811865476,0.7071067811865476]}]}]})");
    const auto file = "pose-" + std::string(64,'8') + ".json";
    std::ofstream(root/file) << body;
    auto arm = occurrence(file,"arm.mesh.json",0,0);
    arm["triangleCount"] = 2;
    arm["transform"] = {2,1,0,10, 0,1,0,20, 0,0,1,30};
    PlaybackScene scene(root,Json{{"deformation",{arm}}});
    RenderScene rich;
    rich.triangles.resize(scene.triangles().size());
    auto& left = rich.triangles[0];
    auto& right = rich.triangles[1];
    right.material = 7;
    right.vertices[0].uv = {0.5f,0.5f};
    right.vertices[0].uv2 = {0.25f,0.75f};
    rich.models.push_back({arm.at("transform").get<std::array<double,12>>(),0});
    rich.model_vertices.resize(2);
    left.model = right.model = 0;
    left.model_vertices = 0;
    right.model_vertices = 1;
    scene.bindShaderModels(rich);
    scene.syncDeformedPositions(rich);
    near(left.vertices[0].normal, {0.70710678f,-0.70710678f,0}, "bind normal ignored world shear");
    PlaybackScene::IndexedFrame rest, swung;
    expect(scene.poseOnlyGeometry(),"independent skin not eligible for indexed frames");
    scene.captureIndexedFrame(rest);
    auto worker = rich;
    const auto time = Clock::now();
    scene.play("arm","swing",false,time);
    scene.update(time+std::chrono::seconds(1));
    scene.syncDeformedPositions(rich);
    scene.captureIndexedFrame(swung);
    PlaybackScene::IndexedFrame shader;
    scene.captureIndexedFrame(shader,true);
    for (const auto& mesh:shader.meshes) {
        const auto& indices=mesh.asset->triangles();
        for (std::size_t t=0;t<indices.size();++t) for(unsigned j=0;j<3;++j) {
            const auto& v=mesh.vertices[indices[t][j]].local;
            const auto& expected=rich.model_vertices[rich.triangles[mesh.offset+t].model_vertices][j];
            near(v.position,expected.position,"local-only position does not follow swing");
            near(v.normal,expected.normal,"local-only split normal diverged");
        }
    }
    expect(rest.revision!=swung.revision,"pose publication reused the rest revision");
    swung.apply(worker);
    for (unsigned t=0;t<2;++t) for (unsigned j=0;j<3;++j) {
        const auto& a=worker.triangles[t].vertices[j];
        const auto& b=rich.triangles[t].vertices[j];
        near(a.normal,b.normal,"worker lost split normals");
        near(a.position,b.position,"worker lost posed world positions");
        near(worker.model_vertices[t][j].normal,rich.model_vertices[t][j].normal,"worker lost local normal");
        near(worker.model_vertices[t][j].position,rich.model_vertices[t][j].position,"worker lost local position");
    }
    rest.apply(worker);
    near(worker.triangles[0].vertices[0].normal,{0.70710678f,-0.70710678f,0},"in-flight pose changed after capture");
    expect(worker.triangles[1].material==7 && worker.triangles[1].vertices[0].uv2.u==0.25f,
           "replaying a pose replaced static material or UV");
    near(left.vertices[0].normal, {0,1,0}, "authored split normal did not follow the bone");
    near(right.vertices[0].normal, {-0.40824829f,0.40824829f,0.81649658f}, "split seam lost its own normal");
    near(left.vertices[1].normal, {0.70710678f,0.70710678f,0}, "normal used the wrong weighted skin map");
    near(left.vertices[2].normal, {}, "missing normals must retain the face-normal sentinel");
    near(left.vertices[0].position, right.vertices[0].position, "normal seam split the deformed position");
    near(rich.model_vertices[0][1].position, {2.25f,.25f,0}, "bone-deformed VERTEX was not in mesh-local space");
    near(left.vertices[1].position, {14.75f,20.25f,30}, "same bone pose did not publish shear and translation to world geometry");
    near(rich.model_vertices[0][0].normal, {0,1,0}, "bone-deformed NORMAL was not model-local");
    near(rich.model_vertices[1][0].normal, {-0.7071068f,0,0.7071068f}, "model-space split normal lost its own skin result");
    expect(rich.models.front().world_from_model == arm.at("transform").get<std::array<double,12>>(),
           "skin pose must not move the object frame");
    expect(right.material==7 && right.vertices[0].uv.u==0.5f && right.vertices[0].uv2.u==0.25f,
           "normal update changed material or UVs");
}

void passiveIndexedSkin(const std::filesystem::path& root) {
    const auto fixture = root / "passive-indexed";
    std::filesystem::create_directories(fixture);
    std::ofstream(fixture / "scene.tri")
        << "DOMIRO_TRIANGLES 1\n0 0 0 1 0 0 0 1 0\n0 0 0 1 0 0 0 1 0\n";
    auto body = Json::parse(source);
    body.erase("graph");
    body["mesh"]["vertices"][0]["normal"] = {1,0,0};
    auto garment = body;
    garment["mesh"]["path"] = garment["skin"]["mesh"] = "spring-garment.mesh.json";
    garment["mesh"]["vertices"][0]["position"][1] = 0.5;
    garment["mesh"]["vertices"][0]["weights"] = {{"root",0.5},{"hand",0.5}};
    const auto bodyFile = "pose-" + std::string(64,'4') + ".json";
    const auto garmentFile = "pose-" + std::string(64,'5') + ".json";
    std::ofstream(fixture/bodyFile) << body;
    std::ofstream(fixture/garmentFile) << garment;
    auto arm = occurrence(bodyFile,"arm.mesh.json",0,3);
    auto cloth = occurrence(garmentFile,"spring-garment.mesh.json",1,3);
    Json manifest{{"deformation",{arm}},{"jointChains",Json::parse(R"([
      {"instance":"arm","mesh":"arm.mesh.json","joints":["elbow","hand"],
       "gravity":[0,-20,0],"dampingPerSecond":4,"maxSwingRadians":1}])")}};
    const auto fall = [](PlaybackScene& scene) {
        auto time = Clock::now();
        for (int i = 0; i < 10; ++i) scene.update(time += std::chrono::milliseconds(17));
    };
    {
        // A follower also publishes triangles; it must not mask a stale exact-writer revision.
        PlaybackScene writer(fixture,manifest);
        const auto revision = writer.poseRevision();
        fall(writer);
        expect(writer.poseRevision() != revision, "passive writer alone did not invalidate the indexed packet");
    }
    manifest["deformation"].push_back(cloth);
    PlaybackScene scene(fixture,manifest);
    expect(scene.poseOnlyGeometry() && !scene.hasGrabs(), "passive chains not eligible for retained indexed geometry");
    RenderScene expanded;
    expanded.triangles.resize(2);
    expanded.models.push_back({cloth.at("transform").get<std::array<double,12>>(),1});
    expanded.model_vertices.resize(1);
    auto& row = expanded.triangles[1];
    row.model = row.model_vertices = 0; // Ordinary exact writer, shader-local follower.
    row.material = 7;
    row.vertices[0].uv2 = {0.25f,0.75f};
    scene.bindShaderModels(expanded);
    scene.syncDeformedPositions(expanded);
    const auto initial = expanded;
    auto worker = expanded;
    const auto compare = [&](const RenderScene& expected) {
        for (std::size_t t=0;t<2;++t) for (std::size_t j=0;j<3;++j) {
            near(worker.triangles[t].vertices[j].position, expected.triangles[t].vertices[j].position,
                 "passive indexed world position diverged from expanded geometry");
            near(worker.triangles[t].vertices[j].normal, expected.triangles[t].vertices[j].normal,
                 "passive indexed authored world normal diverged from expanded geometry");
        }
        for (std::size_t j=0;j<3;++j) {
            near(worker.model_vertices[0][j].position, expected.model_vertices[0][j].position,
                 "passive indexed shader-local position diverged from expanded geometry");
            near(worker.model_vertices[0][j].normal, expected.model_vertices[0][j].normal,
                 "passive indexed shader-local normal diverged from expanded geometry");
        }
    };
    PlaybackScene::IndexedFrame rest, next;
    scene.captureIndexedFrame(rest);
    scene.captureIndexedFrame(next);
    expect(rest.revision == next.revision, "initial passive captures changed the pose revision");
    next.apply(worker);
    compare(initial);
    fall(scene);
    scene.syncDeformedPositions(expanded);
    scene.captureIndexedFrame(next); // The renderer recycles packet storage.
    expect(rest.revision != next.revision, "passive motion kept the initial pose revision");
    next.apply(worker);
    compare(expanded);
    for (std::size_t t=0;t<2;++t) {
        const auto& before = initial.triangles[t].vertices[0];
        const auto& after = worker.triangles[t].vertices[0];
        expect(after.position.y < before.position.y - 0.01f && after.normal.y < before.normal.y - 0.01f,
               "gravity did not move both position and authored normal on the passive writer and follower");
    }
    expect(worker.triangles[1].material == 7 && worker.triangles[1].vertices[0].uv2.u == 0.25f &&
           worker.models[0].world_from_model == initial.models[0].world_from_model,
           "passive indexed packet rewrote retained draw settings");
    rest.apply(worker);
    compare(initial);
}

void authoredMorphNormals(const std::filesystem::path& root) {
    auto body = Json::parse(source);
    body.erase("graph");
    body["format"] = "domiro.pose/2";
    auto& mesh = body["mesh"];
    auto& vertex = mesh["vertices"][0];
    vertex["normal"] = {0,0,1};
    vertex["morphs"] = {{"lift",{0,1,0}},{"cancel",{0,0,0}}};
    vertex["morphNormals"] = {{"lift",{0,1,-1}},{"cancel",{0,0,-1}}};
    auto seam = vertex;
    seam["normal"] = {1,0,0};
    seam["uv"] = {0.5,0.5};
    seam["morphs"].erase("cancel");
    seam["morphNormals"].erase("cancel");
    mesh["vertices"].push_back(seam);
    mesh["triangles"].push_back({{"faceId","seam"},{"indices",{3,1,2}}});
    body["clips"]["swing"] = Json::parse(R"({
      "format":"domiro.clip/1","rig":"arm","duration":1,"tracks":[{
        "joint":"hand","rotation":[{"time":0,"value":[0,0,0,1]},
                                  {"time":1,"value":[0,0,0.7071067811865476,0.7071067811865476]}]}],
      "morphWeights":{"lift":[{"time":0,"value":0},{"time":1,"value":1}]}})");
    const auto asset = animation::preparePoseAsset(body.dump());
    animation::PoseInstance pose(asset);
    pose.setMorphOverride("cancel",1);
    pose.refresh();
    expect(pose.normals()[0].z == 1, "cancelled direction lost the valid base normal");
    pose.setMorphOverride("cancel",std::nullopt);
    pose.sample("swing",1);
    const auto z = std::sqrt(1.f/3.f);
    animation::SkeletonInstance displayed(asset->skeleton());
    std::vector<animation::Mat4> palette;
    std::vector<animation::Vec3> normals;
    pose.evaluatePoseNormals(displayed,palette,normals);
    near(attachment_detail::renderPoint(normals[0]), {0,1,0}, "displayed external pose lost the committed morph");
    near(attachment_detail::renderPoint(normals[3]), {z,z,-z}, "external pose lost the authored normal seam");
    pose.sampleBlend("swing",1,"idle",0,.5);
    expect(pose.sampledMorphWeights().at(0) == .5, "clip blend lost the single shared morph weight");
    near(attachment_detail::renderPoint(pose.normals()[0]), {-.5f,.5f,.70710678f}, "clip blend normalized or skinned at the wrong stage");

    const auto reject = [&](auto mutate, std::string_view message) {
        auto bad = body;
        mutate(bad,bad["mesh"]["vertices"][0]);
        try {
            animation::preparePoseAsset(bad.dump());
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()).find(message) != std::string_view::npos) return;
            throw;
        }
        throw std::runtime_error("expected invalid compiled morph-normal fixture");
    };
    reject([](auto& doc,auto&) { doc["format"]="domiro.pose/1"; }, "requires domiro.pose/2");
    reject([](auto&,auto& v) { v.erase("normal"); }, "nonzero base normal");
    reject([](auto&,auto& v) { v["morphNormals"]["missing"]={0,0,1}; }, "target not present");
    reject([](auto&,auto& v) { v["morphNormals"]["lift"]={0,1}; }, "wrong number of components");
    reject([](auto&,auto& v) { v["morphNormals"]["lift"]={0,1e20,0}; }, "safe numeric range");

    const auto file = "pose-" + std::string(64,'7') + ".json";
    std::ofstream(root/file) << body;
    auto arm = occurrence(file,"arm.mesh.json",0,0);
    arm["triangleCount"] = 2;
    auto independent = arm;
    independent["instance"] = "idle-arm";
    independent["triangleOffset"] = 2;
    PlaybackScene scene(root,Json{{"deformation",{arm,independent}}});
    RenderScene rich;
    rich.triangles.resize(scene.triangles().size());
    rich.models.push_back({arm.at("transform").get<std::array<double,12>>(),0});
    rich.model_vertices.resize(2);
    for (std::size_t i=0; i<2; ++i) {
        rich.triangles[i].model = 0;
        rich.triangles[i].model_vertices = i;
    }
    scene.bindShaderModels(rich);
    const auto witness = [&](Vec3 normal, Vec3 position) {
        scene.syncDeformedPositions(rich);
        near(rich.triangles[0].vertices[0].normal, normal, "world stream lost the sampled morph normal");
        near(rich.triangles[0].vertices[0].position, position, "normal and position did not share the morph weight");
        near(rich.model_vertices[0][0].normal, normal, "authored shader model-local stream lost the sampled normal");
        near(rich.triangles[2].vertices[0].normal, {0,0,1}, "morph leaked to another occurrence of the same asset");
    };
    const auto time = Clock::now();
    witness({0,0,1},{2,0,0});
    scene.play("arm","swing",false,time);
    scene.update(time+std::chrono::seconds(1));
    witness({-1,0,0},{1,0,0});
    near(rich.triangles[1].vertices[0].normal, {-z,z,-z}, "world stream collapsed a hard-normal seam");
    const auto morph = binding(scene, R"({"op":"animation.morph","morph":"lift","weightFrom":"weight"})");
    const auto clear = binding(scene, R"({"op":"animation.morph","morph":"lift","clear":true})");
    apply(scene,morph,{{"weight",0}});
    witness({0,0,1},{2,0,0});
    apply(scene,clear);
    witness({-1,0,0},{1,0,0});
    scene.play("arm","swing",false,time+std::chrono::seconds(2));
    scene.update(time+std::chrono::seconds(2));
    witness({0,0,1},{2,0,0});
    scene.update(time+std::chrono::seconds(3));
    witness({-1,0,0},{1,0,0});
}

void modelPropertyTracks(const std::filesystem::path& root) {
    std::ofstream(root / "scene.tri") << "DOMIRO_TRIANGLES 1\n10 20 5 7 20 5 10 18 5\n0 0 0 1 0 0 0 1 0\n";
    auto manifest = Json::parse(R"({
        "hierarchy":[{"id":"child","parent":"parent","triangleOffset":0,"triangleCount":1},
                     {"id":"parent","parent":null,"triangleOffset":1,"triangleCount":1}]
    })");
    // P=Rz(90°)*diag(2,3,1), rest orientation R0=Rz(90°), B=P*R0.
    const Json binding = {{"id","child"},{"triangleOffset",0},{"triangleCount",1},{"pivot",{10,20,5}},
                          {"basis",{-3,0,0,0,-2,0,0,0,1}},{"parentBasis",{0,-3,0,2,0,0,0,0,1}}};
    const auto track = [&](const char* kind, Json first, Json last) {
        auto target = binding;
        target["kind"] = kind;
        return Json{{"target",std::move(target)},{"keys",{{{"time",0},{"value",std::move(first)}},
                                                        {{"time",2},{"value",std::move(last)}}}}};
    };
    const auto position = track("model.position",{0,0,0},{1,-2,3});
    const auto q = std::sqrt(0.5);
    const auto rotation = track("model.rotation",{0,0,0,1},{0,0,q,q});
    const auto scale = track("model.scale",{1,1,1},{2,3,4});
    const Json opacity = {{"target",{{"kind","material.opacity"},{"id","glass.json"},{"slot",1}}},
                          {"keys",{{{"time",0},{"value",1}},{{"time",2},{"value",0.4}}}}};
    manifest["propertyClips"] = {{{"id","motion"},{"duration",2},{"tracks",{position,rotation,opacity}}},
                                 {{"id","scale"},{"duration",2},{"tracks",{scale}}},
                                 {{"id","redirect"},{"duration",2},{"tracks",{track("model.position",{2,3,4},{2,3,4})}}}};
    PlaybackScene scene(root,manifest);
    SceneAsset rich;
    rich.scene.triangles.resize(2);
    rich.scene.materials.resize(2);
    rich.scene.materials[1].blend = true;
    rich.scene.triangles[0].material = 1;
    for (auto& v : rich.scene.triangles[0].vertices) {
        v.normal = {float(q),0,float(q)};
        v.uv = {.5f,.25f};
    }
    rich.scene.triangles[0].vertices[2].normal = {}; // No authored normal: preserve fallback.
    rich.scene.models.push_back({{-3,0,0,10, 0,-2,0,20, 0,0,1,5},0});
    rich.scene.model_vertices.resize(1);
    rich.scene.triangles[0].model = rich.scene.triangles[0].model_vertices = 0;
    rich.scene.model_vertices[0][1].position = {1,0,0};
    scene.bindShaderModels(rich.scene);
    const auto shaderWorld = [&] {
        scene.syncDeformedPositions(rich.scene);
        const auto local = rich.scene.model_vertices[0][1].position;
        return attachment_detail::renderPoint(attachment_detail::affine(rich.scene.models[0].world_from_model)
            .transformPoint({local.x,local.y,local.z}));
    };
    const SceneHierarchy hierarchy(manifest,scene.triangles().size());
    PropertyPlayback playback;
    playback.load(manifest,scene,&rich,hierarchy,{},{});
    const auto start = Clock::time_point{};
    const auto at = [&](int ms) {
        return playback.advance(start+std::chrono::milliseconds(ms),scene,&rich,[](auto&&...) {
            throw std::runtime_error("model-only clip attempted to place a panel");
        });
    };
    playback.play("motion",false,start);
    playback.play("scale",false,start);
    at(2000);
    const auto& t = scene.triangles()[0];
    near(t[0],{16,22,8},"position must use parent local coordinates and preserve the model pivot");
    near(t[1],{16,18,8},"track scale then rotation did not compose around model origin");
    near(t[2],{25,22,8},"nonuniform inherited scale was lost during composition");
    near(shaderWorld(), t[1], "property composition did not also update the shader MODEL_MATRIX");
    const auto& presented = rich.scene.triangles[0];
    near(presented.vertices[1].position,t[1],"rich render triangle differs from pick geometry");
    near(presented.vertices[1].normal,{0,0.9486833f,0.3162278f},"normal needs inverse transpose of composed transform");
    near(presented.vertices[2].normal,{},"missing normal sentinel was populated");
    near(scene.triangles()[1][1],{1,0,0},"model property edited a neighboring triangle range");
    expect(presented.material==1 && presented.vertices[1].uv.u==.5f,"transform touched material or UV slots");
    expect(!playback.active() && !at(2500) && std::abs(rich.scene.materials[1].base_color[3]-.4f)<1e-6f,
           "one-shot endpoints did not hold alongside material opacity");

    playback.play("motion",false,start+std::chrono::milliseconds(3000));
    at(3000);
    near(t[1],{4,20,5},"replay accumulated the previous world pose or reset an independent scale channel");
    expect(rich.scene.materials[1].base_color[3]==1,"replay did not restore material's first key");
    playback.play("scale",true,start+std::chrono::milliseconds(3000));
    at(3000);
    near(t[1],{7,20,5},"replay did not reconstruct the immutable bind pose");
    near(shaderWorld(), {7,20,5}, "shader MODEL_MATRIX accumulated instead of replaying from bind");
    at(4000);
    expect(std::abs(rich.scene.materials[1].base_color[3]-.7f)<1e-6f,"opacity did not interpolate with model transforms");
    playback.play("redirect",false,start+std::chrono::milliseconds(4000));
    at(4000);
    near(t[0],{1,24,9},"replacement position did not take ownership of the channel");
    at(5000);
    near(t[0],{1,24,9},"looped scale changed model position or canceled the replacement clip");
    expect(std::abs(rich.scene.materials[1].base_color[3]-.7f)<1e-6f,"interrupted clip continued writing opacity");

    auto invalid = manifest;
    invalid["propertyClips"][1]["tracks"][0]["keys"][1]["value"] = {2,0,4};
    rejects([&] { animation::parsePropertyClips(invalid["propertyClips"].dump()); },"strictly positive");
    invalid = manifest;
    invalid["propertyClips"][1]["tracks"][0]["target"]["basis"] = {1,0,0,0,0,0,0,0,1};
    rejects([&] { animation::parsePropertyClips(invalid["propertyClips"].dump()); },"nonsingular");
    invalid = manifest;
    invalid["propertyClips"][1]["tracks"][0]["target"]["pivot"] = {9,20,5};
    rejects([&] { PropertyPlayback bad; bad.load(invalid,scene,&rich,hierarchy,{},{}); },"inconsistent");
    std::cout << "property model: parent-local displacement, local scale/rotation, inverse-transpose normals, replay and opacity hold\n";
}

void shaderUniformTracks(const std::filesystem::path& root) {
    std::ofstream(root / "scene.tri") << "DOMIRO_TRIANGLES 1\n0 0 0 1 0 0 0 1 0\n1 0 0 2 0 0 1 1 0\n2 0 0 3 0 0 2 1 0\n";
    const auto m = Json::parse(R"({
      "hierarchy":[{"id":"left","parent":null,"triangleOffset":0,"triangleCount":1},
                   {"id":"center","parent":null,"triangleOffset":1,"triangleCount":1},
                   {"id":"right","parent":null,"triangleOffset":2,"triangleCount":1}],
      "materialUniformOverrides":[{"instance":"center","slot":1,"uniforms":{"level":0.25}}],
      "propertyClips":[{"id":"color","duration":2,"tracks":[
        {"target":{"kind":"material.uniform","id":"mat","slot":1,"name":"tint","components":3},
         "keys":[{"time":0,"value":[1,0,0]},{"time":2,"value":[0,1,0]}]},
        {"target":{"kind":"material.uniform","id":"mat","slot":1,"name":"level","components":1,"instance":"left"},
         "keys":[{"time":0,"value":1},{"time":2,"value":0}]}
      ]}]
    })");
    const auto createRich = [] {
        SceneAsset asset;
        asset.scene.triangles.resize(3);
        for(auto& t:asset.scene.triangles)t.material=1;
        asset.scene.materials.resize(2);
        asset.scene.materials[1].shader.emplace();
        asset.scene.materials[1].shader->uniforms = {
            {"tint",3,ShaderUniformScope::Material,{1,0,0,0}},
            {"level",1,ShaderUniformScope::Instance,{1,0,0,0}}};
        return asset;
    };
    auto rich=createRich();
    PlaybackScene scene(root,m);
    SceneHierarchy hierarchy(m,scene.triangles().size());
    PropertyPlayback playback;
    playback.load(m,scene,&rich,hierarchy,{},{});
    const auto uniform = [&](std::size_t triangle,std::size_t index) {
        return rich.scene.materials.at(rich.scene.triangles.at(triangle).material).shader->uniforms.at(index).value;
    };
    expect(uniform(0,1).real(0)==1 && uniform(1,1).real(0)==.25f && uniform(2,1).real(0)==1,"wrong per-instance rest values");
    const auto start=Clock::time_point{};
    const auto tick=[&](int s) {
        return playback.advance(start+std::chrono::seconds(s),scene,&rich,[](const auto&...){});
    };
    playback.play("color",false,start);
    expect(tick(1),"uniform tracks did not dirty the render scene");
    for(std::size_t i=0;i<3;++i)
        expect(uniform(i,0)==ShaderParameterValue{.5f,.5f,0,0},"shared tint failed to reach an instance override");
    expect(uniform(0,1).real(0)==.5f && uniform(1,1).real(0)==.25f && uniform(2,1).real(0)==1,"instance animation leaked to a sibling");
    expect(tick(2) && !tick(3) && !playback.active() && uniform(0,1).real(0)==0,"uniform endpoint did not hold");
    auto tagged=m;
    tagged["propertyClips"][0]["tracks"][0]["target"]["instance"]="right";
    auto fixture=createRich();
    rejects([&]{PropertyPlayback bad;bad.load(tagged,scene,&fixture,hierarchy,{},{});},"scope differs");
}

void shaderHostTracks(const std::filesystem::path& root) {
    std::ofstream(root/"scene.tri")<<"DOMIRO_TRIANGLES 1\n0 0 0 1 0 0 0 1 0\n";
    const auto m=Json::parse(R"({
      "propertyClips":[{"id":"shift","duration":2,"tracks":[
        {"target":{"kind":"shader.uniform","host":"sky","id":"environment","name":"level","components":1},"keys":[{"time":0,"value":0.25},{"time":2,"value":0.75}]},
        {"target":{"kind":"shader.uniform","host":"fogVolume","id":"mist","name":"level","components":1},"keys":[{"time":0,"value":0.25},{"time":2,"value":0.75}]},
        {"target":{"kind":"shader.uniform","host":"particleEmitter","id":"mist","name":"level","components":1},"keys":[{"time":0,"value":0.25},{"time":2,"value":0.75}]},
        {"target":{"kind":"shader.uniform","host":"textureBlit","id":"mist","name":"level","components":1},"keys":[{"time":0,"value":0.25},{"time":2,"value":0.75}]},
        {"target":{"kind":"shader.uniform","host":"canvasItem","id":"mist","name":"level","components":1},"keys":[{"time":0,"value":0.25},{"time":2,"value":0.75}]},
        {"target":{"kind":"shader.uniform","host":"panel","id":"mist","node":"front","name":"level","components":1},"keys":[{"time":0,"value":0.25},{"time":2,"value":0.75}]},
        {"target":{"kind":"shader.uniform","host":"panel","id":"mist","node":"back","name":"level","components":1},"keys":[{"time":0,"value":0.25},{"time":2,"value":0.75}]},
        {"target":{"kind":"shader.uniform","host":"shaderGlobal","id":"project","name":"tint","components":3},"keys":[{"time":0,"value":[1,0,0]},{"time":2,"value":[0,1,0]}]},
        {"target":{"kind":"shader.uniform","host":"canvasItem","id":"mist","name":"basis","components":2,"columns":2},"keys":[{"time":0,"value":[1,0,0.75,1]},{"time":2,"value":[1,-0.5,0.75,1]}]}
      ]}]
    })");
    SceneAsset sceneA;
    auto& scene=sceneA.scene;
    const std::vector<ShaderUniform> local{{"level",1,ShaderUniformScope::Material,{.25f,0,0,0}},
                                           {"tint",3,ShaderUniformScope::Global,{}},
                                           {"basis",2,ShaderUniformScope::Material,{},ShaderScalar::Float,2}};
    scene.shader_globals={{"tint",3,ShaderUniformScope::Global,{1,0,0,0}}};
    const auto code=std::make_shared<ShaderBytecode>();
    const ShaderProgram program{local,code};
    scene.sky=SkyProgram{program};
    scene.fog.emplace();
    for(const auto name:{"mist","peer"}) {
        auto& fog=scene.fog->volumes.emplace_back();
        fog.id=name;fog.shader=program;
        auto& emitter=scene.particles.emplace_back();
        emitter.id=name;emitter.program=program;
        auto& blit=scene.texture_blits.emplace_back();
        blit.id=name;blit.shader=program;
    }
    SceneAsset sceneB=sceneA;
    ShaderValues quad{},front{},back{},peerCanvas{};
    for(auto* values:{&quad,&front,&back,&peerCanvas})(*values)[0].set_real(0,.25f);
    for(auto* values:{&quad,&front,&back,&peerCanvas}){
        (*values)[2]=ShaderSlot{1,0,0,0};
        (*values)[3]=ShaderSlot{.75f,1,0,0};
    }
    unsigned invalidations=0;
    using ShaderHost=animation::PropertyShaderHost;
    PropertyPlayback playback;
    playback.registerShaderHost(ShaderHost::CanvasItem,"mist",local,quad,[&]{++invalidations;});
    playback.registerShaderHost(ShaderHost::CanvasItem,"peer",local,peerCanvas,[&]{++invalidations;});
    playback.registerShaderPanelNode("mist","front",local,front,[&]{++invalidations;});
    playback.registerShaderPanelNode("mist","back",local,back,[&]{++invalidations;});
    PlaybackScene geometry(root,m);
    SceneHierarchy hierarchy(m,geometry.triangles().size());
    playback.load(m,geometry,&sceneA,hierarchy,{},{});
    const auto start=Clock::time_point{};
    const auto tick=[&](int t) {
        return playback.advance(start+std::chrono::seconds(t),geometry,&sceneA,[](const auto&...){});
    };
    const auto global=animation::parsePropertyTarget(m["propertyClips"][0]["tracks"][7]["target"].dump());
    const std::map<std::string,std::shared_ptr<const panel::Definition>> definitions;
    const std::map<std::string,panel::AnchorRect> panels;
    const auto bound=playback.bindProperty(global,m,geometry,&sceneA,hierarchy,definitions,panels);
    playback.play("shift",false,start);
    expect(!tick(0)&&invalidations==0&&!playback.canWrite(bound),"first key must match initial values and claim its destination");
    expect(tick(1)&&invalidations==4,"midpoint must dirty only the selected canvas bindings");
    expect(scene.sky->uniforms[0].value.real(0)==.5f&&scene.fog->volumes[0].shader.uniforms[0].value.real(0)==.5f&&
           scene.particles[0].program.uniforms[0].value.real(0)==.5f&&scene.texture_blits[0].shader.uniforms[0].value.real(0)==.5f&&
           quad[0].real(0)==.5f&&front[0].real(0)==.5f&&back[0].real(0)==.5f,"host selectors did not independently resolve equal names");
    expect(scene.fog->volumes[1].shader.uniforms[0].value.real(0)==.25f&&scene.particles[1].program.uniforms[0].value.real(0)==.25f&&
           scene.texture_blits[1].shader.uniforms[0].value.real(0)==.25f&&peerCanvas[0].real(0)==.25f,"shared programs leaked local values to sibling hosts");
    expect(quad[2]==ShaderSlot{1,-.25f,0,0}&&quad[3]==ShaderSlot{.75f,1,0,0}&&peerCanvas[2]==ShaderSlot{1,0,0,0},
           "canvas matrix track transposed, overwrote adjacent data or changed its sibling");
    const auto sky=pack_shader_values(*scene.sky,&scene.shader_globals), fog=pack_shader_values(scene.fog->volumes[1].shader,&scene.shader_globals);
    expect(sky[1]==ShaderSlot{.5f,.5f,0,0}&&sky[1]==fog[1]&&scene.sky->uniforms[1].value==ShaderParameterValue{},
           "different host programs must read the same authoritative global without changing their declarations");
    expect(pack_shader_values(*sceneB.scene.sky,&sceneB.scene.shader_globals)[1]==ShaderSlot{1,0,0,0},
           "separately instantiated scene lost its global default");
    const ShaderHostFrame midpoint(scene);
    expect(tick(2)&&!tick(3)&&playback.canWrite(bound),"host endpoint must hold and release its writer");
    expect(std::get<animation::PropertyUniformValue>(*playback.readProperty(bound,&sceneA)).data[1]==1,
           "named read did not expose the final global value");
    RenderScene worker=scene;
    midpoint.apply(worker);
    expect(pack_shader_values(*worker.sky,&worker.shader_globals)[1]==sky[1],"queued frame used values from a later scene tick");
    playback.play("shift",false,start+std::chrono::seconds(4));
    expect(tick(4)&&scene.shader_globals[0].value.real(0)==1&&quad[0].real(0)==.25f,"replay missed the authored first values");
    const auto rejectTarget=[&](const char* source,const char* why) {
        rejects([&]{playback.bindProperty(animation::parsePropertyTarget(source),m,geometry,&sceneA,hierarchy,definitions,panels);},why);
    };
    rejectTarget(R"({"kind":"shader.uniform","host":"sky","id":"environment","name":"tint","components":3})","scope differs");
    rejectTarget(R"({"kind":"shader.uniform","host":"sky","id":"environment","name":"level","components":2})","type differs");
    rejectTarget(R"({"kind":"shader.uniform","host":"sky","id":"environment","name":"level","components":1,"scalar":"int"})","type differs");
    rejectTarget(R"({"kind":"shader.uniform","host":"fogVolume","id":"mist","name":"missing","components":1})","not declared");
    rejectTarget(R"({"kind":"shader.uniform","host":"fogVolume","id":"absent","name":"level","components":1})","unknown shader property host");
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2 && !(argc==3 && std::string_view(argv[2])=="--shader-host-tracks"))
            throw std::runtime_error("expected dedicated fixture directory [--shader-host-tracks]");
        auto root = std::filesystem::absolute(argv[1]);
        std::filesystem::create_directories(root);
        root = std::filesystem::canonical(root);
        if(argc==3){
            shaderHostTracks(root);
            return 0;
        }
        const auto a = "pose-" + std::string(64, 'a') + ".json";
        const auto b = "pose-" + std::string(64, 'b') + ".json";
        auto shorter = Json::parse(source);
        shorter["mesh"]["path"] = shorter["skin"]["mesh"] = "other.mesh.json";
        shorter["rig"]["joints"][2]["rest"]["translation"][0] = 0.5;
        shorter["skin"]["inverseBind"]["hand"][3] = -1.5;
        for (auto& vertex : shorter["mesh"]["vertices"]) vertex["position"][0] = vertex["position"][0].get<double>() - 0.5;
        std::ofstream(root / a) << source;
        std::ofstream(root / b) << shorter;
        const auto c = "pose-" + std::string(64, 'c') + ".json";
        auto offsetBind = Json::parse(source);
        offsetBind["skin"]["modelFromRig"][3] = 1;
        offsetBind["skin"]["modelFromRig"][7] = -1;
        for (auto& inverse : offsetBind["skin"]["inverseBind"]) {
            inverse[3] = inverse[3].get<double>() - 1;
            inverse[7] = 1;
        }
        for (auto& vertex : offsetBind["mesh"]["vertices"]) {
            auto& p = vertex["position"];
            p[0] = p[0].get<double>() + 1;
            p[1] = p[1].get<double>() - 1;
        }
        std::ofstream(root / c) << offsetBind;
        std::ofstream(root / "scene.tri") << "DOMIRO_TRIANGLES 1\n2 0 0 2.5 0 0 2 0.5 0\n4.5 0 0 5 0 0 4.5 0.5 0\n"
            "10 2 -3 11 2 -3 10 3 -2\n-8 -8 0 -7 -8 0 -8 -7 0\n";
        multiMesh(root,a,b);
        unchangedGraphReuse(root);
        rigidSocket(root,offsetBind);
        grabbed(root,c);
        clipTransport(root);
        occurrenceLifecycle(root,c);
        sharedSkins(root,offsetBind);
        authoredSkinNormals(root);
        passiveIndexedSkin(root);
        authoredMorphNormals(root);
        modelPropertyTracks(root);
        shaderUniformTracks(root);
        std::cout << "runtime pose controls: atomic second-mesh IK rejection, typed projection, live held morph and graph return\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
