// SPDX-License-Identifier: MIT
#include "native_motion.hpp"
#include "mixed_step.hpp"
#include "../package-verification/package_verification.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
void check(bool passed, const char* why) { if (!passed) throw std::logic_error(why); }
std::string read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::logic_error("cannot open test fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void testMixed(const std::filesystem::path& manifest, std::string_view bytes) {
    domiro::package_verification::BehaviorComponent component;
    const auto source = domiro::package_verification::read(manifest, bytes, &component).value();
    domiro::NativeMotion native(manifest, bytes, source), other(manifest, bytes, source);
    domiro::SceneBehavior js(source, {}, true, nullptr, nullptr, nullptr, {}, &component),
                          neighbor(source, {}, true, nullptr, nullptr, nullptr, {}, &component);
    domiro::MixedStep step(native, js), independent(other, neighbor);
    const auto dt = step.stepSeconds();
    auto observe = [&](double x) {
        const auto effects = js.takeEffects();
        check(effects.size() == 1 && effects[0].args.at("x") == x, "JS did not observe pre-step native sample");
    };
    check(!step.advance(dt / 2) && step.ticks() == 0, "mixed step advanced early");
    check(step.advance(dt / 2) && native.positions()[0].position.x == 3, "native did not read first JS sample");
    observe(10);
    check(step.advance(dt) && native.positions()[0].position.x == 4, "native observed post-step or stale JS position");
    observe(3);
    check(independent.ticks() == 0 && other.positions()[0].position.x == 10, "mixed runtime affected another Run");

    const auto earlier = step.ticks();
    step.advance(500);
    check(step.ticks() == earlier + 8, "mixed catch-up exceeded or missed eight ticks");
    for (unsigned i = 0; i < 32 && js.canStep(); ++i) step.advance(dt * 8);
    check(!js.canStep(), "fixture did not reach JS effect backpressure");
    const auto blocked = step.ticks();
    step.advance(dt * 8);
    check(step.ticks() == blocked && js.ticks() == blocked && native.ticks() == blocked,
          "backpressure advanced one side");
    js.takeEffects();
    step.advance(0);
    check(step.ticks() == blocked + 8, "backpressure dropped the pending fixed steps");
    js.takeEffects();

    check(native.deactivateModel("js") && js.deactivateModel("js"), "could not retire JavaScript writer");
    const auto last = native.positions()[0].position.x;
    step.advance(dt);
    observe(last);
    check(native.positions()[0].position.x == -99, "native read inactive JS model");
    check(native.reactivateModel("js") && js.reactivateModel("js"), "could not remount JavaScript writer");
    step.advance(dt);
    observe(-99);
    check(native.positions()[0].position.x == -99, "native stale inbound reference rebound to same ID");
    check(native.deactivateModel("self") && js.deactivateModel("self"), "could not retire native writer");
    step.advance(dt);
    observe(-77);
    check(native.reactivateModel("self") && js.reactivateModel("self"), "could not remount native writer");
    step.advance(dt);
    observe(-77);
    check(native.positions()[0].position.x > 3 && step.ticks() == js.ticks() && step.ticks() == native.ticks(),
          "fresh native mount did not bind the active JS writer");
    const auto completed = step.ticks();
    step.advance(dt); // Queue a previously successful effect, then fail the next advance.
    check(js.enqueue("observer", "fixture.fail", nlohmann::json::object()), "could not queue fault fixture");
    bool failed = false;
    try { step.advance(dt); } catch (const std::runtime_error& e) {
        failed = std::string_view(e.what()).find("fixture fault") != std::string_view::npos;
    }
    check(failed && native.ticks() == completed + 1 && step.ticks() == completed + 1 &&
          js.takeEffects().empty(), "failed mixed advance leaked effects or advanced native");
    failed = false;
    try { step.advance(dt); } catch (const std::logic_error&) { failed = true; }
    check(failed && step.ticks() == completed + 1, "failed mixed scheduler resumed");
    std::cout << "mixed pre-step, backpressure, independence and remount verified\n";
}

