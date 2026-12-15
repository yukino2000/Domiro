// SPDX-License-Identifier: MIT
#include "animated_rig.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
namespace a = domiro::animation;
namespace d = domiro::dynamics;
using a::Quaternion;
using a::TRS;
using a::Vec3;

constexpr double pi = 3.14159265358979323846;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void near(double actual, double expected, const char* message, double epsilon = 1e-8) {
    if (!(std::abs(actual - expected) <= epsilon)) {
        std::cerr << message << ": got " << actual << ", expected " << expected << '\n';
        throw std::runtime_error(message);
    }
}
void near(Vec3 actual, Vec3 expected, const char* message, double epsilon = 1e-8) {
    near(actual.x, expected.x, message, epsilon);
    near(actual.y, expected.y, message, epsilon);
    near(actual.z, expected.z, message, epsilon);
}
Quaternion fromVector(Vec3 radians) {
    const double l = std::hypot(radians.x, radians.y, radians.z);
    if (l == 0) return {};
    const double s = std::sin(l / 2) / l;
    return {radians.x * s, radians.y * s, radians.z * s, std::cos(l / 2)};
}
Vec3 rotationVector(Quaternion q) {
    const double l = std::hypot(q.x, q.y, q.z);
    if (l == 0) return {};
    const double sign = q.w < 0 ? -1 : 1;
    const double s = sign * 2 * std::atan2(l, std::abs(q.w)) / l;
    return {q.x * s, q.y * s, q.z * s};
}
Vec3 worldPoint(TRS t, Vec3 point) { return a::Mat4::fromTRS(t).transformPoint(point); }
d::Settings settings() { return {0.01, {}, 0, 128}; }

