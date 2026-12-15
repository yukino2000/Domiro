// SPDX-License-Identifier: MIT
#include "joint_chain.hpp"
#include "local_skeleton.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

namespace {
namespace anim = domiro::animation;
using domiro::dynamics::ChainFrame;
using domiro::dynamics::JointChain;
using domiro::dynamics::JointChainConfig;
using domiro::dynamics::ConeLimit;
using domiro::dynamics::Joint;
using domiro::dynamics::LocalSkeleton;
using domiro::dynamics::Settings;
using domiro::dynamics::Vec3;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void near(double actual, double expected, const char* message, double tolerance = 1e-10) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        std::cerr << message << ": got " << actual << ", expected " << expected << '\n';
        throw std::runtime_error(message);
    }
}

void near(Vec3 actual, Vec3 expected, const char* message, double tolerance = 1e-10) {
    near(actual.x, expected.x, message, tolerance);
    near(actual.y, expected.y, message, tolerance);
    near(actual.z, expected.z, message, tolerance);
}

double distance(Vec3 a, Vec3 b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

Settings stillSettings() {
    Settings result;
    result.gravity = {};
    return result;
}

template<class Error = std::invalid_argument, class F>
void rejects(F run, const char* message) {
    try {
        run();
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error(message);
}

void testFixedStepDamping() {
    const Settings used{0.1, {0, -10, 0}, std::log(2.0) / 0.1, 1};
    LocalSkeleton damped({Joint{}}, used);
    LocalSkeleton undamped({Joint{}}, {used.step_seconds, used.gravity, 0, 1});
    damped.step();
    undamped.step();
    near(damped.positions()[0].y, -0.1, "one tick uses configured gravity and fixed step");
    damped.step();
    undamped.step();
    near(damped.positions()[0].y, -0.25, "damping halves inherited displacement");
    near(undamped.positions()[0].y, -0.3, "undamped displacement accumulates");

    damped.teleport({2, 3, 4});
    damped.step();
    near(damped.positions()[0], {2, 2.65, 4}, "teleport clears preexisting inertia");
    damped.resetToPose({{1, 2, 3}});
    damped.step();
    near(damped.positions()[0], {1, 1.9, 3}, "animated entry pose starts without stale inertia");
}

void testPinsAndReset() {
    LocalSkeleton rig({Joint{-1, {2, 0, 0}}}, stillSettings());
    rig.setPin(0, {5, 0, 0});
    near(rig.positions()[0].x, 2, "pin update is staged");
    rig.step();
    near(rig.positions()[0].x, 5, "pin applied on simulation step");
    rig.setPin(0, {6, 0, 0});
    rig.teleport({10, 0, 0});
    near(rig.positions()[0].x, 15, "teleport translates solved pose");
    rig.step();
    near(rig.positions()[0].x, 16, "teleport translates pending target");
    rig.releasePin(0);
    rig.step();
    near(rig.positions()[0].x, 16, "release does not inherit drag velocity");
    rig.setPin(0, {30, 0, 0});
    rig.resetToPose(rig.positions());
    rig.step();
    near(rig.positions()[0].x, 16, "animated entry clears a pending pin");
    rig.setPin(0, {30, 0, 0});
    rig.resetToRest();
    rig.step();
    near(rig.positions()[0].x, 2, "rest reset clears pin and restores unshifted rest");
}

void testDistanceAndCone() {
    // Deliberately child-first; a collapsed input pose falls back to authored direction.
    LocalSkeleton weighted({{1, {1, 0, 0}, 3}, {-1, {}, 1}}, stillSettings());
    weighted.resetToPose({{}, {}});
    weighted.step();
    near(weighted.positions()[0], {0.75, 0, 0}, "child gets three quarters of length correction");
    near(weighted.positions()[1], {-0.25, 0, 0}, "parent gets one quarter of length correction");

    LocalSkeleton anchored({{-1, {}, 0}, {0, {1, 0, 0}}}, stillSettings());
    anchored.resetToPose({{}, {1e16, 0, 0}});
    anchored.step();
    near(anchored.positions()[1], {1, 0, 0}, "fixed endpoint restores small length from distant pose");
    anchored.setPin(0, {});
    anchored.setPin(1, {3, 0, 0});
    anchored.step();
    near(anchored.positions()[1], {3, 0, 0}, "hard pins take precedence over conflicting lengths");
    anchored.releasePin(1);
    anchored.step();
    near(anchored.positions()[1], {1, 0, 0}, "releasing restores solvability");

    constexpr double angle = 0.4;
    LocalSkeleton cone({{-1, {}, 0}, {0, {0, -2, 0}, 1, ConeLimit{{0, -9, 0}, angle}}},
                       stillSettings());
    cone.resetToPose({{}, {0, 0, 2}});
    cone.step();
    near(cone.positions()[1], {0, -2 * std::cos(angle), 2 * std::sin(angle)}, "cone preserves azimuth and length");
    cone.resetToPose({{}, {0, 2, 0}});
    cone.step();
    const Vec3 antiparallel = cone.positions()[1];
    near(antiparallel.y, -2 * std::cos(angle), "antiparallel projection reaches cone boundary");
    near(distance(antiparallel, {}), 2, "antiparallel projection preserves length");

    LocalSkeleton locked({{-1, {}, 0}, {0, {0, -2, 0}, 1, ConeLimit{{0, -1, 0}, 0}}},
                         stillSettings());
    locked.resetToPose({{}, {1e-12, -2, 0}});
    locked.step();
    near(locked.positions()[1], {0, -2, 0}, "zero-width cone locks direction", 0);
}

void testSecondaryChain() {
    LocalSkeleton chain({{-1, {}, 0}, {0, {0, -1, 0}, 1, ConeLimit{{0, -1, 0}, 0.9}},
                         {1, {0, -2, 0}, 1, ConeLimit{{0, -1, 0}, 0.9}}});
    for (int i = 0; i < 10; ++i) chain.step();
    near(chain.positions()[2], {0, -2, 0}, "gravity-aligned anchored rest remains at rest", 1e-6);
    chain.setPin(0, {0.4, 0, 0.2});
    chain.step();
    const Vec3 tipAfterOne = chain.positions()[2];
    check(tipAfterOne.x > 0 && tipAfterOne.x < 0.4, "tail tip follows anchor with lag");
    check(distance(tipAfterOne, {0, -2, 0}) > 1e-3, "tail tip has measurable secondary motion");
    for (int i = 0; i < 180; ++i) chain.step();
    const auto& pos = chain.positions();
    check(pos[2].x > tipAfterOne.x && pos[2].x > 0.3, "tail settles under moved anchor");
    near(distance(pos[0], pos[1]), 1, "tail root length", 1e-5);
    near(distance(pos[1], pos[2]), 1, "tail tip length", 1e-5);
    chain.releasePin(0);
    chain.step();
    near(pos[0], {0.4, 0, 0.2}, "released fixed-mass anchor holds its final position");
}

void testValidation() {
    const double inf = std::numeric_limits<double>::infinity();
    const double huge = std::numeric_limits<double>::max();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    rejects([] { LocalSkeleton empty({}); }, "empty forest must be rejected");
    rejects([] { LocalSkeleton bad(std::vector<Joint>{{1, {}}}); }, "parent outside forest must be rejected");
    rejects([] { LocalSkeleton bad(std::vector<Joint>{{1, {}}, {0, {1, 0, 0}}}); }, "parent cycle must be rejected");
    rejects([] { LocalSkeleton bad(std::vector<Joint>{{0, {}}}); }, "self-parent must be rejected");
    rejects([] { LocalSkeleton bad(std::vector<Joint>{{-1, {}}, {0, {}}}); }, "zero-length rest edge must be rejected");
    rejects([&] { LocalSkeleton bad(std::vector<Joint>{{-1, {huge, 0, 0}}, {0, {-huge, 0, 0}}}); }, "overflowing rest edge must be rejected");
    rejects([&] { LocalSkeleton bad(std::vector<Joint>{{-1, {nan, 0, 0}}}); }, "nonfinite rest must be rejected");
    rejects([] { LocalSkeleton bad({{-1, {}, -1}}); }, "negative inverse mass must be rejected");
    rejects([] { LocalSkeleton bad({Joint{}}, {0, {}, 0, 1}); }, "zero step must be rejected");
    rejects([&] { LocalSkeleton bad({Joint{}}, {inf, {}, 0, 1}); }, "nonfinite step must be rejected");
    rejects([] { LocalSkeleton bad({Joint{}}, {0.1, {}, -1, 1}); }, "negative damping must be rejected");
    rejects([] { LocalSkeleton bad({Joint{}}, {0.1, {}, 0, 0}); }, "zero iterations must be rejected");
    rejects([] { LocalSkeleton bad({{-1, {}, 1, ConeLimit{}}}); }, "root cone must be rejected");
    rejects([] { LocalSkeleton bad({Joint{}, {0, {1, 0, 0}, 1, ConeLimit{{}, 0.5}}}); }, "zero cone axis must be rejected");
    rejects([] { LocalSkeleton bad({Joint{}, {0, {1, 0, 0}, 1, ConeLimit{{1, 0, 0}, 4}}}); }, "out-of-range cone must be rejected");

    LocalSkeleton rig({Joint{}}, stillSettings());
    rig.setPin(0, {2, 0, 0});
    rejects<std::out_of_range>([&] { rig.setPin(1, {}); }, "bad pin index must be rejected");
    rejects<std::out_of_range>([&] { rig.releasePin(1); }, "bad release index must be rejected");
    rejects([&] { rig.setPin(0, {inf, 0, 0}); }, "nonfinite pin must be rejected");
    rejects([&] { rig.resetToPose({{nan, 0, 0}}); }, "nonfinite pose must be rejected");
    rejects([&] { rig.resetToPose({}); }, "wrong pose count must be rejected");
    rejects([&] { rig.teleport({nan, 0, 0}); }, "nonfinite teleport must be rejected");
    rig.step();
    near(rig.positions()[0].x, 2, "failed mutations preserve pending pin");
    rig.setPin(0, {huge, 0, 0});
    rejects<std::overflow_error>([&] { rig.teleport({huge, 0, 0}); }, "overflowing teleport must fail");
    near(rig.positions()[0].x, 2, "failed teleport preserves solved state");
    rig.step();
    near(rig.positions()[0].x, huge, "failed teleport preserves pending target");

    LocalSkeleton overflow({Joint{}, {-1, {huge, 0, 0}}}, {1, {huge / 2, 0, 0}, 0, 1});
    rejects<std::overflow_error>([&] { overflow.step(); }, "overflowing integration must fail");
    near(overflow.positions()[0].x, 0, "failed integration does not partially advance");
    overflow.setPin(1, {huge, 0, 0});
    overflow.step();
    near(overflow.positions()[0].x, huge / 2, "failed integration does not store hidden inertia");
}

constexpr double spring_step = 1.0 / 120;

Vec3 rotated(anim::Quaternion q, Vec3 v) {
    return anim::Mat4::fromTRS({{}, q}).transformPoint(v);
}

void testSpringStops() {
    const auto skeleton = std::make_shared<anim::Skeleton>(std::vector<anim::Joint>{{}});
    const anim::SkeletonInstance base(skeleton);
    JointChainConfig config;
    config.joints = {0};
    config.tip = Vec3{0, -1, 0};
    config.stiffness = 48;
    config.damping_per_second = 7;
    config.gravity = {};

    const auto stop = [&](bool gradual) {
        JointChain spring(*skeleton, config, spring_step);
        check(spring.writesTip(), "a single joint with an explicit tip writes its rotation");
        auto pose = base.localPose();
        const auto advance = [&](double x) {
            pose = base.localPose();
            spring.compose(base, pose, false, {{x, 0, 0}});
            return rotated(pose[0].rotation, *config.tip);
        };
        advance(0);
        constexpr double velocity = 0.012;
        for (int tick = 1; tick < 90; ++tick) advance(tick * velocity);
        double anchor = 90 * velocity;
        check(advance(anchor).x < -0.1, "moving frame leaves the tip behind its anchor");
        if (gradual) {
            for (int tick = 1; tick <= 100; ++tick) {
                anchor += velocity * (1 - tick / 100.0);
                advance(anchor);
            }
        } else {
            const double start = anchor;
            for (int tick = 1; tick < 50; ++tick) advance(start + tick * velocity);
            anchor = start + 49.5 * velocity;
            advance(anchor);
        }
        near(anchor, 139.5 * velocity, "both stop profiles travel the same distance");
        double peak = 0;
        for (int tick = 0; tick < 500; ++tick) {
            const Vec3 tip = advance(anchor);
            if (tick < 100) peak = std::max(peak, tip.x);
            near(distance(tip, {}), 1, "rotations preserve tip length");
        }
        check(spring.sleeping(), "stopped spring sleeps after the tail settles");
        near(advance(anchor), *config.tip, "stiffness restores the unforced tip", 0.001);
        const Vec3 wake_tip = advance(anchor - 0.2);
        check(!spring.sleeping() && wake_tip.x > 0.1, "a translated anchor wakes the cached tail without reseeding it");
        pose = base.localPose();
        spring.compose(base, pose, true, {{anchor + 50, 0, 0}});
        near(rotated(pose[0].rotation, *config.tip), *config.tip, "a frame discontinuity leaves animation unchanged");
        near(advance(anchor + 50), *config.tip, "a discontinuity clears preexisting inertia");
        return peak;
    };
    const double abrupt = stop(false);
    const double gradual = stop(true);
    check(abrupt > gradual + 0.02, "an abrupt stop overshoots more than a gradual stop");
}

void testSpringTurningAndTwist() {
    const auto skeleton = std::make_shared<anim::Skeleton>(std::vector<anim::Joint>{{}});
    anim::SkeletonInstance base(skeleton);
    JointChainConfig config;
    config.joints = {0};
    config.tip = Vec3{1, 0, 0};
    config.stiffness = 48;
    config.damping_per_second = 9;
    config.gravity = {};
    JointChain spring(*skeleton, config, spring_step);
    auto pose = base.localPose();
    for (int tick = 0; tick < 64; ++tick) spring.compose(base, pose, false);
    check(spring.sleeping(), "a still pose can sleep without movement");

    const ChainFrame half_turn{{}, {0, 0, 1, 0}};
    spring.compose(base, pose, false, half_turn);
    check(!spring.sleeping() && rotated(pose[0].rotation, *config.tip).x < -0.99,
          "a frame turn wakes a stationary anchor and the tip initially holds its world orientation");
    for (int tick = 0; tick < 640; ++tick) spring.compose(base, pose, false, half_turn);
    check(spring.sleeping(), "the spring settles after a frame turn");
    near(rotated(pose[0].rotation, *config.tip), *config.tip, "stiffness recovers even from a half-turn", 0.001);

    const auto cached = pose[0].rotation;
    pose = base.localPose();
    spring.compose(base, pose, false, {{}, {0, 0, -1, 0}});
    check(spring.sleeping(), "the opposite sign of the same frame orientation does not wake the tail");
    near(rotated(pose[0].rotation, {0, 1, 0}), rotated(cached, {0, 1, 0}), "sleep reapplies the cached pose", 0);

    pose = base.localPose();
    pose[0].rotation = {std::sin(0.3), 0, 0, std::cos(0.3)};
    base.setLocalPose(pose);
    spring.compose(base, pose, false, half_turn);
    check(!spring.sleeping(), "a sampled twist wakes the tail even if its positional target is unchanged");
    near(rotated(pose[0].rotation, {0, 1, 0}).z, std::sin(0.6), "compose preserves a sampled axial twist", 0.001);

    config.gravity = {0, -9.81, 0};
    config.tip = Vec3{0, 0, 1};
    JointChain falling(*skeleton, config, spring_step);
    base.resetToRest();
    pose = base.localPose();
    const ChainFrame quarter_turn{{}, {0, 0, std::sqrt(0.5), std::sqrt(0.5)}};
    falling.compose(base, pose, false, quarter_turn);
    const Vec3 tip = rotated(pose[0].rotation, *config.tip);
    check(tip.x < -0.0005, "gravity stays world-down when the frame turns");
    near(tip.y, 0, "world-down is rig-left in the quarter-turned frame");
}

void testSpringLengthsAndLimits() {
    const auto skeleton = std::make_shared<anim::Skeleton>(
        std::vector<anim::Joint>{{}, {0, {{0, -1.25, 0}}}});
    const anim::SkeletonInstance base(skeleton);
    anim::SkeletonInstance rendered(skeleton);
    JointChainConfig config;
    config.joints = {0, 1};
    config.gravity = {24, 0, 0};
    config.stiffness = 25;
    config.swing_radians = 0.2;
    JointChain legacy(*skeleton, config, spring_step);
    check(!legacy.writesTip(), "a chain without a tip leaves its final joint as an endpoint marker");
    config.tip = Vec3{0, 0, -0.75};
    JointChain spring(*skeleton, config, spring_step);
    auto pose = base.localPose();
    for (int tick = 0; tick < 200; ++tick) {
        spring.compose(base, pose, false);
        rendered.setLocalPose(pose);
        const auto& global = rendered.jointGlobals();
        const Vec3 root = global[0].transformPoint({});
        const Vec3 child = global[1].transformPoint({});
        const Vec3 tip = global[1].transformPoint(*config.tip);
        near(root, {}, "passive swing cannot translate the chain root");
        near(distance(root, child), 1.25, "true segment retains its local length");
        near(distance(child, tip), 0.75, "terminal segment retains its local length");
        check((root.y - child.y) / 1.25 >= std::cos(config.swing_radians) - 1e-10, "first edge stays inside its cone");
        check((child.z - tip.z) / 0.75 >= std::cos(config.swing_radians) - 1e-10, "tip stays inside its cone");
        if (tick == 199) check(child.x > 0.05 && tip.x - child.x > 0.05, "both edges visibly respond to gravity");
    }
}

void testSpringUnitScalesAndValidation() {
    std::vector<anim::Joint> rest{{-1, {{}, {}, {1.0001, 0.9999, 1}}},
                                 {0, {{0, 2, 0}, {}, {0.9999, 1.0001, 1}}}};
    const auto skeleton = std::make_shared<anim::Skeleton>(rest);
    anim::SkeletonInstance base(skeleton);
    JointChainConfig config;
    config.joints = {1};
    config.gravity = {};
    rejects([&] { JointChain bad(*skeleton, config, spring_step); }, "a single joint needs an explicit tip");
    for (double length : {0.0, 0.999e-6, 10001.0, std::numeric_limits<double>::infinity()}) {
        config.tip = Vec3{0, -length, 0};
        rejects([&] { JointChain bad(*skeleton, config, spring_step); }, "invalid local tip lengths are rejected");
    }
    config.tip = Vec3{0, -1, 0};
    for (double stiffness : {-1.0, 10001.0, std::numeric_limits<double>::quiet_NaN()}) {
        config.stiffness = stiffness;
        rejects([&] { JointChain bad(*skeleton, config, spring_step); }, "invalid stiffness is rejected");
    }
    config.stiffness = 0;
    JointChain spring(*skeleton, config, spring_step);
    auto pose = base.localPose();
    spring.compose(base, pose, false);
    spring.compose(base, pose, false, {{0.25, 0, 0}});
    check(rotated(pose[1].rotation, *config.tip).x < -0.2, "near-unit bind and runtime scales admit frame inertia");
    near(pose[0].scale, rest[0].rest.scale, "ancestor scale remains untouched", 0);
    near(pose[1].scale, rest[1].rest.scale, "selected joint scale remains untouched", 0);
    near(pose[1].translation, rest[1].rest.translation, "selected joint translation remains untouched", 0);

    for (std::size_t joint = 0; joint < rest.size(); ++joint) {
        base.resetToRest();
        pose = base.localPose();
        pose[joint].scale.x = 1.0002;
        base.setLocalPose(pose);
        spring.compose(base, pose, false, {{0.5, 0, 0}});
        near(rotated(pose[1].rotation, *config.tip), *config.tip, "an out-of-tolerance animated scale bypasses the spring");
        base.resetToRest();
        pose = base.localPose();
        spring.compose(base, pose, false, {{0.5, 0, 0}});
        near(rotated(pose[1].rotation, *config.tip), *config.tip, "a valid scale resumes without stale inertia");

        auto invalid = rest;
        invalid[joint].rest.scale.y = 0.9998;
        const anim::Skeleton invalid_bind(invalid);
        rejects([&] { JointChain bad(invalid_bind, config, spring_step); }, "non-unit bind joint or ancestor is rejected");
    }
}

// Numerical smoke scenario: same model, two joint grabs to the same target.
// The branched geometry tests propagation up the arm and into another limb.
struct GrabTrace {
    Vec3 torso, elbow, hand, foot, released_site;
};

GrabTrace runGrab(std::size_t site) {
    const Settings settings{1.0 / 120, {0, -9.81, 0}, 7, 32};
    LocalSkeleton rig({{-1, {0, 0, 0}, 0.5}, {0, {-1, 0, 0}}, {1, {-2, 0, 0}},
                       {0, {0, -1, 0}}, {3, {0, -2, 0}}}, settings);
    const auto& pos = rig.positions();
    const Vec3 start = pos[site];
    constexpr Vec3 target{1, 2, 0.5};
    for (int tick = 1; tick <= 30; ++tick) {
        const double t = tick / 30.0;
        rig.setPin(site, {start.x + (target.x - start.x) * t,
                          start.y + (target.y - start.y) * t,
                          start.z + (target.z - start.z) * t});
        rig.step();
    }
    for (int tick = 0; tick < 180; ++tick) rig.step();
    near(pos[site], target, "selected joint lands exactly at pointer target");
    near(distance(pos[0], pos[1]), 1, "upper arm length", 1e-4);
    near(distance(pos[1], pos[2]), 1, "lower arm length", 1e-4);
    near(distance(pos[0], pos[3]), 1, "torso-to-hip length", 1e-4);
    near(distance(pos[3], pos[4]), 1, "leg length", 1e-4);
    GrabTrace result{pos[0], pos[1], pos[2], pos[4], {}};
    rig.releasePin(site);
    for (int tick = 0; tick < 12; ++tick) rig.step();
    check(pos[site].y < target.y - 0.015, "the former grab site falls after release");
    result.released_site = pos[site];
    return result;
}

void print(Vec3 p) { std::cout << '(' << p.x << ", " << p.y << ", " << p.z << ')'; }

void printGrab(const char* name, const GrabTrace& trace) {
    std::cout << name << ": torso=";
    print(trace.torso);
    std::cout << " elbow=";
    print(trace.elbow);
    std::cout << " hand=";
    print(trace.hand);
    std::cout << " foot=";
    print(trace.foot);
    std::cout << "; released_site=";
    print(trace.released_site);
    std::cout << '\n';
}

void testAndShowGrabs() {
    const auto torsoGrab = runGrab(0);
    const auto handGrab = runGrab(2);
    check(torsoGrab.hand.y < torsoGrab.torso.y - 1, "limb hangs from pinned torso");
    check(handGrab.elbow.y < handGrab.hand.y - 0.4, "elbow hangs from pinned hand");
    check(handGrab.torso.y < handGrab.elbow.y - 0.4, "pinned hand transmits load to torso through elbow");
    check(handGrab.foot.y < torsoGrab.foot.y - 1, "distinct grab site changes the other branch too");
    const auto repeated = runGrab(2);
    near(repeated.torso, handGrab.torso, "same fixed input sequence reproduces torso", 0);
    near(repeated.released_site, handGrab.released_site, "same fixed input sequence reproduces release", 0);
    std::cout << std::fixed << std::setprecision(5);
    std::cout << "rest: torso=(0, 0, 0), elbow=(-1, 0, 0), hand=(-2, 0, 0), foot=(0, -2, 0)\n";
    printGrab("torso grab", torsoGrab);
    printGrab("hand grab ", handGrab);
}

} // namespace

int main() {
    try {
        testFixedStepDamping();
        testPinsAndReset();
        testDistanceAndCone();
        testSecondaryChain();
        testValidation();
        testSpringStops();
        testSpringTurningAndTwist();
        testSpringLengthsAndLimits();
        testSpringUnitScalesAndValidation();
        testAndShowGrabs();
        std::cout << "local skeleton tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "local skeleton test failed: " << error.what() << '\n';
        return 1;
    }
}
