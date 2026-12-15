// SPDX-License-Identifier: MIT
#include "skeleton_animation.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace domiro::animation;

void expectVec(Vec3 actual, Vec3 expected, const char* label) {
    constexpr double tolerance = 1e-9;
    if (!(std::abs(actual.x - expected.x) < tolerance &&
          std::abs(actual.y - expected.y) < tolerance &&
          std::abs(actual.z - expected.z) < tolerance)) {
        throw std::runtime_error(std::string(label) + ": got (" + std::to_string(actual.x) + ", " +
                                 std::to_string(actual.y) + ", " + std::to_string(actual.z) + ")");
    }
}

template<class F>
void expectInvalid(F f, const char* label) {
    try {
        f();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error(std::string(label) + ": expected std::invalid_argument");
}

void testOffsetBindAndBlend() {
    // Child comes first in the asset. Both the root joint and the rig-to-model
    // transform have offsets; the latter additionally rotates the axes by +90 Z.
    const auto rig = std::make_shared<Skeleton>(std::vector<Joint>{{1, {{2, 0, 0}}},
                                                                  {-1, {{3, -2, 0}}}});
    const Mat4 model_from_rig{{0, -1, 0, 10,
                              1,  0, 0, 20,
                              0,  0, 1,  1,
                              0,  0, 0,  1}};
    const Mat4 child_inverse{{ 0, 1, 0, -25,
                               -1, 0, 0,  12,
                                0, 0, 1,  -1,
                                0, 0, 0,   1}};
    const Mat4 root_inverse{{ 0, 1, 0, -23,
                              -1, 0, 0,  12,
                               0, 0, 1,  -1,
                               0, 0, 0,   1}};
    const SkinBinding binding(rig, model_from_rig, {child_inverse, root_inverse},
                              {{{12, 27, 1}, {{0, 3}, {1, 1}}}, {{1, 2, 3}, {}}},
                              {{{{0, 2, 0}, {0, 0, 2}}}});
    const AnimationClip spin(rig, 2, {{0, {}, {{0, {}}, {2, {0, 0, 2, 0}}}, {}}});
    const AnimationClip rest(rig, 0, {});
    SkeletonInstance active(rig), idle(rig);
    std::vector<Mat4> active_palette, idle_palette;
    std::vector<Vec3> active_positions, idle_positions;

    binding.evaluate(active, {0}, active_palette, active_positions);
    expectVec(active_positions.at(0), {12, 27, 1}, "offset bind leaves base point unchanged");
    expectVec(active.jointGlobals().at(0).transformPoint({}), {5, -2, 0}, "child rig-space origin");

    active.sample(spin, 1);
    binding.evaluate(active, {0}, active_palette, active_positions);
    expectVec(active_palette.at(0).transformPoint({12, 25, 1}), {12, 25, 1}, "child keeps joint pivot");
    expectVec(active_palette.at(0).transformPoint({12, 27, 1}), {10, 25, 1}, "child arc in model space");
    expectVec(active_positions.at(0), {10.5, 25.5, 1}, "normalized 3:1 child/root skin blend");

    binding.evaluate(active, {0.5}, active_palette, active_positions);
    expectVec(active_positions.at(0), {9.75, 25.75, 1}, "morph rotates with skin instead of adding afterward");
    expectVec(active_positions.at(1), {1, 2, 4}, "morphed unweighted vertex");
    binding.evaluate(idle, {-1}, idle_palette, idle_positions);
    expectVec(idle_positions.at(0), {12, 25, 1}, "sharing a rig and binding does not share current poses");
    expectVec(idle_positions.at(1), {1, 2, 1}, "negative morph weight is not clamped");
    expectVec(active_positions.at(0), {9.75, 25.75, 1}, "second evaluation preserves first instance outputs");

    active.sampleBlend(rest, 0, spin, 2, 0.5);
    binding.evaluate(active, {0}, active_palette, active_positions);
    expectVec(active_positions.at(0), {10.5, 25.5, 1}, "blend two clips in joint-local space");

    auto overridden = idle.localPose();
    overridden.at(1).translation = {5, -2, 0};
    active.setLocalPose(overridden);
    binding.evaluate(active, {0}, active_palette, active_positions);
    expectVec(active_positions.at(0), {12, 29, 1}, "root translation propagates through child and rig axes");
    active.resetToRest();
    binding.evaluate(active, {0}, active_palette, active_positions);
    expectVec(active_positions.at(0), {12, 27, 1}, "reset restores bind pose");
}

void testTimelineAndTRS() {
    const auto rig = std::make_shared<Skeleton>(std::vector<Joint>{{-1, {{9, 8, 7}}}});
    const double sin60 = std::sqrt(3.0) / 2;
    const AnimationClip clip(rig, 4, {{0, {{1, {1, 6, 8}}, {3, {5, 6, 8}}},
                                       {{1, {}}, {3, {0, -sin60, 0, -0.5}}},
                                       {{1, {1, 1, 1}}, {3, {3, 1, 1}}}}});
    SkeletonInstance instance(rig);
    instance.sample(clip, -2, Playback::Loop);
    expectVec(instance.jointGlobals().at(0).transformPoint({1, 0, 0}),
              {4, 6, 8 - std::sqrt(3.0)}, "negative loop; shortest arc; scale then rotation then translation");
    instance.sample(clip, 4, Playback::Loop);
    expectVec(instance.localPose().at(0).translation, {1, 6, 8}, "loop endpoint wraps before first key");
    instance.sample(clip, 99);
    expectVec(instance.localPose().at(0).translation, {5, 6, 8}, "clamp to last key");
    instance.sample(clip, -99);
    expectVec(instance.localPose().at(0).translation, {1, 6, 8}, "clamp to first key");
    const AnimationClip still(rig, 0, {{0, {}, {}, {{0, {2, 1, 1}}}}});
    instance.sample(still, 100, Playback::Loop);
    expectVec(instance.jointGlobals().at(0).transformPoint({1, 0, 0}), {11, 8, 7},
              "zero-duration sample preserves unkeyed channels");
    const double huge = std::numeric_limits<double>::max();
    const auto mat = Mat4::fromTRS({{}, {0, huge, 0, huge}, {1, 1, 1}});
    expectVec(mat.transformPoint({1, 0, 0}), {0, 0, -1}, "normalizes finite large quaternion");
}

void testDisjointJointInterpolation() {
    const auto rig = std::make_shared<Skeleton>(std::vector<Joint>{{-1, {}}, {0, {{4, 5, 6}}}});
    const Vec3 zero{};
    const Quaternion zero4{0, 0, 0, 0};
    JointTrack root{0,
        {{0.25, {1, 2, 3}}, {1.25, {4, 5, 6}}, {4.5, {7, 8, 9}}},
        {{1, {}}, {3, {0.8, 0, 0, -0.6}}},
        {{0.5, {1, 1, 1}}, {4.5, {3, 1, 1}}}};
    root.translationInterpolation.mode = JointInterpolation::Step;
    root.rotationInterpolation = {JointInterpolation::CubicSpline,
        {{zero4, {1, 0, 0, 0}}, {{-1, 0, 0, 0}, zero4}}};
    JointTrack child{1, {}, {}, {{2, {1, 1, 1}}, {6, {5, 1, 1}}}};
    child.scaleInterpolation = {JointInterpolation::CubicSpline, {{zero, {4, 0, 0}}, {{2, 0, 0}, zero}}};
    const AnimationClip clip(rig, 8, {root, child});
    SkeletonInstance pose(rig);
    pose.sample(clip, std::nextafter(1.25, 0.0));
    expectVec(pose.localPose()[0].translation, {1, 2, 3}, "step holds until the exact authored key");
    pose.sample(clip, 1.25);
    expectVec(pose.localPose()[0].translation, {4, 5, 6}, "step selects the exact authored key");
    pose.sample(clip, 2);
    const auto& sampled = pose.localPose()[0];
    expectVec(sampled.scale, {1.75, 1, 1}, "linear scale retains its own time domain");
    expectVec(Mat4::fromTRS({{}, sampled.rotation}).transformPoint({0, 1, 0}),
              {0, -77.0/85, 36.0/85}, "cubic rotation retains signs and uses component derivatives");
    const auto [x, y, z, w] = sampled.rotation;
    if (std::abs(x*x + y*y + z*z + w*w - 1) > 1e-12) throw std::runtime_error("cubic rotation not normalized");
    pose.sample(clip, 4);
    expectVec(pose.localPose()[1].scale, {4, 1, 1}, "cubic scale uses outgoing and incoming tangents times segment duration");
    expectVec(pose.localPose()[1].translation, {4, 5, 6}, "unkeyed path retains joint rest");
    pose.sample(clip, 7);
    expectVec(pose.localPose()[0].translation, {7, 8, 9}, "after last step: hold");
    expectVec(pose.localPose()[1].scale, {5, 1, 1}, "after last cubic key: hold");
    pose.sample(clip, 8, Playback::Loop);
    expectVec(pose.localPose()[0].translation, {1, 2, 3}, "wrap holds the first step before its key");
    expectVec(pose.localPose()[1].scale, {1, 1, 1}, "wrap holds the first cubic key");

    child.scaleInterpolation.tangents[0].out.x = std::numeric_limits<double>::infinity();
    expectInvalid([&] { AnimationClip(rig, 8, {child}); }, "non-finite cubic tangent");
    child.scaleInterpolation.mode = JointInterpolation::Step;
    expectInvalid([&] { AnimationClip(rig, 8, {child}); }, "step with cubic tangent data");
}

void testSkinnedNormals() {
    const auto rig = std::make_shared<Skeleton>(std::vector<Joint>(65));
    SkeletonInstance pose(rig);
    auto local = pose.localPose();
    local[0].scale = {-2,2,1};
    local[1].scale = {1,4,3};
    local[64].scale = {1e-250,2e-250,3e-250};
    pose.setLocalPose(local);
    const Vec3 n{1,1,0};
    const SkinBinding skin(rig, {}, std::vector<Mat4>(65), {
        {{},{{0,1}},n}, {{},{{64,1}},n}, {{},{{0,1}},n},
        {{},{{0,7},{1,7},{64,0}},n}, {{},{{0,1},{1,2}},n},
        {{},{{0,1}},{}}});
    std::vector<Mat4> palette;
    std::vector<Vec3> normals;
    skin.makePalette(pose, palette);
    skin.evaluateNormals(palette, {}, normals);
    const auto r2 = 1/std::sqrt(2.0), r5 = 1/std::sqrt(5.0), r37 = 1/std::sqrt(37.0);
    expectVec(normals.at(0), {-r2,r2,0}, "single joint reflects the authored normal");
    expectVec(normals.at(1), {2*r5,r5,0}, "tiny palette transform does not underflow");
    expectVec(normals.at(2), {-r2,r2,0}, "same joint still works after another joint");
    expectVec(normals.at(3), {-6*r37,r37,0}, "mixed weights inverse-transpose the blended Jacobian");
    expectVec(normals.at(4), {}, "singular blended Jacobian returns zero");
    expectVec(normals.at(5), {}, "missing authored normal stays absent");

    local[0].scale = {2,1,1};
    pose.setLocalPose(local);
    skin.makePalette(pose, palette);
    skin.evaluateNormals(palette, {}, normals);
    expectVec(normals.at(0), {r5,2*r5,0}, "cached normal transform does not outlive its palette");
}

void testInvalidInputs() {
    expectInvalid([] { Skeleton({{1, {}}, {0, {}}, {-1, {}}}); }, "cycle disconnected from a root");
    expectInvalid([] { Skeleton({{0, {}}, {-1, {}}}); }, "self parent");
    expectInvalid([] { Skeleton({{2, {}}, {-1, {}}}); }, "parent outside rig");
    expectInvalid([] { Skeleton({{-2, {}}, {-1, {}}}); }, "invalid negative parent");
    const auto rig = std::make_shared<Skeleton>(std::vector<Joint>{{-1, {}}});
    const auto other_rig = std::make_shared<Skeleton>(std::vector<Joint>{{-1, {}}});
    SkeletonInstance pose(rig);
    const AnimationClip clip(rig, 1, {});
    const AnimationClip other_clip(other_rig, 1, {});
    expectInvalid([&] { AnimationClip(rig, 1, {{0, {{1, {}}, {0, {}}}, {}, {}}}); }, "descending keys");
    expectInvalid([&] { AnimationClip(rig, 1, {{0, {{0, {}}, {0, {}}}, {}, {}}}); }, "duplicate key times");
    expectInvalid([&] { AnimationClip(rig, 1, {{0, {}, {{0, {0, 0, 0, 0}}}, {}}}); }, "zero rotation key");
    expectInvalid([&] { pose.sample(other_clip, 0); }, "clip from different rig");
    expectInvalid([&] { pose.sample(clip, std::numeric_limits<double>::infinity()); }, "non-finite time");
    expectInvalid([&] { pose.setLocalPose({{{4, 0, 0}, {0, 0, 0, 0}}}); }, "invalid pose rotation");
    expectVec(pose.jointGlobals().at(0).transformPoint({}), {}, "invalid pose leaves state unchanged");

    expectInvalid([&] { SkinBinding(rig, {}, {}, {}); }, "missing inverse bind");
    expectInvalid([&] { SkinBinding(rig, {}, {{}}, {{{}, {{1, 1}}}}); }, "joint influence outside rig");
    expectInvalid([&] { SkinBinding(rig, {}, {{}}, {{{}, {{0, 0}}}}); }, "zero-total influence list");
    expectInvalid([&] { SkinBinding(rig, {}, {{}}, {{{}, {}}}, {MorphTarget{}}); }, "morph delta count mismatch");
    const SkinBinding skin(rig, {}, {{}}, {{{}, {{0, 1}}}});
    std::vector<Mat4> palette;
    std::vector<Vec3> positions;
    expectInvalid([&] { skin.makePalette(SkeletonInstance(other_rig), palette); }, "binding from different rig");
    expectInvalid([&] { skin.evaluate(pose, {1}, palette, positions); }, "unexpected morph weight");
}
} // namespace

int main() {
    try {
        testOffsetBindAndBlend();
        testTimelineAndTRS();
        testDisjointJointInterpolation();
        testSkinnedNormals();
        testInvalidInputs();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "Animation tests passed: offset bind, hierarchy, clip and skin blends, morph ordering, instance isolation and validation\n";
    return 0;
}
