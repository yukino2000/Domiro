// SPDX-License-Identifier: MIT
#include "pose_assets.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace domiro::animation;

void near(Vec3 actual, Vec3 expected, const char* reason) {
    if (!(std::abs(actual.x - expected.x) < 1e-9 && std::abs(actual.y - expected.y) < 1e-9 &&
          std::abs(actual.z - expected.z) < 1e-9)) {
        throw std::runtime_error(std::string(reason) + ": got [" + std::to_string(actual.x) + "," +
                                 std::to_string(actual.y) + "," + std::to_string(actual.z) + "]");
    }
}

template<class F>
void rejected(F&& sample, std::string_view reason) {
    try {
        sample();
    } catch (const std::exception& error) {
        if (std::string_view(error.what()).find(reason) != std::string_view::npos) return;
        throw;
    }
    throw std::runtime_error("expected rejection: " + std::string(reason));
}

void exerciseGraph(const std::shared_ptr<const PoseAsset>& asset) {
    PoseInstance active(asset), idle(asset);
    if (!asset->hasGraph() || active.graphState() != "waiting") throw std::runtime_error("wrong graph entry");
    near(active.positions().at(1), {13,4,0}, "pole-facing elbow, using rotated/scaled ancestor");
    near(active.positions().at(2), {13,6,0}, "IK target transformed to model-local hand vertex");
    near(active.positions().at(3), {10,4,0.5}, "initial clip's morph");

    idle.setIkGoal("reach", {3,6,0}, {1,8,0});
    idle.stepGraph(0.25);
    near(idle.positions().at(1), {11,6,0}, "opposite pole selects opposite elbow");
    near(active.positions().at(1), {13,4,0}, "other instance changed active pole");
    rejected([&] { active.setGraphParameter("go", 1.0); }, "wrong type");
    active.setGraphParameter("go", true);
    active.setGraphParameter("speed", 2.0);
    active.stepGraph(0.5);
    if (active.graphState() != "moving") throw std::runtime_error("ordered typed conditions did not select moving");
    near(active.positions().at(0), {11,4.5,0}, "half fade advances and blends the new clip");
    near(active.positions().at(2), {13,6,0}, "IK runs on blended transforms before palette");
    near(active.positions().at(3), {10,4,1}, "half fade blends morph weights");
    near(idle.positions().at(3), {10,4,0.5}, "parameter leaked to another instance");

    active.setGraphParameter("go", false);
    active.setIkGoal("reach", {20,20,0}, {3,4,0});
    rejected([&] { active.stepGraph(0.25); }, "unreachable");
    near(active.positions().at(0), {11,4.5,0}, "failed evaluation published new vertices");
    const auto hand = asset->jointIndex("hand");
    const auto body = asset->jointIndex("body");
    if (!hand || !body || asset->jointIndex("unknown") || &active.asset() != asset.get()) {
        throw std::runtime_error("published frame lost authored rig or asset identity");
    }
    const auto& sampled = active.sampledSkeleton();
    near(sampled.jointGlobals().at(*hand).transformPoint({}), {3,6,0}, "failed frame replaced the post-IK source");
    if (std::abs(active.sampledMorphWeights().at(0) - 0.5) > 1e-9) {
        throw std::runtime_error("failed frame replaced the published morph weight");
    }
    SkeletonInstance ragdoll(asset->skeleton());
    auto locals = ragdoll.localPose();
    locals.at(*body).translation.x += 2;
    ragdoll.setLocalPose(locals);
    std::vector<Mat4> palette;
    std::vector<Vec3> composed;
    active.evaluatePose(ragdoll, palette, composed);
    near(asset->modelFromRig().transformPoint({}), {10,0,0}, "wrong rig-to-model transform");
    near(composed.at(2), {13,8,0}, "ragdoll override was changed by animation or IK");
    near(composed.at(3), {10,4,1}, "ragdoll override used failed frame's morph weights");
    near(active.positions().at(2), {13,6,0}, "override rewrote animation vertices");
    near(sampled.jointGlobals().at(*hand).transformPoint({}), {3,6,0}, "override rewrote animation skeleton");
    SkeletonInstance unrelated(std::make_shared<Skeleton>(asset->skeleton()->joints()));
    rejected([&] { active.evaluatePose(unrelated, palette, composed); }, "skin skeleton mismatch");
    near(composed.at(2), {13,8,0}, "mismatched skeleton changed caller output");
    active.setIkGoal("reach", {3,6,0}, {3,4,0});
    active.stepGraph(0.25);
    if (active.graphState() != "moving") throw std::runtime_error("transition interrupted active fade");
    near(active.positions().at(0), {11,5.125,0}, "failed IK advanced clock or fade incorrectly");
    active.stepGraph(0.25);
    near(active.positions().at(0), {11,6,0}, "fade did not finish on destination clip");
    active.stepGraph(0.1);
    if (active.graphState() != "waiting") throw std::runtime_error("post-fade zero-length transition failed");
    near(active.positions().at(0), {11,4,0}, "post-fade cut did not sample waiting clip");

    active.setGraphParameter("go", true);
    active.setGraphParameter("speed", 1.0);
    rejected([&] { active.stepGraph(0); }, "degenerate segment");
    if (active.graphState() != "waiting") throw std::runtime_error("failed transition changed graph state");
    active.setGraphParameter("speed", 2.0);
    active.clearIkGoal("reach");
    active.stepGraph(2.5);
    near(active.positions().at(0), {11,5,0}, "destination loop clock did not wrap during fade");
    near(active.positions().at(2), {11,9,0}, "cleared constraint still changed skin");
}

void exerciseFailures(const std::shared_ptr<const PoseAsset>& asset) {
    PoseInstance pose(asset);
    rejected([&] { pose.sample("shear", 0); }, "uniform scale");
    pose.setIkGoal("reach", {3,6,0}, {2,5,0});
    rejected([&] { pose.sampleRest(); }, "collinear");
    pose.setIkGoal("reach", {1,4,0}, {3,4,0});
    rejected([&] { pose.sampleRest(); }, "target at chain root");
    near(pose.positions().at(2), {13,6,0}, "rejected manual sample changed visible positions");
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("expected graph.pose.json");
        std::ifstream input(std::filesystem::u8path(argv[1]), std::ios::binary);
        if (!input) throw std::runtime_error("cannot open graph fixture");
        const std::string json{std::istreambuf_iterator<char>(input), {}};
        const auto asset = preparePoseAsset(json);
        exerciseGraph(asset);
        exerciseFailures(asset);
        auto wrong_type = json;
        constexpr std::string_view eq = "\"op\":\"eq\",\"value\":true";
        wrong_type.replace(wrong_type.find(eq), eq.size(), "\"op\":\"lt\",\"value\":true");
        rejected([&] { preparePoseAsset(wrong_type); }, "incompatible parameter type");
        auto broken_chain = json;
        constexpr std::string_view elbow = "\"mid\":\"elbow\"";
        broken_chain.replace(broken_chain.find(elbow), elbow.size(), "\"mid\":\"body\"");
        rejected([&] { preparePoseAsset(broken_chain); }, "direct root");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
