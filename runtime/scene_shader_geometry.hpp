// SPDX-License-Identifier: MIT
#pragma once

#include "scene.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace domiro {
struct ShaderLocalVertex { Vec3 position, normal; };
static_assert(sizeof(ShaderLocalVertex)==6*sizeof(float));

inline bool uses_shader_vertex(const SceneMaterial& material) {
    return material.shader && material.shader->code && material.shader->code->uses_vertex;
}
inline bool uses_shader_model(const SceneMaterial& material) {
    return material.shader && material.shader->code &&
        (material.shader->code->uses_vertex || material.shader->code->spatial_fragment_model);
}
inline bool capture_shader_positions(const SceneMaterial& material, bool shadows) {
    return uses_shader_vertex(material) && (material.blend || shadows);
}
inline void validate_displaced_shadow_programs(const RenderScene& scene) {
    for (const auto& triangle : scene.triangles) {
        if (!triangle.receives_shadow || triangle.material>=scene.materials.size()) continue;
        const auto& shader=scene.materials[triangle.material].shader;
        if (shader && shader->code && shader->code->spatial_writes_light_vertex)
            throw std::invalid_argument("LIGHT_VERTEX writes cannot receive directional shadows");
    }
    for (const auto& material:scene.materials) if (material.shader && material.shader->code) {
        const auto& code=*material.shader->code;
        if (code.metadata.count("writes_position"))
            throw std::invalid_argument("spatial vertex POSITION overrides cannot be combined with directional shadows");
        if (code.spatial_shadow_incompatible)
            throw std::invalid_argument("spatial pass-dependent inputs or vertex matrix overrides cannot be combined with directional shadows");
        if (!uses_shader_vertex(material)) continue;
        if (material.alpha_cutoff)
            throw std::invalid_argument("displaced directional shadows do not support alpha cutoff");
        if (!code.find_stage(ShaderBackend::Vk,"vertex",4))
            throw std::invalid_argument("missing authored directional shadow capture stage; rebuild the shader package");
    }
}
inline const SceneModel& shader_scene_model(const RenderScene& scene,const SceneTriangle& triangle) {
    if (triangle.model>=scene.models.size()) throw std::invalid_argument("missing authored vertex model transform");
    return scene.models[triangle.model];
}
inline std::array<float,16> shader_model_matrix(const SceneModel& model) {
    const auto& m=model.world_from_model;
    std::array<float,16> columns{};
    for (unsigned row=0;row<3;++row) for (unsigned col=0;col<4;++col) {
        if (!(std::abs(m[row*4+col])<=std::numeric_limits<float>::max()))
            throw std::invalid_argument("authored vertex model transform exceeds GPU float range");
        columns[col*4+row]=static_cast<float>(m[row*4+col]);
    }
    columns[15]=1;
    const double det= double(columns[0])*(double(columns[5])*columns[10]-double(columns[9])*columns[6])
        - double(columns[4])*(double(columns[1])*columns[10]-double(columns[9])*columns[2])
        + double(columns[8])*(double(columns[1])*columns[6]-double(columns[5])*columns[2]);
    if (!(std::abs(det)>=std::numeric_limits<float>::min() && std::abs(det)<=std::numeric_limits<float>::max()))
        throw std::invalid_argument("authored vertex model has no representable normal transform");
    return columns;
}
inline void shader_local_face(const std::array<SceneModelVertex,3>& local,ShaderLocalVertex* out) {
    const auto a=local[0].position, b=local[1].position, c=local[2].position;
    const double ux=double(b.x)-a.x, uy=double(b.y)-a.y, uz=double(b.z)-a.z;
    const double vx=double(c.x)-a.x, vy=double(c.y)-a.y, vz=double(c.z)-a.z;
    const double x=uy*vz-uz*vy,y=uz*vx-ux*vz,z=ux*vy-uy*vx, length=std::hypot(x,y,z);
    const Vec3 face=length>0 ? Vec3{float(x/length),float(y/length),float(z/length)}:Vec3{};
    for (unsigned i=0;i<3;++i) {
        const auto p=local[i].position, n=local[i].normal;
        const double magnitude=std::hypot(double(n.x),double(n.y),double(n.z));
        if (!(std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z)&&std::isfinite(magnitude)))
            throw std::invalid_argument("non-finite authored model-local position or normal");
        out[i]={p,magnitude>0?Vec3{float(n.x/magnitude),float(n.y/magnitude),float(n.z/magnitude)}:face};
    }
}
inline void shader_local_triangle(const RenderScene& scene,const SceneTriangle& tri,ShaderLocalVertex* out) {
    if (tri.model_vertices>=scene.model_vertices.size()) throw std::invalid_argument("missing authored vertex model-local geometry");
    shader_local_face(scene.model_vertices[tri.model_vertices],out);
}
} // namespace domiro
