#include "domiro_native_scene.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>

using namespace domiro::native_frame;
namespace fs = std::filesystem;

#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << __LINE__ << ": " << #condition << '\n'; std::exit(EXIT_FAILURE); \
} } while (false)

namespace {
template<class F> void rejects(F request, const char* diagnostic) {
    try { request(); }
    catch (const std::exception& e) {
        CHECK(std::string(e.what()).find(diagnostic) != std::string::npos);
        return;
    }
    CHECK(false);
}

VerifyImage expected_fixture(const fs::path& expected) {
    std::ifstream file(expected, std::ios::binary);
    std::vector<unsigned char> image((std::istreambuf_iterator<char>(file)), {});
    return [expected, image = std::move(image)](const fs::path& path,
                   const unsigned char* bytes, std::size_t size) {
        return path == expected && size == image.size() && std::equal(image.begin(), image.end(), bytes);
    };
}

void assert_position(const Scene& scene, DomiroFrameHandle handle, double x, double y, double z) {
    const auto result = scene.position(handle);
    CHECK(result && result->x == x && result->y == y && result->z == z);
}

void independent_instances(Module c, Module cpp) {
    Scene scene(0.25);
    const auto a = scene.add_model({1, 0, 0});
    const auto b = scene.add_model({10, 0, 0});
    const auto follower = scene.add_model({-1, 0, 0});
    const auto one = scene.attach(c, a);
    CHECK(scene.fixed_step().writes_committed == 1);
    const auto two = scene.attach(c, b);
    const auto follows = scene.attach(cpp, follower, {{"target", a}});
    const auto second = scene.fixed_step();
    CHECK(second.tick == 2 && second.callbacks == 3 && second.rejected == 0 && second.writes_committed == 3);
    assert_position(scene, a, 1.75, 2, 0);
    assert_position(scene, b, 10.25, 2, 0);
    assert_position(scene, follower, 1.25, 0, 1); // Reads pre-step state despite mount order.

    CHECK(scene.remove_model(a) && !scene.last_result(one) && !scene.position(a));
    CHECK(!scene.remove_model(a) && !scene.detach(one));
    const auto replacement = scene.add_model({32, 0, 0});
    CHECK(replacement.slot == a.slot && replacement.generation != a.generation);
    const auto third = scene.fixed_step();
    CHECK(third.callbacks == 2 && third.rejected == 0);
    assert_position(scene, follower, 0, 0, -1); // Stale ref is not rebound to replacement.
    assert_position(scene, b, 10.75, 3, 0);
    CHECK(scene.last_result(follows) == DOMIRO_FRAME_OK && scene.detach(two));
    const auto clean = scene.attach(c, replacement, {{"require-clean", b}});
    CHECK(scene.fixed_step().callbacks == 2 && scene.last_result(clean) == DOMIRO_FRAME_OK);
    assert_position(scene, replacement, 32.25, 4, 0);
}

void writes_and_conflicts(Module c, Module cpp) {
    Scene scene(0.5);
    const auto self = scene.add_model({1, 0, 0});
    const auto target = scene.add_model({4, 0, 0});
    const auto owner = scene.attach(c, target, {{"require-clean", self}}); // Prior Scene destruction released all mounts.
    const auto batch = scene.attach(cpp, self, {{"target", target, true}});
    const auto conflict = scene.fixed_step();
    CHECK(conflict.rejected == 2 && conflict.writes_committed == 0);
    CHECK(scene.last_result(owner) == DOMIRO_FRAME_WRITE_CONFLICT);
    CHECK(scene.last_result(batch) == DOMIRO_FRAME_WRITE_CONFLICT);
    assert_position(scene, self, 1, 0, 0);
    assert_position(scene, target, 4, 0, 0);
    CHECK(scene.detach(owner));
    CHECK(scene.fixed_step().writes_committed == 2);
    assert_position(scene, self, 4, 0, 1);
    assert_position(scene, target, 14, 0, 0);
    CHECK(scene.remove_model(target));
    const auto replacement = scene.add_model({99, 0, 0});
    CHECK(replacement.slot == target.slot);
    const auto invalid = scene.fixed_step();
    CHECK(invalid.rejected == 1 && invalid.writes_committed == 0);
    CHECK(scene.last_result(batch) == DOMIRO_FRAME_INVALID_HANDLE);
    assert_position(scene, self, 4, 0, 1); // Valid self write was discarded with stale target write.
    assert_position(scene, replacement, 99, 0, 0);

    Scene other(0.5);
    const auto foreign = other.add_model({0, 0, 0});
    CHECK(!scene.position(foreign));
    rejects([&] { scene.attach(c, self, {{"foreign", foreign}}); }, "invalid native frame reference");
    rejects([&] { scene.attach(c, self, {{"same", replacement}, {"same", replacement}}); }, "duplicate");
}

void requested_actions(Module module) {
    Scene scene(0.5);
    const auto self = scene.add_model({0, 0, 0});
    const auto peer = scene.add_model({0, 0, 0});
    auto attach = [&](const char* mode, DomiroFrameHandle h, std::vector<std::string> allow) {
        return scene.attach(module, h, {{mode, h}}, std::move(allow));
    };
    const auto yes = attach("action-okay", self, {"publish"});
    const auto no = attach("action-denied", peer, {"publish"});
    CHECK(scene.fixed_step().rejected == 1 && scene.take_actions().empty());
    CHECK(scene.last_result(no) == DOMIRO_FRAME_ACTION_DENIED);
    assert_position(scene, peer, 0, 0, 0);
    CHECK(scene.detach(no));
    const std::pair<const char*, DomiroFrameResult> rejected[] = {
        {"action-failure", DOMIRO_FRAME_CALLBACK_FAILED}, {"action-capacity", DOMIRO_FRAME_CAPACITY},
        {"action-malformed", DOMIRO_FRAME_INVALID_ARGUMENT}
    };
    for (const auto& [mode, result] : rejected) {
        const auto bad = attach(mode, peer, {"publish"});
        CHECK(scene.fixed_step().rejected == 1 && scene.last_result(bad) == result && scene.take_actions().empty());
        CHECK(scene.detach(bad));
    }
    const auto omitted = attach("action-okay", peer, {});
    CHECK(scene.fixed_step().rejected == 1 && scene.last_result(omitted) == DOMIRO_FRAME_ACTION_DENIED);
    CHECK(scene.take_actions().empty() && scene.detach(omitted));
    CHECK(scene.fixed_step().rejected == 0);
    const auto committed = scene.take_actions();
    CHECK(committed.size() == 4 && committed[1].args.empty());
    const auto& first = committed[0];
    CHECK(first.action == "publish" && first.attachment == yes && first.self.generation == self.generation);
    CHECK(first.args.size() == 4 && first.args[0].key == "nil" &&
          std::holds_alternative<std::nullptr_t>(first.args[0].value) &&
          std::get<bool>(first.args[1].value) && std::get<double>(first.args[2].value) == 2.5 &&
          std::get<std::string>(first.args[3].value) == "sample");
    for (unsigned i = 0; i < 128; ++i) {
        CHECK(scene.can_step() && scene.fixed_step().rejected == 0);
    }
    CHECK(!scene.can_step());
    rejects([&] { scene.fixed_step(); }, "must be drained");
    CHECK(scene.take_actions().size() == 512 && scene.can_step());
    CHECK(scene.fixed_step().rejected == 0 && scene.remove_model(self));
    CHECK(scene.take_actions().empty());
    const auto replacement = scene.add_model({0, 0, 0});
    CHECK(replacement.slot == self.slot && replacement.generation != first.self.generation);
    const auto remount = attach("action-okay", replacement, {"publish"});
    CHECK(scene.fixed_step().rejected == 0);
    const auto fresh = scene.take_actions();
    CHECK(fresh.size() == 4 && fresh[0].attachment == remount && fresh[0].attachment != first.attachment &&
          fresh[0].self.generation == replacement.generation);
}

void property_transactions(Module module, Module legacy) {
    Scene scene(0.5);
    const auto first = scene.add_model({0, 0, 0});
    const auto second = scene.add_model({0, 0, 0});
    const PropertyGrants grants{"sample", {DOMIRO_FRAME_PROPERTY_READ_WRITE,
                                          DOMIRO_FRAME_PROPERTY_WRITE, DOMIRO_FRAME_PROPERTY_READ}};
    auto attach = [&](char mode, DomiroFrameHandle h) {
        return scene.attach(module, h, {{std::string("property-") + mode, h}}, {"publish"}, grants);
    };
    rejects([&] { scene.attach(legacy, first, {{"target", second}}, {}, grants); }, "lacks property ABI");

    double current = 1;
    unsigned reads = 0, committed = 0;
    bool deny = false, throw_read = false;
    scene.set_property_api({
        [&](std::string_view program, uint32_t ordinal, DomiroFramePropertyValue& value) {
            CHECK(program == "sample" && (ordinal == 0 || ordinal == 2));
            ++reads;
            if (throw_read) throw std::runtime_error("host read failure");
            if (ordinal == 0) {
                value.kind = DOMIRO_FRAME_PROPERTY_SCALAR;
                value.value.scalar = current;
            } else {
                value.kind = DOMIRO_FRAME_PROPERTY_VEC4;
                for (unsigned i = 0; i < 4; ++i) value.value.vector[i] = i + 1;
            }
            return true;
        },
        [&](std::string_view program, uint32_t ordinal, const DomiroFramePropertyValue& value) {
            CHECK(program == "sample");
            CHECK((ordinal == 0 && value.kind == DOMIRO_FRAME_PROPERTY_SCALAR && value.value.scalar == current + 1) ||
                  (ordinal == 1 && value.kind == DOMIRO_FRAME_PROPERTY_TEXT));
            return !(deny && ordinal == 1);
        },
        [&](std::string_view program, uint32_t ordinal, const DomiroFramePropertyValue& value) {
            CHECK(program == "sample");
            ++committed;
            if (ordinal == 0) current = value.value.scalar;
            else CHECK(ordinal == 1 && value.value.text.size == DOMIRO_FRAME_MAX_PROPERTY_TEXT_BYTES &&
                       value.value.text.data[0] == 'a' && value.value.text.data[value.value.text.size - 1] == 'a');
        },
    });
    const auto successful = attach('S', first);
    const auto failed = attach('F', second);
    const auto rolled_back = scene.fixed_step();
    CHECK(rolled_back.rejected == 1 && rolled_back.writes_committed == 0 && committed == 0 &&
          current == 1 && scene.take_actions().empty());
    assert_position(scene, first, 0, 0, 0);
    assert_position(scene, second, 0, 0, 0);
    CHECK(scene.detach(failed));
    CHECK(scene.fixed_step().writes_committed == 1 && committed == 2 && current == 2);
    CHECK(scene.take_actions().size() == 1 && scene.detach(successful) && reads == 9);

    const std::pair<char, DomiroFrameResult> failures[] = {
        {'X', DOMIRO_FRAME_INVALID_HANDLE}, {'B', DOMIRO_FRAME_INVALID_HANDLE},
        {'D', DOMIRO_FRAME_DUPLICATE_WRITE}, {'R', DOMIRO_FRAME_PROPERTY_DENIED},
        {'W', DOMIRO_FRAME_PROPERTY_DENIED}, {'O', DOMIRO_FRAME_CAPACITY},
        {'N', DOMIRO_FRAME_INVALID_ARGUMENT}, {'M', DOMIRO_FRAME_INVALID_ARGUMENT},
        {'L', DOMIRO_FRAME_INVALID_ARGUMENT},
    };
    for (const auto& [mode, expected] : failures) {
        const auto bad = attach(mode, second);
        const auto before_reads = reads;
        const auto summary = scene.fixed_step();
        CHECK(summary.rejected == 1 && summary.writes_committed == 0 && scene.last_result(bad) == expected);
        CHECK(reads - before_reads == (mode == 'O' ? DOMIRO_FRAME_MAX_PROPERTY_OPS - 1 : 3));
        CHECK(committed == 2 && current == 2 && scene.take_actions().empty() && scene.detach(bad));
        assert_position(scene, second, 0, 0, 0);
    }
    const auto host = attach('H', second);
    deny = true;
    CHECK(scene.fixed_step().rejected == 1 && scene.last_result(host) == DOMIRO_FRAME_PROPERTY_DENIED);
    throw_read = true;
    CHECK(scene.fixed_step().rejected == 1 && scene.last_result(host) == DOMIRO_FRAME_CALLBACK_FAILED);
    scene.set_property_api({});
    CHECK(scene.fixed_step().rejected == 1 && scene.last_result(host) == DOMIRO_FRAME_PROPERTY_DENIED);
    CHECK(committed == 2 && scene.take_actions().empty());
}

void capability_modules(Module cpp, Module abi3) {
    Scene scene(0.5);
    const auto pet = scene.add_model({0, 0, 0});
    const auto target = scene.add_model({0, 0, 0});
    const PropertyGrants program{"pet", {}};
    const CapabilityGrants cap{{{"main", "", "", ""}}, {}, {"cpp.projected"}, false};
    rejects([&] { scene.attach(abi3, pet, {}, {}, program, cap); }, "lacks capability ABI");
    CapabilityGrants declared_empty;
    declared_empty.declared = true;
    rejects([&] { scene.attach(abi3, pet, {}, {}, program, declared_empty); }, "lacks capability ABI");
    rejects([&] { scene.attach(abi3, pet, {}, {}, program, {}, SelfAccess::read); }, "lacks capability ABI");
    rejects([&] { scene.attach(abi3, {}, {}, {}, program, {}, SelfAccess::none); }, "lacks capability ABI");
    rejects([&] { scene.attach(cpp, pet, {}, {}, program, {}, SelfAccess::none); }, "invalid native frame module");
    rejects([&] { scene.attach(cpp, {}, {{"target", target}}, {}, program, {}, SelfAccess::none); }, "invalid native frame module");
    const auto attachment = scene.attach(cpp, pet, {{"target", target}}, {}, program, cap);
    scene.set_query_api({[](auto, auto, auto, auto, auto, auto point, DomiroFrameProjection& out) {
        if (point.x != 2) return false;
        out = {2, 0, 1, 1};
        return true;
    }, {}});
    scene.set_publish_validator([](auto, const FrameEvent&) { return true; });
    CHECK(scene.fixed_step().rejected == 0);
    const auto published = scene.take_publications();
    CHECK(published.size() == 1 && published[0].event.type == "cpp.projected" && published[0].attachment == attachment);
    CHECK(scene.fixed_step().rejected == 0 && scene.detach(attachment) && scene.take_publications().empty());

    const auto reader = scene.attach(cpp, pet, {{"target", target, true}}, {}, program, cap, SelfAccess::read);
    CHECK(scene.observe_external(pet, DomiroFrameVec3{73, 0, 0}));
    CHECK(!scene.observe_external(target, DomiroFrameVec3{99, 0, 0}));
    CHECK(scene.fixed_step().rejected == 1 && scene.last_result(reader) == DOMIRO_FRAME_READ_ONLY);
    CHECK(scene.take_publications().empty());
    assert_position(scene, pet, 73, 0, 0);
    assert_position(scene, target, 0, 0, 0);
    const auto controller = scene.attach(cpp, {}, {}, {}, {"ctl", {}}, cap, SelfAccess::none);
    CHECK(scene.remove_model(pet) && scene.remove_model(target));
    CHECK(!scene.last_result(reader) && scene.fixed_step().callbacks == 1 && scene.last_result(controller) == DOMIRO_FRAME_OK);
    const auto remains = scene.take_publications();
    CHECK(remains.size() == 1 && remains[0].attachment == controller && remains[0].event.type == "cpp.projected");
}
} // namespace

