// SPDX-License-Identifier: MIT
#include "animated_rig.hpp"
#include "rig_math.hpp"

#include <utility>

namespace domiro::dynamics {
using namespace rig_math;

AnimatedRig::AnimatedRig(std::shared_ptr<const animation::Skeleton> skeleton, RigidRig rig,
                         std::vector<std::optional<RigBinding>> bindings)
    : skeleton_(std::move(skeleton)), rig_(std::move(rig)), bindings_(std::move(bindings)) {
    if (!skeleton_ || bindings_.size() != skeleton_->joints().size()) {
        throw std::invalid_argument("rig binding count must match animation skeleton");
    }
    const std::size_t count = bindings_.size();
    std::vector<bool> mapped(rig_.bodyCount());
    body_from_bone_.resize(count);
    needed_.resize(count);
    pose_.resize(count);
    return_from_.resize(count);
    globals_.resize(count);
    body_poses_.resize(rig_.bodyCount());
    const auto& joints = skeleton_->joints();
    for (std::size_t i = 0; i < count; ++i) {
        pose_[i] = joints[i].rest;
        if (auto& b = bindings_[i]) {
            if (b->body >= mapped.size() || mapped[b->body]) {
                throw std::invalid_argument("invalid or duplicate animated rig body binding");
            }
            b->bone_from_body = rigid(b->bone_from_body);
            body_from_bone_[i] = inverse(b->bone_from_body);
            mapped[b->body] = true;
            needed_[i] = true;
        }
    }
    if (std::find(mapped.begin(), mapped.end(), false) != mapped.end()) {
        throw std::invalid_argument("an animated rig body is unbound");
    }

    // Skeleton already validates the forest; create parent-first traversal
    // without recursion and without requiring parent-first authoring order.
    order_.reserve(count);
    std::vector<bool> visited(count);
    std::vector<std::size_t> path;
    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t cursor = i; cursor != count && !visited[cursor];) {
            visited[cursor] = true;
            path.push_back(cursor);
            const int p = joints[cursor].parent;
            cursor = p < 0 ? count : static_cast<std::size_t>(p);
        }
        order_.insert(order_.end(), path.rbegin(), path.rend());
        path.clear();
    }
    for (auto i = order_.rbegin(); i != order_.rend(); ++i) {
        const int parent = joints[*i].parent;
        if (needed_[*i] && parent >= 0) needed_[static_cast<std::size_t>(parent)] = true;
    }
}

const std::vector<TRS>& AnimatedRig::input(const animation::SkeletonInstance& source) const {
    if (&source.skeleton() != skeleton_.get()) throw std::invalid_argument("animation skeleton does not match rig");
    return source.localPose();
}

void AnimatedRig::sampleGlobals(const std::vector<TRS>& local) {
    const auto& joints = skeleton_->joints();
    for (std::size_t i : order_) {
        if (!needed_[i]) continue;
        const int p = joints[i].parent;
        const TRS t = rigid(local[i]);
        globals_[i] = p < 0 ? t : compose(globals_[static_cast<std::size_t>(p)], t);
        if (const auto& b = bindings_[i]) body_poses_[b->body] = compose(globals_[i], b->bone_from_body);
    }
}

void AnimatedRig::begin(const animation::SkeletonInstance& visible) {
    const auto& local = input(visible);
    sampleGlobals(local);
    rig_.reset(body_poses_);
    pose_ = local;
    mode_ = Mode::Simulation;
}

void AnimatedRig::publishSimulation(const std::vector<TRS>& local) {
    const auto& joints = skeleton_->joints();
    pose_ = local;
    for (std::size_t i : order_) {
        if (!needed_[i]) continue;
        const int p = joints[i].parent;
        if (bindings_[i]) {
            globals_[i] = compose(rig_.pose(bindings_[i]->body), body_from_bone_[i]);
            pose_[i] = p < 0 ? globals_[i] : compose(inverse(globals_[static_cast<std::size_t>(p)]), globals_[i]);
        } else {
            globals_[i] = p < 0 ? rigid(local[i]) : compose(globals_[static_cast<std::size_t>(p)], rigid(local[i]));
        }
    }
}

void AnimatedRig::advance(const animation::SkeletonInstance& sampled) {
    const auto& local = input(sampled);
    if (mode_ == Mode::Simulation) {
        sampleGlobals(local);
        for (std::size_t body = 0; body < body_poses_.size(); ++body) {
            if (rig_.isKinematic(body)) rig_.setKinematicPose(body, body_poses_[body]);
        }
        rig_.step();
        publishSimulation(local);
    } else if (mode_ == Mode::Returning && rig_.stepSeconds() < return_duration_ - return_elapsed_) {
        for (std::size_t i = 0; i < local.size(); ++i) {
            if (needed_[i]) rigid(local[i]);
        }
        return_elapsed_ += rig_.stepSeconds();
        const double alpha = return_elapsed_ / return_duration_;
        pose_ = local;
        for (std::size_t i = 0; i < local.size(); ++i) {
            if (bindings_[i]) pose_[i] = blend(rigid(return_from_[i]), rigid(local[i]), alpha);
        }
    } else {
        pose_ = local;
        mode_ = Mode::Animation;
    }
}

void AnimatedRig::returnToAnimation(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) throw std::invalid_argument("invalid rig return duration");
    if (mode_ != Mode::Simulation) return;
    rig_.clearGrabs();
    return_from_ = pose_;
    return_elapsed_ = 0;
    return_duration_ = seconds;
    mode_ = Mode::Returning;
}

void AnimatedRig::discardSimulation() noexcept {
    rig_.clearGrabs();
    return_elapsed_ = return_duration_ = 0;
    mode_ = Mode::Animation;
}

} // namespace domiro::dynamics
