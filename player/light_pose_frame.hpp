// SPDX-License-Identifier: MIT
#pragma once
#include "scene.hpp"
#include <stdexcept>

namespace domiro::player {
// An immutable frame carries only the mutable light data. ID, kind, color,
// range and the rest of the light inventory stay in the retained render scene.
class LightPoseFrame {
    struct Pose { Vec3 position, direction; };
    std::array<Pose,max_scene_lights> poses_{};
    std::size_t count_;
public:
    explicit LightPoseFrame(const RenderScene& scene) : count_(scene.additional_lights.size()+1) {
        if(count_>poses_.size())throw std::logic_error("invalid scene light inventory");
        poses_[0]={scene.light.position,scene.light.direction};
        for(std::size_t i=1;i<count_;++i){
            const auto& light=scene.additional_lights[i-1];
            poses_[i]={light.position,light.direction};
        }
    }
    void apply(RenderScene& scene) const {
        if(count_!=scene.additional_lights.size()+1)throw std::logic_error("render frame light inventory changed");
        const auto set=[&](SceneLight& light,std::size_t i){
            light.position=poses_[i].position;
            light.direction=poses_[i].direction;
        };
        set(scene.light,0);
        for(std::size_t i=1;i<count_;++i)set(scene.additional_lights[i-1],i);
    }
};
} // namespace domiro::player