template<class Run>
void rejects(Run run, const char* message) {
    try { run(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error(message);
}

void testMassAndInertia() {
    d::JointLimits slide;
    slide.linear[0] = d::Interval{};
    d::RigidRig pair({{1}, {3}}, {{0, 1, {}, {}, slide}}, settings());
    pair.reset({{{-1, 2, 0}}, {{3, 2, 0}}});
    pair.step();
    near(pair.pose(0).translation, {2, 2, 0}, "lighter body moves three quarters");
    near(pair.pose(1).translation, {2, 2, 0}, "heavier body moves one quarter");

    d::JointLimits twist;
    twist.angular[0] = d::Interval{-0.2, 0.2};
    d::RigidRig rotPair({{1, {1, 2, 2}}, {1, {3, 2, 2}}}, {{0, 1, {}, {}, twist}}, settings());
    rotPair.reset({{}, {{}, fromVector({0.8, 0, 0})}});
    rotPair.step();
    near(rotationVector(rotPair.pose(0).rotation).x, 0.45, "angular row weights light inertia more");
    near(rotationVector(rotPair.pose(1).rotation).x, 0.65, "relative twist stops at high limit");

    d::RigidRig inertial({{2, {2, 4, 8}}}, {}, settings());
    inertial.reset({{{}, fromVector({0, 0, pi / 2})}});
    inertial.applyImpulse(0, {2, 0, 0});
    inertial.applyAngularImpulse(0, {4, 0, 0});
    inertial.step();
    near(inertial.pose(0).translation.x, 0.01, "linear impulse uses mass");
    const auto tip = worldPoint(inertial.pose(0), {1, 0, 0});
    near(tip, {0.01, std::cos(0.01), std::sin(0.01)}, "world X torque uses rotated body Y inertia");

    d::RigidRig grasped({{}}, {}, settings());
    grasped.setGrab(0, {1, 0, 0}, {1, 0.5, 0});
    grasped.step();
    near(worldPoint(grasped.pose(0), {1, 0, 0}), {1, 0.5, 0}, "grab constrains off-center point");
    check(rotationVector(grasped.pose(0).rotation).z > 0.1, "off-center grab rotates body");
    grasped.releaseGrab(0);
    grasped.step();
    check(worldPoint(grasped.pose(0), {1, 0, 0}).y > 0.6, "releasing off-center pin allows departure");
}

void testHinge() {
    TRS parent{{3, 0, 0}, fromVector({0, 0, pi / 2})};
    const d::RigidJoint joint{0, 1, {{1, 0, 0}}, {{0.2, 0, 0}}, d::JointLimits::hinge({-0.3, 0.6})};
    d::RigidRig rig({{0}, {}}, {joint}, settings());
    for (double impulse : {-150.0, 150.0}) {
        rig.reset({parent, {{3, 0.8, 0}, parent.rotation}});
        rig.applyAngularImpulse(1, {0, impulse, 0}); // world Y is parent local X
        rig.step();
        near(worldPoint(rig.pose(1), joint.child_anchor.translation), {3, 1, 0}, "hinge anchors coincide in world");
        const double expected = impulse < 0 ? -0.3 : 0.6;
        const auto o = rig.pose(1).translation;
        near(worldPoint(rig.pose(1), {1, 0, 0}), {o.x, o.y + 1, o.z}, "hinge keeps axes aligned");
        near(worldPoint(rig.pose(1), {0, 1, 0}), {o.x - std::cos(expected), o.y, o.z + std::sin(expected)},
             "parent-frame signed hinge clamps both limits");
    }
}

void testSwingTwistAndSixRows() {
    d::RigidRig cone({{0}, {}}, {{0, 1, {}, {}, d::JointLimits::swingTwist(0.35, {-0.15, 0.2})}}, settings());
    for (double direction : {-1.0, 1.0}) {
        const double s = std::sin(0.45), c = std::cos(0.45); // Swing 0.9 around Z.
        const double x = std::sin(direction * 0.35), w = std::cos(0.35); // Twist ±0.7 around X.
        cone.reset({{}, {{}, {c * x, s * x, s * w, c * w}}}); // Qz * Qx.
        cone.step();
        const auto q = cone.pose(1).rotation;
        const double swing = std::acos(std::clamp(worldPoint(cone.pose(1), {1, 0, 0}).x, -1.0, 1.0));
        const double twist = 2 * std::atan2(q.w < 0 ? -q.x : q.x, std::abs(q.w));
        check(swing > 0.1 && swing <= 0.35000001, "cone allows bounded swing but does not weld");
        near(twist, direction < 0 ? -0.15 : 0.2, "cone constrains twist independent of swing");
    }
    cone.reset({{}, {{}, {0, 1, 0, 0}}});
    cone.step();
    check(worldPoint(cone.pose(1), {1, 0, 0}).x >= std::cos(0.35000001), "antiparallel swing resolves");

    d::JointLimits six;
    six.linear = {d::Interval{-0.3, 0.2}, d::Interval{-0.1, 0.4}, d::Interval{0.5, 0.5}};
    six.angular = {d::Interval{-0.2, 0.18}, d::Interval{-0.25, 0.1}, d::Interval{-0.05, 0.15}};
    d::RigidRig rig({{0}, {}}, {{0, 1, {}, {}, six}}, settings());
    for (double sign : {-1.0, 1.0}) {
        rig.reset({{}, {{sign, -sign, 2}, fromVector({0.65 * sign, -0.5 * sign, 0.4 * sign})}});
        rig.step();
        const auto p = rig.pose(1).translation;
        near(p, sign < 0 ? Vec3{-0.3, 0.4, 0.5} : Vec3{0.2, -0.1, 0.5}, "six rows clamp independent linear coordinates");
        const auto r = rotationVector(rig.pose(1).rotation);
        const double v[]{r.x, r.y, r.z};
        for (std::size_t k = 0; k < 3; ++k) {
            const auto lim = *six.angular[k];
            check(v[k] >= lim.lower - 1e-8 && v[k] <= lim.upper + 1e-8, "combined angular XYZ row bounded");
        }
    }
    for (std::size_t i = 0; i < 3; ++i) {
        Vec3 r{};
        if (i == 0) r.x = -0.8;
        if (i == 1) r.y = -0.8;
        if (i == 2) r.z = -0.8;
        rig.reset({{}, {{}, fromVector(r)}});
        rig.step();
        const auto p = rotationVector(rig.pose(1).rotation);
        const double v[]{p.x, p.y, p.z};
        near(v[i], six.angular[i]->lower, "each angular XYZ row individually projects to its own limit");
    }
}

void testAnimatedSkinFixture() {
    // Deliberately child-first hierarchy: arm 0, unbound ornament 1, animated root 2.
    const auto skeleton = std::make_shared<a::Skeleton>(std::vector<a::Joint>{
        {2, {{1, 0, 0}}}, {0, {{0, 0, 0.5}, {}, {2, 1, 1}}}, {-1, {}}});
    const a::AnimationClip clip(skeleton, 1, {
        {0, {}, {{0, {}}, {0.25, {}}, {1, fromVector({0, 0, -0.6})}}, {}},
        {2, {{0, {}}, {1, {1, 0, 0}}}, {}, {}}});
    a::SkeletonInstance sampled(skeleton), rendered(skeleton);
    const a::SkinBinding skin(skeleton, {}, {a::Mat4::fromTRS({{-1, 0, 0}}), {}, {}},
                             {{{2, 0, 0}, {{0, 1}}}});
    std::vector<a::Mat4> palette;
    std::vector<Vec3> vertices;
    const auto skinPoint = [&] {
        skin.evaluate(rendered, {}, palette, vertices);
        return vertices[0];
    };

    const Quaternion zHinge = fromVector({0, -pi / 2, 0}); // Local X points along model Z.
    const d::RigidJoint hinge{0, 1, {{1, 0, 0}, zHinge}, {{0, -0.25, 0}, zHinge},
                              d::JointLimits::hinge({-0.8, 0.8})};
    const d::Settings step{0.01, {}, 10, 128};
    d::AnimatedRig bridge(skeleton, d::RigidRig({{0}, {}}, {hinge}, step),
                          {d::RigBinding{1, {{0, 0.25, 0}}}, std::nullopt, d::RigBinding{0}});
    sampled.sample(clip, 0.25);
    rendered.setLocalPose(sampled.localPose());
    const auto entry_skin = skinPoint();
    bridge.begin(rendered);
    rendered.setLocalPose(bridge.pose());
    near(skinPoint(), entry_skin, "animated entry preserves pre-grab skinned vertex");
    near(bridge.rig().pose(1).translation, {1.25, 0.25, 0}, "body offset seeded from current animated pose");

    const Vec3 target{1.4 + std::cos(0.45), std::sin(0.45), 0};
    sampled.sample(clip, 0.4);
    bridge.rig().setGrab(1, {1, -0.25, 0}, target);
    for (int i = 0; i < 60; ++i) bridge.advance(sampled);
    rendered.setLocalPose(bridge.pose());
    const Vec3 grabbed_skin = skinPoint();
    near(grabbed_skin, target, "clip -> rig -> pose -> skin moves actual vertex to grab target", 1e-6);
    near(bridge.rig().pose(0).translation.x, 0.4, "kinematic anchor follows latest animation");
    near(sampled.localPose()[0].rotation.z, std::sin(-0.12 / 2), "physics does not feed back into sampled clip");
    near(rendered.localPose()[1].scale, {2, 1, 1}, "unbound nonunit-scale ornament is untouched");

    bridge.returnToAnimation(2 * step.step_seconds);
    rendered.setLocalPose(bridge.pose());
    near(skinPoint(), grabbed_skin, "return command itself does not snap visible geometry");
    sampled.sample(clip, 0.65);
    bridge.advance(sampled);
    rendered.setLocalPose(bridge.pose());
    const double return_mid = rotationVector(rendered.localPose()[0].rotation).z;
    near(return_mid, (0.45 - 0.32) * 0.5, "return blends solved swing to fresh animation, not stale sample", 1e-6);
    sampled.sample(clip, 1);
    bridge.advance(sampled);
    rendered.setLocalPose(bridge.pose());
    const Vec3 returned_skin = skinPoint();
    near(returned_skin, {2 + std::cos(0.6), -std::sin(0.6), 0}, "full return agrees with newest animation and skin");
    check(bridge.mode() == d::AnimatedRig::Mode::Animation, "hands ownership to animation on final tick");
    std::cout << std::fixed << std::setprecision(5)
              << "clip/rig/skin vertex X,Y: entry " << entry_skin.x << ',' << entry_skin.y
              << " -> held " << grabbed_skin.x << ',' << grabbed_skin.y
              << " -> released " << returned_skin.x << ',' << returned_skin.y << '\n';
}

void testValidation() {
    rejects([] { d::RigidRig bad({{1, {0, 1, 1}}}, {}); }, "zero inertia must fail");
    rejects([] { d::RigidRig bad({{-1}}, {}); }, "negative mass must fail");
    rejects([] { d::RigidRig bad({{}}, {{0, 0}}); }, "self constraint must fail");
    rejects([] {
        d::RigidRig bad({{}, {}}, {{0, 1, {}, {}, d::JointLimits::hinge({0.5, 0.2})}});
    }, "reversed hinge range must fail");
    d::RigidRig rig({{}}, {});
    rejects([&] { rig.reset({{{}, {}, {2, 1, 1}}}); }, "rigid poses reject nonunit scale");
    rejects([&] { rig.reset({{{}, {0, 0, 0, 0}}}); }, "rigid poses reject zero quaternion");
    rejects([&] { rig.setGrab(0, {}, {0, std::numeric_limits<double>::infinity(), 0}); }, "invalid grab must fail");
}
} // namespace

int main() {
    try {
        testMassAndInertia();
        testHinge();
        testSwingTwistAndSixRows();
        testAnimatedSkinFixture();
        testValidation();
        std::cout << "rig joints tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "rig joints test failed: " << error.what() << '\n';
        return 1;
    }
}