void testProperties(domiro::NativeMotion& run) {
    double sample = 3;
    unsigned reads = 0, validated = 0, committed = 0;
    std::string text;
    run.setPropertyApi({
        [&](std::string_view program, std::uint32_t ordinal, DomiroFramePropertyValue& value) {
            check(program == "self" && ordinal == 0, "read did not use signed program and ordinal");
            ++reads;
            value.kind = DOMIRO_FRAME_PROPERTY_SCALAR;
            value.value.scalar = sample;
            return true;
        },
        [&](std::string_view program, std::uint32_t ordinal, const DomiroFramePropertyValue& value) {
            check(program == "self" && ordinal == 1 && value.kind == DOMIRO_FRAME_PROPERTY_TEXT,
                  "validate did not use signed program, ordinal and typed text");
            ++validated;
            return true;
        },
        [&](std::string_view program, std::uint32_t ordinal, const DomiroFramePropertyValue& value) {
            check(program == "self" && ordinal == 1, "commit did not use signed program and ordinal");
            ++committed;
            text.assign(value.value.text.data, value.value.text.size);
        }
    });
    const auto dt = run.stepSeconds();
    check(!run.advance(dt) && run.ticks() == 1 && text == "p3" && committed == 1,
          "property-only tick did not commit");
    sample = 7;
    run.advance(dt);
    check(reads == 2 && validated == 2 && committed == 1 && text == "p3",
          "failed native callback committed a property");
    check(run.deactivateModel("self"), "could not detach native property mount");
    run.advance(dt);
    check(reads == 2, "detached mount kept invoking property callbacks");
    check(run.reactivateModel("self"), "could not remount native property binding");
    sample = 4;
    run.advance(dt);
    check(reads == 3 && committed == 2 && text == "p4", "remount lost signed grants");
    run.setPropertyApi({});
    run.advance(dt);
    check(reads == 3 && committed == 2, "cleared bridge kept invoking callbacks");
    std::cout << "native signed property bridge committed and rolled back\n";
}

