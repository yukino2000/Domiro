// SPDX-License-Identifier: MIT
#pragma once
#include "scene.hpp"

namespace domiro {
// Serialized declaration order breaks overlaps, including a shared closed face.
inline std::size_t room_reflection_slot(const RenderScene& scene,const SceneTriangle& triangle) {
    if (scene.reflection_probes.empty() || triangle.model==no_scene_model) return 0;
    const auto& m=scene.models.at(triangle.model).world_from_model;
    for (std::size_t i=0;i<scene.reflection_probes.size();++i) {
        const auto& p=scene.reflection_probes[i];
        if (m[3]>=p.lower.x && m[3]<=p.upper.x && m[7]>=p.lower.y && m[7]<=p.upper.y &&
            m[11]>=p.lower.z && m[11]<=p.upper.z) return i+1;
    }
    return 0;
}
}
