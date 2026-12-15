#include "behavior_loader.hpp"
#include "behavior_digest.hpp"
#include "json.hpp"
#include "../behavior-session/scene_behavior.hpp"
#include "../behavior-session/event_delivery.hpp"
#include "../behavior-session/fixture_component.hpp"
#include <fstream>
#include <iostream>

using namespace domiro::behavior;
using nlohmann::json;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << " (" << error.phase << ": " << error.message << ")\n"; return 1; } } while (false)

int main(int argc, char** argv) {
    DomiroJsError error{};
    OptionalRuntime empty;
    const DomiroBehaviorModel model{"pet", {0, 0, 0}};
    DomiroBehaviorRelease release{"controlled-movement-release", &model, 1, nullptr, 0};
    CHECK(empty.start(release, &error) && !empty.get() && !empty.api());
    if (argc != 3) return 0; // executed in a scratch directory without a component
    const auto component = domiro::fixture::component(std::filesystem::canonical(argv[0]).parent_path());
#ifdef DOMIRO_TEST_CEF
    domiro::fixture::WebScope web(component);
#endif
    OptionalRuntime loaded;

    std::ifstream request(argv[1]);
    const auto fixture = json::parse(request);
    const auto source = fixture.at("behaviors").at(0).at("source").get<std::string>();
    DomiroBehaviorBinding binding{"pet", "move.js", source.c_str(), nullptr, 0, nullptr};
    release.bindings = &binding;
    release.binding_count = 1;
    if (std::string_view(argv[2]) == "--legacy-mixed") {
        CHECK(loaded.start(release, &error, &component) && loaded.supportsReadonlyPositions() && !loaded.supportsMixedStep());
        loaded.reset();
        auto fault = fixture;
        fault["behaviors"][0]["source"] = "() => { throw Error('factory executed'); }";
        bool rejected = false;
        try { domiro::SceneBehavior ignored(fault.dump(), {}, true, nullptr, nullptr, nullptr, {}, &component); }
        catch (const std::runtime_error& e) {
            rejected = std::string_view(e.what()).find("component does not support mixed step") != std::string_view::npos;
        }
        CHECK(rejected);
        std::cout << "pre-mixed component refused before executing the project factory\n";
        return 0;
    }
    if (std::string_view(argv[2]) == "--legacy-policy") {
        CHECK(loaded.start(release, &error, &component) && loaded.supportsLifecycle() && !loaded.supportsReadonlyPositions());
        loaded.reset();
        const DomiroJsCapabilities grants{};
        const uint8_t readonly = 1;
        CHECK(!loaded.start(release, &grants, &readonly, 1, &error, false, nullptr, false, false, nullptr, nullptr, &component) &&
              !loaded.get() && !loaded.api());
        CHECK(std::string_view(error.message).find("read-only positions") != std::string_view::npos);
        std::cout << "actual pre-policy component runs legacy requests but refuses read-only startup\n";
        return 0;
    }
    CHECK(loaded.start(release, &error, &component)); // source-only remains available
    auto api = loaded.api();
    DomiroJsPosition p{};
    CHECK(api->step(loaded.get(), 0.25, &error) && api->position(loaded.get(), "pet", &p) && p.x == 1);
    loaded.reset();

    std::ifstream paired(argv[2]);
    const auto doc = json::parse(paired);
    CHECK(doc.at("format") == "domiro.behavior.bytecode/1" && doc.at("releaseId") == release.release_id);
    const auto& pair = doc.at("bindings").at(0);
    const auto fingerprint = doc.at("buildFingerprint").get<std::string>();
    const auto source_sha = pair.at("sourceSha256").get<std::string>();
    const auto blob_sha = pair.at("bytecodeSha256").get<std::string>();
    const auto hex = pair.at("bytecodeHex").get<std::string>();
    CHECK(hex.size() > 0 && hex.size() % 2 == 0);
    std::vector<std::uint8_t> bytes;
    for (size_t i = 0; i < hex.size(); i += 2) bytes.push_back(std::stoul(hex.substr(i, 2), nullptr, 16));
    CHECK(sha256("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    // The harness invokes the installed compiler and owns the scratch artifact;
    // no project-file promises, forged metadata or malformed bytes are decoded.
    DomiroBehaviorTrustedBytecode artifact{"different-build", source_sha.c_str(), blob_sha.c_str(), bytes.data(), bytes.size()};
    binding.trusted_bytecode = &artifact;
    CHECK(!loaded.start(release, &error, &component) && std::string_view(error.message).find("fingerprint") != std::string_view::npos);
    artifact.build_fingerprint = fingerprint.c_str();
    binding.source = "() => undefined";
    CHECK(!loaded.start(release, &error, &component) && std::string_view(error.message).find("source digest") != std::string_view::npos);
    binding.source = source.c_str();
    artifact.bytecode_sha256 = source_sha.c_str();
    CHECK(!loaded.start(release, &error, &component) && std::string_view(error.message).find("payload digest") != std::string_view::npos);
    artifact.bytecode_sha256 = blob_sha.c_str();
    CHECK(loaded.start(release, &error, &component));
    api = loaded.api();
    CHECK(fingerprint == api->build_fingerprint);
    CHECK(api->capture_position(loaded.get(), "pet", {40, 2, 3}));
    CHECK(!api->step(loaded.get(), 0.25, &error));
    CHECK(std::string_view(error.message) == "position controlled by native capture");
    CHECK(api->position(loaded.get(), "pet", &p) && p.x == 40 && p.y == 2 && p.z == 3);
    CHECK(api->step(loaded.get(), 0.25, &error));
    CHECK(api->position(loaded.get(), "pet", &p) && p.x == 41 && p.y == 2 && p.z == 3);
    std::cout << "in-process bytecode dispatch; native capture 40, competing script rejected, next step 41\n";

    auto event_fixture = fixture;
    auto& row = event_fixture["behaviors"][0];
    row["capabilities"] = {{"events", {"form.submit", "scheduled", "rejected"}}, {"actions", {"panel.apply", "object.move"}}};
    row["source"] = R"JS(self => {
        let count = 0;
        return {
            onEvent(scene, {type, data}) {
                ++count;
                if (type === 'form.submit')
                    scene.callAction('panel.apply', {text: data.text, accepted: data.accepted, count});
                if (type === 'scheduled')
                    scene.callAction('object.move', {count, amount: data.amount});
                if (type === 'rejected') {
                    scene.writePositions([[self, 77, 0, 0]]);
                    scene.callAction('panel.apply', {text: 'must not escape'});
                    scene.callAction('not.granted', {});
                }
            },
            fixedUpdate(scene, dt) {
                const [[x, y, z]] = scene.readPositions([self]);
                scene.writePositions([[self, x + dt, y, z]]);
            }
        };
    })JS";
    const auto verified = event_fixture.dump();
    domiro::SceneBehavior first(verified, {}, false, nullptr, nullptr, nullptr, {}, &component),
                          separate(verified, {}, false, nullptr, nullptr, nullptr, {}, &component);
    CHECK(!first.enqueue("wrong", "form.submit", json::object()));
    CHECK(!first.enqueue("pet", "ungranted", json::object()));
    CHECK(!first.enqueue("pet", "form.submit", {{"text", {"not", "flat"}}}));
    CHECK(first.enqueue("pet", "form.submit", {{"text", "caption"}, {"accepted", true}}));
    CHECK(first.enqueue("pet", "scheduled", {{"amount", 3}}));
    CHECK(first.takeEffects().empty());
    CHECK(first.advance(0.5) && first.ticks() == 2);
    CHECK(first.positions()[0].position.x == 0.5);
    auto effects = first.takeEffects();
    CHECK(effects.size() == 2);
    CHECK(effects[0].model == "pet" && effects[0].action == "panel.apply");
    CHECK(effects[0].args == json({{"text", "caption"}, {"accepted", true}, {"count", 1}}));
    CHECK(effects[1].action == "object.move" && effects[1].args == json({{"count", 2}, {"amount", 3}}));
    CHECK(first.enqueue("pet", "rejected", json::object()));
    bool denied = false;
    try { first.advance(0.25); }
    catch (const std::runtime_error& e) {
        denied = std::string_view(e.what()).find("undeclared behavior action") != std::string_view::npos;
    }
    CHECK(denied && first.takeEffects().empty() && first.positions()[0].position.x == 0.5);
    CHECK(first.advance(0.25) && first.positions()[0].position.x == 0.75);
    CHECK(separate.enqueue("pet", "scheduled", {{"amount", 4}}));
    CHECK(separate.advance(0.25));
    effects = separate.takeEffects();
    CHECK(effects.size() == 1 && effects[0].args == json({{"count", 1}, {"amount", 4}}));
    std::cout << "scene events: form.submit -> panel.apply; scheduled -> object.move; undeclared action rolled back; second Run isolated\n";

    // Dispatch full synthetic surface payloads into real JS, without a window or OS hook.
    auto input_fixture = fixture;
    auto& input = input_fixture["behaviors"][0];
    input["capabilities"] = {{"events",json::array()},{"actions",{"record"}},
        {"frameworkEvents",json::array({{{"type","input.key"},{"surface","main"},{"key","ArrowLeft"}},
                                        {{"type","input.key"},{"surface","any"},{"key","Any"}},
                                        {{"type","input.pointer"},{"surface","main"}},
                                        {{"type","input.pointer"},{"surface","main"},{"component","body"}},
                                        {{"type","web.message"},{"page","panel.main"}}})}};
    input["source"] = R"JS((self, refs, scene) => {
        const key = scene.event.on('input.key', (scene, {data}) => {
            if (data.phase !== 'down' || data.shift !== true || data.code !== 37)
                throw Error('bad key payload');
            scene.callAction('record',{signal:`${data.surface}:${data.key}`});
        });
        const pointer = scene.event.on('input.pointer', (scene, {data}) => {
            if (data.phase !== 'move' || data.width !== 320 || data.height !== 240 ||
                data.x !== 12 || data.y !== 14 || data.buttons !== 0)
                throw Error('bad pointer payload');
            scene.callAction('record',{signal:`${data.surface}:${data.component ?? "raw"}`});
        });
        const web = scene.event.on('web.message', (scene, {data}) => {
            if (data.page !== 'panel.main' || data.active !== true || data.progress !== 0.5 || data.note !== null)
                throw Error('bad web payload');
            scene.callAction('record',{signal:`${data.page}:${data.text}`});
        });
        if (!key || !pointer || !web) throw Error('missing scoped listeners');
    })JS";
    domiro::SceneBehavior input_scene(input_fixture.dump(), {}, false, nullptr, nullptr, nullptr, {}, &component),
                          input_other(input_fixture.dump(), {}, false, nullptr, nullptr, nullptr, {}, &component);
    const auto input_occurrence = input_scene.occurrence("pet");
    const auto send_key = [&](const char* surface,const char* key) {
        return input_scene.enqueue(input_occurrence,"input.key",{{"surface",surface},{"key",key},
            {"phase","down"},{"code",37},{"shift",true},{"ctrl",false},{"alt",false},{"meta",false}});
    };
    const json pointer_data{{"surface","main"},{"phase","move"},{"x",12},{"y",14},{"width",320},{"height",240},
        {"button","none"},{"buttons",0},{"wheelX",0},{"wheelY",0},{"shift",false},{"ctrl",false},{"alt",false},{"meta",false}};
    auto body_pointer=pointer_data;
    body_pointer["component"]="body";
    auto other_pointer=pointer_data;
    other_pointer["component"]="other";
    CHECK(!input_scene.enqueue(input_occurrence,"input.pointer",other_pointer));
    other_pointer["component"]="";
    CHECK(!input_scene.enqueue(input_occurrence,"input.pointer",other_pointer)); // not a raw packet
    CHECK(!input_other.enqueue(input_occurrence,"input.pointer",pointer_data));
    CHECK(!send_key("foreign","ArrowLeft") && !send_key("main","ArrowRight"));
    CHECK(!send_key("any","Any") && !send_key("any","invalid"));
    CHECK(!input_scene.enqueue(input_occurrence,"input.spoof",pointer_data));
    CHECK(send_key("main","ArrowLeft") && send_key("any","ArrowLeft"));
    CHECK(input_scene.enqueue(input_occurrence,"input.pointer",pointer_data));
    CHECK(input_scene.enqueue(input_occurrence,"input.pointer",body_pointer));
    const json page_data{{"page","panel.main"},{"active",true},{"progress",0.5},{"note",nullptr},{"text","open"}};
    CHECK(!input_scene.enqueue(input_occurrence,"web.message",{{"page","panel.other"}}));
    CHECK(!input_scene.enqueue(input_occurrence,"web.message",{{"page","Panel.main"}}));
    CHECK(!input_scene.enqueue(input_occurrence,"web.message",{{"page",17}}));
    CHECK(!input_scene.enqueue(input_occurrence,"web.message",json::object()));
    CHECK(!first.enqueue("pet","web.message",page_data)); // No page grant.
    CHECK(input_scene.enqueue(input_occurrence,"web.message",page_data));
    input_scene.fixedStep();
    const auto signal = input_scene.takeEffects();
    CHECK(signal.size()==5 && signal[0].args.at("signal")=="main:ArrowLeft" &&
          signal[1].args.at("signal")=="any:ArrowLeft" && signal[2].args.at("signal")=="main:raw" &&
          signal[3].args.at("signal")=="main:body" && signal[4].args.at("signal")=="panel.main:open");
    input_other.fixedStep();
    CHECK(input_other.takeEffects().empty());

    const auto token=[](const std::string&)->std::optional<int>{return 1;};
    domiro::EventDelivery<int> burst;
    const std::vector<std::string> destinations{"program"};
    auto sample = pointer_data;
    for (int i=0; i<400; ++i) {
        sample["x"]=i;
        CHECK(burst.offer(destinations,"input.pointer",sample,token));
    }
    CHECK(burst.pending.size()==1 && burst.pending.front().data.at("x")==399);
    for (int i=0; i<127; ++i) {
        CHECK(burst.offer(destinations,"action.started",{{"action","record"}},token));
        CHECK(burst.offer(destinations,"input.pointer",sample,token));
    }
    CHECK(burst.offer(destinations,"action.completed",{{"action","record"}},token));
    CHECK(burst.pending.size()==256);
    for (auto phase : {"up","cancel","leave"}) {
        sample["phase"]=phase;
        CHECK(burst.offer(destinations,"input.pointer",sample,token));
    }
    CHECK(burst.pending.size()==256 &&
        std::count_if(burst.pending.begin(),burst.pending.end(),[](const auto& row){return row.type=="action.started";})==127);
    CHECK(burst.pending[252].type=="action.completed" && burst.pending[253].data.at("phase")=="up" &&
          burst.pending[254].data.at("phase")=="cancel" && burst.pending[255].data.at("phase")=="leave");

    burst.pending.clear();
    for (int i=0; i<400; ++i) {
        auto drag=pointer_data;
        drag["x"]=i;
        for (const char* id : {"body","other"}) {
            drag["component"]=id;
            CHECK(burst.offer(destinations,"input.pointer",drag,token));
        }
        drag.erase("component");
        CHECK(burst.offer(destinations,"input.pointer",drag,token));
    }
    CHECK(burst.pending.size()==3 && burst.pending[0].data.at("component")=="body" &&
          burst.pending[1].data.at("component")=="other" && !burst.pending[2].data.contains("component"));
    CHECK(std::all_of(burst.pending.begin(),burst.pending.end(),[](const auto& row){return row.data.at("x")==399;}));

    // A ref-only target and two scripted models, with one persistent watcher.
    auto lifecycle = fixture;
    lifecycle["scene"]["models"] = json::array({
        {{"id","pet"},{"position",{4,0,0}}},
        {{"id","observer"},{"position",{100,0,0}}},
        {{"id","anchor"},{"position",{0,0,0}}}
    });
    auto& pet = lifecycle["behaviors"][0];
    pet["refs"] = {"anchor"};
    pet["capabilities"] = {{"events",{"done"}},{"actions",{"notify"}}};
    pet["source"] = R"JS((self, [anchor]) => {
        let count = 0;
        return {
            fixedUpdate(scene) {
                const [[x]] = scene.readPositions([self]);
                scene.writePositions([[self,x+1,0,0]]);
            },
            onEvent(scene,{data}) { scene.callAction('notify',{tag:data.tag,count:++count}); }
        };
    })JS";
    lifecycle["behaviors"].push_back({
        {"model","observer"},{"label","observer.js"},{"refs",{"pet"}},
        {"capabilities",{{"events",{"done"}},{"actions",{"notify"}}}},
        {"source",R"JS((self,[pet]) => ({
            fixedUpdate(scene) {
                const [[x]] = scene.readPositions([self]);
                try { scene.writePositions([[pet,20+x,0,0]]); }
                catch (e) {
                    if (!(e instanceof ReferenceError)) throw e;
                    scene.writePositions([[self,x+1,1,0]]);
                    return;
                }
                scene.writePositions([[self,x+1,0,0]]);
            },
            onEvent(scene,{data}) { scene.callAction('notify',{tag:data.tag}); }
        }))JS"}
    });
    const auto verified_lifecycle = lifecycle.dump();
    domiro::SceneBehavior run(verified_lifecycle, {}, false, nullptr, nullptr, nullptr, {}, &component),
                          other_run(verified_lifecycle, {}, false, nullptr, nullptr, nullptr, {}, &component);
    CHECK(run.supportsLifecycle() && run.modelActive("anchor") && !run.modelActive("absent"));
    const auto old = run.occurrence("pet"), observer = run.occurrence("observer");
    CHECK(run.isCurrent(old) && !other_run.isCurrent(old));
    CHECK(run.enqueue(old,"done",{{"tag","drained"}}));
    CHECK(run.advance(0.25));
    const auto drained = run.takeEffects();
    CHECK(drained.size()==1 && run.isCurrent(drained[0]) && !other_run.isCurrent(drained[0]));
    CHECK(run.enqueue(old,"done",{{"tag","buffered"}}));
    CHECK(run.enqueue(observer,"done",{{"tag","also-buffered"}}));
    CHECK(run.advance(0.25));
    for (size_t i=0;i<DOMIRO_JS_MESSAGE_LIMIT;++i) CHECK(run.enqueue(old,"done",{{"tag","queued"}}));
    CHECK(run.deactivateModel("pet") && !run.deactivateModel("pet"));
    CHECK(!run.isCurrent(old) && !run.isCurrent(drained[0]) && !run.enqueue(old,"done",json::object()));
    CHECK(run.positions().size()==3 && run.positions()[0].id=="pet" && !run.modelActive("pet"));
    CHECK(run.isCurrent(observer) && run.enqueue(observer,"done",{{"tag","survivor"}})); // purged queue capacity
    CHECK(run.deactivateModel("anchor") && !run.reactivateModel("pet") && !run.modelActive("pet"));
    CHECK(!run.reactivateModel("unknown") && run.reactivateModel("anchor"));
    CHECK(run.reactivateModel("pet") && !run.reactivateModel("pet"));
    CHECK(run.positions()[0].position.x==4 && run.isCurrent(observer));
    CHECK(run.enqueue(run.occurrence("pet"),"done",{{"tag","new"}}));
    CHECK(run.advance(0.25));
    effects=run.takeEffects();
    CHECK(effects.size()==3 && effects[0].args.at("tag")=="also-buffered" && effects[1].args.at("tag")=="survivor");
    CHECK(effects[2].args==json({{"tag","new"},{"count",1}}) && run.isCurrent(effects[2]));
    CHECK(!run.isCurrent(drained[0]) && !run.enqueue(old,"done",json::object()));
    CHECK(run.positions()[0].position.x==5); // old incoming writer cannot touch the new occurrence
    CHECK(run.positions()[1].position.x==103 && run.positions()[1].position.y==1);
    CHECK(other_run.positions()[0].position.x==4 && other_run.ticks()==0);
    std::cout << "verified same-name lifecycle: stale references/events/effects rejected, ref-only dependency remounted, observer survives\n";

    auto readonly = fixture;
    readonly["behaviors"][0]["capabilities"] = {{"events",json::array()},{"actions",json::array()},{"positions","read"}};
    {
        domiro::SceneBehavior paired_readonly(readonly.dump(), {artifact}, false, nullptr, nullptr, nullptr, {}, &component);
        CHECK(paired_readonly.supportsReadonlyPositions());
        bool denied_write = false;
        try { paired_readonly.advance(0.25); }
        catch (const std::runtime_error& e) { denied_write = std::string_view(e.what()).find("read-only") != std::string_view::npos; }
        CHECK(denied_write && paired_readonly.ticks() == 0 && paired_readonly.positions()[0].position.x == 0);
    }
    readonly["scene"]["models"].push_back({{"id","writer"},{"position",{10,0,0}}});
    auto& reader=readonly["behaviors"][0];
    reader["refs"]={"writer"};
    reader["capabilities"]={{"events",{"committed"}},{"actions",{"ack"}},{"positions","read"}};
    reader["source"]=R"JS((self,[writer]) => ({
        onEvent(scene, {data}) {
            const [[x], [y]] = scene.readPositions([self, writer]);
            let denied = false;
            try { scene.writePositions([[writer,800,0,0],[self,900,0,0]]); }
            catch (e) { if (e instanceof TypeError) denied = true; else throw e; }
            if (!denied) throw Error('read-only binding wrote positions');
            scene.callAction('ack',{x,y,text:data.text});
        }
    }))JS";
    readonly["behaviors"].push_back({{"model","writer"},{"label","legacy.js"},{"refs",json::array()},
        {"source","self => scene => { const [[x]] = scene.readPositions([self]); scene.writePositions([[self,x+1,0,0]]); }"}});
    domiro::SceneBehavior mixed(readonly.dump(), {}, false, nullptr, nullptr, nullptr, {}, &component);
    CHECK(mixed.supportsReadonlyPositions() && mixed.enqueue("pet","committed",{{"text","first"}}));
    CHECK(mixed.advance(0.25));
    effects=mixed.takeEffects();
    CHECK(effects.size()==1 && effects[0].action=="ack" && effects[0].args==json({{"x",0},{"y",10},{"text","first"}}));
    CHECK(mixed.positions()[0].position.x==0 && mixed.positions()[1].position.x==11);
    CHECK(mixed.deactivateModel("pet") && mixed.reactivateModel("pet"));
    CHECK(mixed.enqueue("pet","committed",{{"text","second"}}) && mixed.advance(0.25));
    effects=mixed.takeEffects();
    CHECK(effects.size()==1 && effects[0].args==json({{"x",0},{"y",11},{"text","second"}}));
    CHECK(mixed.positions()[0].position.x==0 && mixed.positions()[1].position.x==12);
    std::cout << "read-only source/paired policy denies writes, preserves reads/actions and sibling writer after remount\n";

    // Same locally compiled bytes on the mandatory mixed startup path.
    {
        domiro::SceneBehavior paired_mixed(fixture.dump(), {artifact}, true, nullptr, nullptr, nullptr, {}, &component);
        CHECK(paired_mixed.supportsMixedStep() && paired_mixed.seedExternalPosition(0, DomiroJsPosition{40,2,3}));
        for(int i=0;i<2;++i){
            bool blocked = false;
            try { paired_mixed.fixedStep(); }
            catch (const std::runtime_error& e) {
                blocked = std::string_view(e.what()).find("position controlled by native behavior")!=std::string_view::npos;
            }
            CHECK(blocked && paired_mixed.ticks()==0 && paired_mixed.samplePosition(0)->x==40);
        }
    }
    auto sync = fixture;
    sync["scene"]["models"].push_back({{"id","native-target"},{"position",{8,0,0}}});
    auto& watcher = sync["behaviors"][0];
    watcher["refs"] = {"native-target"};
    watcher["capabilities"] = {{"events",json::array()},{"actions",{"snapshot"}}};
    watcher["source"] = R"JS((self,[target]) => scene => {
        let note;
        try {
            const [[x]] = scene.readPositions([target]);
            note = 'present:' + x;
            try { scene.writePositions([[self,100,0,0],[target,300,0,0]]); }
            catch (e) { if (!(e instanceof TypeError)) throw e; }
        } catch(e) {
            if (!(e instanceof ReferenceError)) throw e;
            note = e.message;
        }
        scene.callAction('snapshot',{note});
    })JS";
    domiro::SceneBehavior sync_run(sync.dump(), {}, true, nullptr, nullptr, nullptr, {}, &component),
                          pure(sync.dump(), {}, false, nullptr, nullptr, nullptr, {}, &component);
    CHECK(!pure.seedExternalPosition(1, DomiroJsPosition{19,0,0}));
    const auto native_occurrence = sync_run.occurrence("native-target");
    CHECK(!sync_run.seedExternalPosition(2,std::nullopt));
    CHECK(!sync_run.seedExternalPosition(1,DomiroJsPosition{INFINITY,0,0}) && sync_run.samplePosition(1)->x==8);
    CHECK(sync_run.seedExternalPosition(1,DomiroJsPosition{19,0,0}) && sync_run.isCurrent(native_occurrence));
    CHECK(sync_run.canStep() && !sync_run.fixedStep() && sync_run.ticks()==1);
    CHECK(sync_run.samplePosition(0)->x==0 && sync_run.samplePosition(1)->x==19);
    CHECK(sync_run.takeEffects().at(0).args.at("note")=="present:19");
    CHECK(sync_run.seedExternalPosition(1,std::nullopt) && !sync_run.samplePosition(1));
    CHECK(!sync_run.fixedStep() && sync_run.takeEffects().at(0).args.at("note")=="external model is inactive");
    CHECK(sync_run.seedExternalPosition(1,DomiroJsPosition{24,0,0}) && sync_run.isCurrent(native_occurrence));
    CHECK(!sync_run.fixedStep() && sync_run.takeEffects().at(0).args.at("note")=="present:24");
    CHECK(sync_run.deactivateModel("native-target") && !sync_run.isCurrent(native_occurrence));
    CHECK(sync_run.seedExternalPosition(1,std::nullopt) && !sync_run.seedExternalPosition(1,DomiroJsPosition{29,0,0}));
    CHECK(sync_run.reactivateModel("native-target") && !sync_run.samplePosition(1));
    CHECK(sync_run.seedExternalPosition(1,DomiroJsPosition{29,0,0}) && !sync_run.isCurrent(native_occurrence));
    CHECK(!sync_run.fixedStep() && sync_run.takeEffects().at(0).args.at("note")=="stale model handle");
    for(unsigned i=0;i<=7*DOMIRO_JS_MESSAGE_LIMIT;++i){ CHECK(sync_run.canStep()); sync_run.fixedStep(); }
    CHECK(!sync_run.canStep());
    const auto before_blocked=sync_run.ticks();
    bool backpressure=false;
    try { sync_run.fixedStep(); } catch (const std::logic_error&) { backpressure=true; }
    CHECK(backpressure && sync_run.ticks()==before_blocked);
    sync_run.discardEffects();
    CHECK(sync_run.canStep() && sync_run.takeEffects().empty() && !sync_run.fixedStep());
    std::cout << "mixed snapshot: source and paired, inactive/stale distinction, native authority, and fixed-step backpressure\n";

    // Exercise scoped calls in the real paired behavior runtime, including a
    // controller without scene geometry and an uncaught error after staging.
    struct State { std::string text{"draft"}; bool clear=false; unsigned selections=0; };
    State state;
    const auto draft=[](const DomiroJsData& t){
        const auto has=[&](const char* key,const char* value){
            return std::any_of(t.fields,t.fields+t.count,[&](const DomiroJsField& f){
                return f.kind==DOMIRO_JS_TEXT&&!std::strcmp(f.key,key)&&!std::strcmp(f.value.text,value);
            });
        };
        return t.count==3&&has("panel","chat")&&has("node","draft")&&has("property","text");
    };
    struct Gateway { State& state; decltype(draft)& allowed; } gateway{state,draft};
    const DomiroJsSceneApi props{
        &gateway,
        [](void* p,const char* program,const DomiroJsData* target,DomiroJsPropertyValue* out){
            const auto& g=*static_cast<Gateway*>(p);
            if(std::strcmp(program,"composer")||!g.allowed(*target))return false;
            *out={};std::strcpy(out->text,g.state.text.c_str());return true;
        },
        [](void* p,const char* program,const DomiroJsData* target,const DomiroJsPropertyValue* value){
            const auto& g=*static_cast<Gateway*>(p);
            if(std::strcmp(program,"composer")||!g.allowed(*target)||value->components||value->text[0])return false;
            return g.state.clear=true;
        },
        nullptr,
        [](void* p,bool ok){
            const auto& g=*static_cast<Gateway*>(p);
            if(g.state.clear&&ok)g.state.text.clear();
            g.state.clear=false;
        },
        [](void* p,const char* program,uint32_t, unsigned op,const DomiroJsData*,const char* query,uint32_t match,bool,uint32_t* out){
            if(std::strcmp(program,"composer"))return false;
            if(op==0&&(match==0||match==42)&&!std::strcmp(query,"find")){*out=42;return true;}
            if((op==1||op==3)&&match==42){++static_cast<Gateway*>(p)->state.selections;return true;}
            return false;
        }
    };
    auto scoped=fixture;
    scoped["behaviors"][0]={{"model","composer"},{"controller",true},{"label","composer.js"},{"refs",json::array()},
        {"capabilities",{{"events",json::array()},{"actions",json::array()},
            {"localEvents",json::array({{{"panel","chat"},{"node","draft"},{"type","entry.submit"}}})}}},
        {"source",R"JS((self,refs) => {
            if(self!==null || refs.length || globalThis.domiro!==undefined) throw Error('ambient controller capability');
            const target={panel:'chat',node:'draft',property:'text'}, scope={panel:'chat',node:'history'};
            let hit;
            return {onEvent(scene,{data}) {
                if (data.probe) {
                    if(!hit || !scene.ui.selectText(scope,hit) || !scene.ui.clearTextSelection(scope,hit))
                        throw Error('retained match lost');
                    return;
                }
                if (Object.hasOwn(data,'text') || scene.property.get({...target,node:'other'})!==null ||
                    scene.property.set({...target,node:'other'},'') || scene.property.set(target,1) ||
                    scene.ui.selectText(scope,{token:42})) throw Error('unauthorized capability');
                const text=scene.property.get(target);
                if(text!=='draft')throw Error('expected pre-tick draft');
                hit=scene.ui.findText(scope,'find');
                if(!hit || Object.keys(hit).length)throw Error('invalid match handle');
                if(data.abort){
                    if(!scene.event.publish('comment',{text})) throw Error('publication unexpectedly denied');
                    scene.property.set(target,'');
                    throw Error('deliberate rollback');
                }
                if(scene.event.publish('missing',{text}) || !scene.event.publish('comment',{text}) ||
                   !scene.property.set(target,'')) throw Error('scoped submit failed');
            }};
        })JS"}};
    const auto validator=[](std::string_view program,std::string_view type,const json& payload){
        return program=="composer"&&type=="comment"&&payload==json{{"text","draft"}};
    };
    domiro::SceneBehavior composer(scoped.dump(),{},false,&props,nullptr,nullptr,validator,&component);
    CHECK(composer.positions().size()==1 && composer.positions()[0].id=="pet");
    CHECK(composer.enqueue("composer","entry.submit",{{"abort",true}}));
    bool rolledBack=false;
    try { composer.fixedStep(); } catch(const std::runtime_error& e) {
        rolledBack=std::string_view(e.what()).find("deliberate rollback")!=std::string_view::npos;
    }
    CHECK(rolledBack&&state.text=="draft"&&!state.clear&&composer.takePublications().empty());
    CHECK(composer.enqueue("composer","entry.submit",json::object())&&!composer.fixedStep());
    const auto published=composer.takePublications();
    CHECK(state.text.empty()&&published.size()==1&&composer.isCurrent(published[0])&&
          published[0].type=="comment"&&published[0].data==json({{"text","draft"}}));
    CHECK(composer.enqueue("composer","entry.submit",{{"probe",true}})&&!composer.fixedStep());
    CHECK(state.selections==2);
    unsigned faults=0;
    const DomiroJsSceneApi isolatedApi{&faults};
    auto isolated=scoped;
    isolated["behaviors"][0]["source"]=R"JS((self,refs) => ({
        onEvent(scene,{data}){
            if(!scene.event.publish('comment',{text:'draft'})) throw Error('unexpected denial');
            if(data.abort)throw Error('isolated rollback');
        }
    }))JS";
    domiro::SceneBehavior survivor(isolated.dump(),{},false,&isolatedApi,
        [](void* context,const char*,const DomiroJsError*){++*static_cast<unsigned*>(context);},nullptr,validator,&component);
    CHECK(survivor.enqueue("composer","entry.submit",json::object())&&!survivor.fixedStep());
    CHECK(survivor.enqueue("composer","entry.submit",{{"abort",true}})&&!survivor.fixedStep());
    const auto survived=survivor.takePublications();
    CHECK(faults==1&&survived.size()==1&&survived[0].type=="comment");
    std::cout << "JS publication: successful tick retained; thrown and isolated ticks rolled back\n";
}