void testCapabilities(domiro::NativeMotion& run) {
    unsigned pumps = 0, projected = 0, finds = 0, scrolls = 0, validations = 0;
    std::uint64_t mount = 0;
    bool fail = false, full = false;
    run.setQueryApi({
        [&](std::string_view program, std::string_view viewport, std::string_view instance,
            std::string_view mesh, std::string_view joint, DomiroFrameVec3 point, DomiroFrameProjection& result) {
            check(program == "self" && viewport == "main" && point.x == 2 && point.y == 0 && point.z == 0,
                  "unexpected native projection source");
            check(instance.empty() ? mesh.empty() && joint.empty() :
                  instance == "target" && mesh == "rig" && joint == "head", "unauthorized projection reached owner");
            ++projected;
            result = {14, instance.empty() ? 0.0 : 20.0, 1, 1};
            return true;
        },
        [&](std::string_view program, std::uint64_t id, std::uint32_t op, std::string_view panel,
            std::string_view node, std::string_view query, std::uint32_t prior, bool reverse, std::uint32_t& result) {
            check(program == "self" && panel == "chat" && node == "history" && !reverse, "unexpected UI text scope");
            if (op == DOMIRO_FRAME_TEXT_FIND) {
                check(!prior && query == "find", "stale or malformed match reached owner");
                ++finds;
                mount = id;
                result = 17;
            } else {
                check(op == DOMIRO_FRAME_TEXT_SCROLL && mount == id && query.empty() && prior == 17, "wrong owner match");
                ++scrolls;
            }
            return true;
        }
    });
    run.setPublishValidator([&](std::string_view program, std::string_view type, const nlohmann::json& data) {
        check(program == "self" && type == "notice" && data.at("received").is_string(), "unsigned event reached owner");
        ++validations;
        return true;
    });
    run.setInputPump([&](domiro::NativeMotion& owner) {
        ++pumps;
        const auto target = owner.occurrence("self");
        check(!owner.isCurrent(owner.occurrence("target")) && owner.isCurrent(target), "route on a non-module");
        check(!owner.enqueue(target, "public.no", nlohmann::json::object()) &&
              !owner.enqueue(target, "entry.submit", {{"panel", "chat"}, {"node", "other"}}) &&
              !owner.enqueue(target, "action.completed", {{"action", "other"}}) &&
              !owner.enqueue(target, "public.in", {{"bad", nlohmann::json::array()}}),
              "native accepted an unauthorized selection or malformed payload");
        if (fail) check(owner.enqueue(target, "public.abort", nlohmann::json::object()), "abort route rejected");
        else if (full) {
            for (unsigned i = 0; i < DOMIRO_FRAME_MAX_EVENTS; ++i)
                check(owner.enqueue(target, "public.in", nlohmann::json::object()), "inbox rejected within bound");
            check(!owner.enqueue(target, "public.in", nlohmann::json::object()), "inbox failed to enforce bound");
        } else {
            check(owner.enqueue(target, "public.in", nlohmann::json::object()) &&
                  owner.enqueue(target, "entry.submit", {{"panel", "chat"}, {"node", "entry"}, {"reverse", true}}) &&
                  owner.enqueue(target, "action.completed", {{"action", "ping"}}), "signed route rejected");
        }
    });
    const auto dt = run.stepSeconds();
    const auto old = run.occurrence("self");
    check(!run.advance(dt / 2) && !pumps, "pumped input without a full tick");
    run.advance(dt / 2);
    const auto published = run.takePublications();
    check(pumps == 1 && projected == 2 && finds == 1 && scrolls == 1 && validations == 3 && published.size() == 3 &&
          run.isCurrent(published[0]) && published[0].data.at("received") == "public.in" &&
          published[1].data.at("received") == "entry.submit" && published[2].data.at("received") == "action.completed",
          "authorized native queries or event FIFO failed");
    fail = true;
    run.advance(dt);
    check(validations == 4 && run.takePublications().empty(), "failed callback leaked staged native publication");
    check(run.deactivateModel("self") && run.reactivateModel("self") && !run.isCurrent(old) &&
          !run.enqueue(old, "public.in", nlohmann::json::object()) && !run.isCurrent(published[0]),
          "stale native event destination or publication survived remount");
    fail = false;
    full = true;
    run.advance(dt);
    check(run.takePublications().size() == DOMIRO_FRAME_MAX_EVENTS, "native remount or full inbox lost signed events");
    run.setInputPump({});
    run.advance(dt);
    check(run.takePublications().empty(), "native inbox redelivered a consumed event");
    // Selectors must match before an event enters the native ABI queue.
    const auto current = run.occurrence("self");
    nlohmann::json key{{"surface","main"},{"key","ArrowLeft"},{"code",37},{"phase","down"},
                       {"shift",true},{"ctrl",false},{"alt",false},{"meta",false}};
    const nlohmann::json pointer{{"surface","main"},{"component","body"},{"phase","move"},{"x",12},{"y",14},{"width",320},{"height",240},
        {"button","none"},{"buttons",0},{"wheelX",0},{"wheelY",0},{"shift",false},{"ctrl",false},{"alt",false},{"meta",false}};
    check(!run.enqueue(old,"input.key",key) &&
          !run.enqueue(current,"input.pointer",{{"surface","foreign"}}) &&
          !run.enqueue(current,"input.spoof",pointer), "native input widened a boundary");
    auto mismatched=pointer;
    mismatched["component"]="other";
    check(!run.enqueue(current,"input.pointer",mismatched), "native input crossed sibling components");
    mismatched.erase("component");
    check(!run.enqueue(current,"input.pointer",mismatched), "native component subscription accepted raw pointer");
    key["surface"]="foreign";
    check(!run.enqueue(current,"input.key",key), "native Any crossed surfaces");
    key["surface"]="main";
    key["key"]="Any";
    check(!run.enqueue(current,"input.key",key), "native delivered Any as a key");
    key["key"]="invalid";
    check(!run.enqueue(current,"input.key",key), "native delivered an unknown key");
    key["key"]="ArrowLeft";
    const nlohmann::json page{{"page","panel.main"},{"signal","open"},{"progress",0.5}};
    check(!run.enqueue(current,"web.message",{{"page","panel.other"}}) &&
          !run.enqueue(current,"web.message",{{"page","Panel.main"}}) &&
          !run.enqueue(current,"web.message",{{"page",17}}) &&
          !run.enqueue(old,"web.message",page), "native web message crossed a page or occurrence");
    check(run.enqueue(current,"input.key",key) && run.enqueue(current,"input.pointer",pointer) &&
          run.enqueue(current,"web.message",page), "authorized native scoped events were rejected");
    run.advance(dt);
    const auto observed = run.takePublications();
    check(observed.size()==3 && observed[0].data.at("received")=="input.key" &&
          observed[1].data.at("received")=="input.pointer" && observed[2].data.at("received")=="web.message",
          "native scoped events did not reach ABI callback in order");
    std::cout << "native signed capability bridge verified without JS\n";
}