int main(int argc, char** argv) {
    CHECK(argc == 6);
    const auto c_path = fs::canonical(argv[1]);
    const auto cpp_path = fs::canonical(argv[2]);
    const auto bad_path = fs::canonical(argv[3]);
    const auto cap_path = fs::canonical(argv[4]);
    const auto abi3_path = fs::canonical(argv[5]);
    Scene plain(0.1);
    const auto plain_model = plain.add_model({2, 3, 4});
    CHECK(plain.fixed_step().callbacks == 0);
    assert_position(plain, plain_model, 2, 3, 4);
    unsigned checked = 0;
    const auto denied = [&](const fs::path&, const unsigned char*, std::size_t) { ++checked; return false; };
    rejects([&] { load_module(c_path, {}); }, "requires path and image verification");
    rejects([&] { load_module(c_path.filename(), denied); }, "absolute canonical regular");
    CHECK(checked == 0);
    rejects([&] { load_module(c_path, denied); }, "verification rejected");
    CHECK(checked == 1);
    rejects([&] { load_module(bad_path, expected_fixture(bad_path)); }, "ABI is incompatible");
    const auto c = load_module(c_path, expected_fixture(c_path));
    const auto cpp = load_module(cpp_path, expected_fixture(cpp_path));
    independent_instances(c, cpp);
    writes_and_conflicts(c, cpp);
    requested_actions(c);
    property_transactions(c, cpp);
    const auto abi3 = load_module(abi3_path, expected_fixture(abi3_path));
    property_transactions(abi3, cpp);
    capability_modules(load_module(cap_path, expected_fixture(cap_path)), abi3);
    std::cout << "native frame: loaded C/C++, staged writes, lifecycle and integrity checks passed\n";
}
