// SPDX-License-Identifier: MIT
#pragma once

#include "scene.hpp"

namespace domiro {
inline bool particle_model_id(std::string_view id) {
    return !id.empty() && id.size()<=96 && id.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._:-")==id.npos;
}

inline bool particle_model_scalar(double x) { return std::isfinite(x) && std::abs(x)<=1e8; }
inline std::optional<ParticleModelAffine> particle_model_inverse(const ParticleModelAffine& a) {
    if (!std::all_of(a.begin(),a.end(),particle_model_scalar)) return std::nullopt;
    ParticleModelAffine r{
        a[5]*a[10]-a[6]*a[9], a[2]*a[9]-a[1]*a[10], a[1]*a[6]-a[2]*a[5],0,
        a[6]*a[8]-a[4]*a[10], a[0]*a[10]-a[2]*a[8], a[2]*a[4]-a[0]*a[6],0,
        a[4]*a[9]-a[5]*a[8], a[1]*a[8]-a[0]*a[9], a[0]*a[5]-a[1]*a[4],0};
    const auto det=a[0]*r[0]+a[1]*r[4]+a[2]*r[8];
    if (det==0 || !std::isfinite(det)) return std::nullopt;
    for (unsigned i=0;i<12;i+=4) {
        for (unsigned j=0;j<3;++j) r[i+j]/=det;
        r[i+3]=-r[i]*a[3]-r[i+1]*a[7]-r[i+2]*a[11];
    }
    if (!std::all_of(r.begin(),r.end(),particle_model_scalar)) return std::nullopt;
    return r;
}

inline Vec3 particle_model_point(const ParticleModelAffine& a, Vec3 p) {
    const auto row=[&](unsigned i) { return a[i]*p.x+a[i+1]*p.y+a[i+2]*p.z+a[i+3]; };
    const auto x=row(0),y=row(4),z=row(8);
    if (!particle_model_scalar(x)||!particle_model_scalar(y)||!particle_model_scalar(z))
        throw std::invalid_argument("particle collider coordinates exceed supported range");
    return {float(x),float(y),float(z)};
}

inline void finish_particle_collision_models(RenderScene& scene) {
    auto& models=scene.particle_collision_models;
    std::uint32_t total=0,last=0;
    for (auto& m : models) {
        if (!particle_model_id(m.instance) || m.first<last || !m.count || m.first>scene.triangles.size() ||
            m.count>scene.triangles.size()-m.first || m.count>max_particle_collision_triangles-total)
            throw std::invalid_argument("invalid particle collision model ordinal range or budget");
        last=m.first+m.count; total+=m.count;
        bool used=false;
        for (const auto& e : scene.particles) for (const auto& selected : e.model_colliders) if (selected.instance==m.instance) {
            if (selected.deformed!=m.deformed) throw std::invalid_argument("particle collider deformation mode differs from model");
            used=true;
        }
        if (!used) throw std::invalid_argument("unused particle collision model");
        const auto inv=particle_model_inverse(m.bind);
        if (!inv) throw std::invalid_argument("particle collider bind affine is outside collision range or singular");
        auto local=std::make_shared<std::vector<Triangle>>();
        local->reserve(m.count);
        for (auto t=m.first;t<last;++t) {
            const auto& triangle=scene.triangles[t];
            if (triangle.model!=no_scene_model && scene.materials.at(triangle.material).shader->code->uses_vertex)
                throw std::invalid_argument("particle collider cannot use GPU vertex deformation");
            auto& result=local->emplace_back();
            for (unsigned j=0;j<3;++j) {
                const auto p=triangle.vertices[j].position;
                (void)particle_model_point(particle_identity,p);
                result[j]=particle_model_point(*inv,p);
            }
        }
        m.local=std::move(local);
        scene.particle_collision_pose.push_back({m.bind,true});
    }
    for (const auto& e : scene.particles) {
        validate_particle_emitter(e);
        for (const auto& s : e.model_colliders)
            if (std::none_of(models.begin(),models.end(),[&](const auto& m){return m.instance==s.instance;}))
                throw std::invalid_argument("particle collider references unknown collision model");
    }
}
} // namespace domiro