void testOwnership(domiro::NativeMotion& run, bool controller) {
    using J = nlohmann::json;
    const std::string_view id = controller ? "app.controller" : "self";
    const auto dt = run.stepSeconds();
    const auto old = run.occurrence(id);
    check(run.isCurrent(old) && run.allowsAction(id,"ping"), "mount grants lost");
    check(run.positions().size() == (controller ? 0 : 1), "non-writer polluted position inventory");
    if (!controller) {
        check(run.positions()[0].id == "target", "writable reference lost its writer");
        check(run.observeGrabPosition(id,{8,4,0}) && !run.observeGrabPosition("target",{99,0,0}),
              "grab input bypassed writer ownership");
    } else {
        check(!run.deactivateModel(id) && !run.canReactivateModel(id) &&
              run.observeGrabPosition("absent",{99,0,0}), "controller acquired a model slot");
        run.setQueryApi({[&](auto program, auto viewport, auto, auto, auto, auto, DomiroFrameProjection& out){
            if (program!=id || viewport!="main") return false;
            out={20,0,1,1}; return true;
        },{}});
    }
    double prop = -1;
    run.setPublishValidator([&](auto program, auto type, const J& data){
        return program==id && type=="notice" && data.at("x").is_number();
    });
    run.setPropertyApi({{},[&](auto program, auto ordinal, const auto& value){
        return program==id && ordinal==0 && value.kind==DOMIRO_FRAME_PROPERTY_SCALAR;
    },[&](auto,auto,const auto& value){prop=value.value.scalar;}});
    if (controller)
        check(!run.enqueue(old,"button.press",{{"panel","chat"},{"node","foreign"}}),"unsigned local node route admitted");
    check(controller ? run.enqueue(old,"button.press",{{"panel","chat"},{"node","entry"}}) :
                       run.enqueue(old,"public.in",J::object()),"signed ingress rejected");
    run.mixedFixedStep();
    const double x = controller ? 0 : 8;
    const auto actions = run.takeEffects();
    const auto published = run.takePublications();
    check(actions.size()==1 && run.isCurrent(actions[0]) && actions[0].model==id && actions[0].args.at("x")==x &&
          published.size()==1 && run.isCurrent(published[0]) && published[0].data.at("x")==x && prop==x+1,
          "granted query/action/property/publication or actual self sample lost");
    if (!controller) check(run.positions()[0].position.x==18, "writable reference did not commit");
    check(run.enqueue(old,"public.abort",J::object()),"negative fixture event rejected before module");
    bool denied=false;
    try { run.mixedFixedStep(); } catch (const std::runtime_error&) { denied=true; }
    check(denied && run.takeEffects().empty() && run.takePublications().empty() && prop==x+1,
          "unauthorized self write leaked sibling effects");
    if (!controller) {
        check(run.positions()[0].position.x==18, "read-only rejection leaked reference write");
        check(run.deactivateModel(id) && run.observeGrabPosition(id,{14,0,0}) && !run.isCurrent(old) &&
              run.reactivateModel(id) && !run.isCurrent(actions[0]) && !run.isCurrent(published[0]),
              "read-only mount did not follow model lifetime");
        check(run.observeGrabPosition(id,{12,4,0}) && run.enqueue(run.occurrence(id),"public.in",J::object()),
              "reactivated native reader rejected current sample");
        run.mixedFixedStep();
        check(run.positions()[0].position.x==22, "reactivated reader did not observe new snapshot");
    }
    std::cout << (controller ? "controller without models verified" : "read-only self and writable reference verified") << '\n';
}

void testMixedOwner(domiro::NativeMotion& run, std::string_view source,
                    const domiro::package_verification::BehaviorComponent& component) {
    domiro::SceneBehavior js(source, {}, true, nullptr, nullptr, nullptr, {}, &component);
    domiro::MixedStep step(run, js);
    const auto binding = run.occurrence("self");
    check(run.importsFromJs()==std::vector<std::string>{"self"} && run.positions()[0].id=="target",
          "read-only self did not use the JS writer's crossing inventory");
    check(!run.observeGrabPosition("self",{100,0,0}),"grab input overwrote JS writer");
    run.setPublishValidator([](auto, auto, const auto&){return true;});
    run.setPropertyApi({{},[](auto,auto,const auto&){return true;},[](auto,auto,const auto&){}});
    for (int i=0; i<2; ++i) {
        check(run.enqueue(binding,"public.in",nlohmann::json::object()),"mixed input rejected");
        check(step.advance(step.stepSeconds()),"mixed writer did not advance");
        const auto effects=run.takeEffects();
        check(effects.size()==1 && effects[0].args.at("x")==3+i && run.positions()[0].position.x==13+i,
              "native self reader observed post-tick or wrong owner sample");
    }
    std::cout << "native read-only self observed mixed pre-tick JS writer\n";
}
} // namespace

int main(int argc, char** argv) try {
    check(argc >= 3 && argc <= 4, "expected mode, manifest and optional JS document");
    const std::string_view mode(argv[1]);
    const auto manifest = std::filesystem::absolute(argv[2]);
    const auto bytes = read(manifest);
    const auto js = argc == 4 ? read(argv[3]) : std::string{};
    const auto source = argc == 4 ? std::optional<std::string_view>(js) : std::nullopt;
    if (mode == "mixed") { testMixed(manifest, bytes); return 0; }
    if (mode == "mixed-read-self") {
        domiro::package_verification::BehaviorComponent component;
        const auto verified = domiro::package_verification::read(manifest,bytes,&component).value();
        domiro::NativeMotion run(manifest, bytes, verified);
        testMixedOwner(run,verified,component);
        return 0;
    }
    if (mode == "validate") domiro::NativeMotion::validate(manifest, bytes, source);
    else if (mode == "validate-denied" || mode == "denied") {
        try {
            if (mode == "denied") { domiro::NativeMotion runtime(manifest, bytes, source); }
            else domiro::NativeMotion::validate(manifest, bytes, source);
        } catch (const std::exception& error) {
            std::cout << error.what() << '\n';
            return 0;
        }
        throw std::logic_error("expected native frame rejection");
    } else {
        domiro::NativeMotion run(manifest, bytes, source);
        if (mode == "properties") { testProperties(run); return 0; }
        if (mode == "capabilities") { testCapabilities(run); return 0; }
        if (mode == "controller" || mode == "read-self") {
            if (mode == "controller") {
                domiro::NativeMotion neighbor(manifest, bytes);
                const auto unowned = neighbor.occurrence("app.controller");
                check(neighbor.isCurrent(unowned) && !run.isCurrent(unowned) &&
                      !run.enqueue(unowned,"button.press",{{"panel","chat"},{"node","entry"}}),
                      "controller occurrence crossed Runs");
            }
            testOwnership(run, mode == "controller");
            return 0;
        }
        if (mode == "pure") {
            check(!run.active() && !run.advance(1) && run.positions().empty() && run.ticks() == 0,
                  "data-only package unexpectedly ran native code");
            return 0;
        }
        if (mode == "lifecycle" || mode == "read-only-lifecycle") {
            const bool writable = mode == "lifecycle";
            domiro::NativeMotion neighbor(manifest, bytes, source);
            const auto step = run.stepSeconds();
            const auto& rows = run.positions();
            check(rows.size() == (writable ? 2U : 1U) && rows[0].id == "self" &&
                  (!writable || rows[1].id == "target"), "lifecycle changed writer inventory");
            check(!run.canReactivateModel("target") && !run.reactivateModel("target") &&
                  !run.deactivateModel("js") && !run.deactivateModel("missing"), "not an inactive declared model");
            check(run.advance(step) && rows[0].position.x == 4 &&
                  (!writable || rows[1].position.y == 6), "initial native update missing");
            const auto original = rows[0].position;
            check(original.y > 0 && original.z > 0, "fixture did not observe both handle generations");
            check(run.deactivateModel("target") && !run.deactivateModel("target"), "target retirement failed");
            check(!run.advance(step) && rows[0].position.x == 4 &&
                  (!writable || rows[1].position.y == 6), "inactive target or stale reference still updated");
            check(run.canReactivateModel("target") && run.reactivateModel("target"), "target reactivation failed");
            check(!run.advance(step) && rows[0].position.x == 4 &&
                  (!writable || rows[1].position.y == 4), "inbound reference silently rebound or baseline was lost");
            check(run.deactivateModel("target") && run.deactivateModel("self"), "dependent model retirement failed");
            check(!run.canReactivateModel("self") && !run.reactivateModel("self") &&
                  rows[0].position.x == 4, "missing dependency allowed partial reactivation");
            check(run.reactivateModel("target"), "dependency reactivation failed");
#if defined(__linux__)
            // Unlike the Windows image loader, Linux maps a private pinned copy.
            const auto library = manifest.parent_path() / "native-frame-0.so";
            check(std::filesystem::remove(library), "could not remove test image before reactivation");
#endif
            check(run.canReactivateModel("self") && run.canReactivateModel("self") &&
                  rows[0].position.x == 4, "preflight changed position or state");
            check(run.reactivateModel("self") && !run.canReactivateModel("self") &&
                  rows[0].position.x == 3, "self reactivation did not use pinned module and authored baseline");
            check(run.advance(step) && rows[0].position.x == 4 &&
                  (!writable || rows[1].position.y == 6), "fresh mount did not capture current target");
            check(rows[0].position.y > original.y && rows[0].position.z > original.z,
                  "fresh binding did not observe fresh handle generations");
            check(neighbor.ticks() == 0 && neighbor.positions()[0].position.x == 3 &&
                  neighbor.advance(step) && neighbor.positions()[0].position.x == 4, "lifecycle leaked to another scene");
            std::cout << "native model lifecycle verified\n";
            return 0;
        }
        check(mode == "move", "unknown test mode");
        const auto verify = [](const domiro::NativeMotion& m, std::uint64_t tick) {
            const auto& rows = m.positions();
            check(rows.size() == 2 && rows[0].id == "self" && rows[1].id == "target", "wrong native writer set");
            check(m.ticks() == tick && rows[0].position.x == 3 + tick && rows[1].position.y == 4 + 2 * tick,
                  "actual module failed to move self and named reference");
        };
        domiro::NativeMotion second(manifest, bytes, source);
        const double half = run.stepSeconds() / 2;
        check(!run.advance(half) && run.ticks() == 0, "sub-step advanced the scene");
        check(run.advance(half), "first callback did not change positions");
        verify(run, 1);
        verify(second, 0);
        check(run.advance(100), "bounded catch-up did not change positions");
        verify(run, 9);
        verify(second, 0);
        std::cout << "native ticks=9 self.x=" << run.positions()[0].position.x
                  << " ref.y=" << run.positions()[1].position.y << '\n';
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
