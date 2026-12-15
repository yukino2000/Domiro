#pragma once

#include "vulkan_scene_material.hpp"
#include "scene_effects.hpp"
#include "scene_shader_geometry.hpp"
#include "toon_interior_ink.hpp"

#include <cstring>

namespace domiro::vk {
using vulkan_scene::Float4;
struct PoseVertex { Float4 position, normal; };
struct UvVertex { Uv base, bake; };
struct DrawRun {
    std::size_t slot, first, count;
    std::uint32_t common_layers = 0, any_layers = 0;
};
struct SortedTriangle { std::size_t index; double depth; };

inline std::uint32_t float_bits(float value) {
    static_assert(sizeof(float)==sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559);
    std::uint32_t bits;
    std::memcpy(&bits,&value,sizeof(bits));
    return bits;
}
inline std::uint32_t abs_bits(float value) { return float_bits(value)&0x7fffffffu; }
inline bool finite(Vec3 p) {
    return abs_bits(p.x)<0x7f800000u && abs_bits(p.y)<0x7f800000u && abs_bits(p.z)<0x7f800000u;
}
inline bool zero(Vec3 p) { return (abs_bits(p.x)|abs_bits(p.y)|abs_bits(p.z))==0; }
inline bool world_range(Vec3 p) {
    const auto limit=float_bits(65536.f);
    return abs_bits(p.x)<=limit && abs_bits(p.y)<=limit && abs_bits(p.z)<=limit;
}
inline bool same_normal(Vec3 a,Vec3 b) {
    return float_bits(a.x)==float_bits(b.x) && float_bits(a.y)==float_bits(b.y) && float_bits(a.z)==float_bits(b.z);
}
inline Vec3 unit_normal(Vec3 n) {
    const double x=n.x,y=n.y,z=n.z;
    // Binary32 inputs cannot overflow or underflow a binary64 sum of squares.
    const double inverse=1.0/std::sqrt(x*x+y*y+z*z);
    return {float(x*inverse),float(y*inverse),float(z*inverse)};
}
inline Vec3 face_normal(const Triangle& t, Vec3 toward, float& winding) {
    const auto& [a,b,c] = t;
    const double ux = double(b.x)-a.x, uy = double(b.y)-a.y, uz = double(b.z)-a.z;
    const double vx = double(c.x)-a.x, vy = double(c.y)-a.y, vz = double(c.z)-a.z;
    const double x = uy*vz-uz*vy, y = uz*vx-ux*vz, z = ux*vy-uy*vx;
    const double length = std::sqrt(x*x+y*y+z*z);
    if (!(length > 0)) { winding = 0; return {}; }
    winding = x*toward.x+y*toward.y+z*toward.z < 0 ? -1.f : 1.f;
    return {float(x* winding /length), float(y*winding/length), float(z*winding/length)};
}
inline Float4 clip(ClipPoint vert) {
    const auto limit = std::numeric_limits<float>::max();
    for (const double c : {vert.x, vert.y, vert.z, vert.w})
        if (!(c >= -limit && c <= limit)) throw std::invalid_argument("Vulkan clip coordinate out of float range");
    return {float(vert.x), float(vert.y), float(vert.z), float(vert.w)};
}
struct Dirty {
    std::size_t first = 0, end = 0;
    void include(std::size_t i, std::size_t count=1) {
        first = end ? std::min(first,i) : i;
        end = std::max(end,i+count);
    }
};
template<class V, std::size_t N>
void set_row(V* dst, const V (&src)[N], Dirty& dirty, std::size_t index) {
    if (std::memcmp(dst,src,sizeof(src)) != 0) {
        std::memcpy(dst,src,sizeof(src));
        dirty.include(index,N);
    }
}

struct Geometry {
    std::vector<PoseVertex> pose;
    std::vector<UvVertex> uv;
    std::vector<ShaderLocalVertex> local;
    std::vector<interior_ink::InkVertex> ink;
    std::vector<DrawRun> runs, view_runs;
    std::vector<SortedTriangle> transparent;
    bool world = false, outlined = false;
    bool geometric_clip_fallback = false;
    Dirty pose_dirty, uv_dirty, local_dirty;
    std::uint64_t local_serial = 0;
    std::vector<ShaderLocalVertex> unique_local;

    void overlay_pose(const RenderScene& scene) {
        // Normalize once per indexed vertex (including split seams). Missing
        // directions still use the current triangle's deformed winding.
        for (const auto& mesh:scene.shader_pose) {
            if (mesh.first>local.size()/3 || mesh.count>local.size()/3-mesh.first)
                throw std::invalid_argument("invalid retained pose span");
            unique_local.resize(mesh.vertex_count);
            bool complete=true;
            for (std::size_t i=0;i<mesh.vertex_count;++i) {
                const auto& v=mesh.vertices[i];
                if (!finite(v.local.position) || !finite(v.local.normal))
                    throw std::invalid_argument("non-finite retained pose");
                const bool missing=zero(v.local.normal);
                complete &= !missing;
                unique_local[i]={v.local.position,missing ? Vec3{} : unit_normal(v.local.normal)};
            }
            auto* dst=local.data()+mesh.first*3;
            for (std::size_t t=0;t<mesh.count;++t,dst+=3) {
                const auto& idx=mesh.triangles[t];
                if (std::max(idx[0],std::max(idx[1],idx[2]))>=mesh.vertex_count)
                    throw std::invalid_argument("invalid retained pose index");
                dst[0]=unique_local[idx[0]];
                dst[1]=unique_local[idx[1]];
                dst[2]=unique_local[idx[2]];
                if (!complete && (zero(dst[0].normal)||zero(dst[1].normal)||zero(dst[2].normal)))
                    shader_local_face({mesh.vertices[idx[0]].local,mesh.vertices[idx[1]].local,mesh.vertices[idx[2]].local},dst);
            }
            local_dirty.include(mesh.first*3,mesh.count*3);
        }
    }

    // Authored vertex programs consume local, UV and immutable channels, not
    // the redundant world pose. Keep the CPU scene current for all other
    // consumers. Outline and interior ink require world-space inputs.
    bool refresh_local(const RenderScene& scene) {
        if (local_serial == scene.retained_pose_serial) return true;
        if (!scene.shader_pose.empty()) {
            overlay_pose(scene);
            local_serial=scene.retained_pose_serial;
            return true;
        }
        for (const auto& run : runs) {
            for (auto i=run.first; i<run.first+run.count; ++i) {
                const auto& t=scene.triangles[i];
                const auto& src=scene.model_vertices[t.model_vertices];
                auto* dest=local.data()+3*i;
                for (const auto& c:t.vertices) {
                    if (!world_range(c.position) || !finite(c.normal)) return false;
                }
                if (zero(src[0].normal) || zero(src[1].normal) || zero(src[2].normal)) {
                    shader_local_triangle(scene,t,dest);
                } else {
                    for (unsigned j=0;j<3;++j) {
                        if (!finite(src[j].position) || !finite(src[j].normal))
                            throw std::invalid_argument("non-finite authored model-local position or normal");
                        dest[j]={src[j].position,unit_normal(src[j].normal)};
                    }
                }
            }
        }
        local_dirty={0,local.size()};
        local_serial=scene.retained_pose_serial;
        return true;
    }

    void prepare(const RenderScene& scene, const CameraView& view, bool temporal, bool flat) {
        const auto n = scene.triangles.size();
        pose_dirty = {}; uv_dirty = {};
        local_dirty = {};
        const bool authored = std::any_of(scene.materials.begin(),scene.materials.end(),uses_shader_vertex);
        const auto old_local = local.size();
        local.resize(authored?n*3:0);
        if (old_local<local.size()) local_dirty={old_local,local.size()};
        const auto old_vertices = pose.size();
        pose.resize(n*3);
        uv.resize(n*3);
        // Re-exposed vertices may occupy retained GPU storage from a larger
        // pose, even when the new host values are zero-initialized.
        if (old_vertices < pose.size()) {
            pose_dirty = {old_vertices, pose.size()};
            uv_dirty = pose_dirty;
        }
        bool has_ink = false;
        const auto rows = view.projection_rows();
        // Float world projection avoids camera-dependent vertex transfers in the
        // normal working range. Use CameraView's double projection for large
        // translations, tiny camera scales, and screen-space effects that must
        // line up exactly with the shared CPU clip metadata.
        constexpr double limit = 65536;
        const bool camera_safe = !temporal && !flat && rows[7] >= 1/limit && rows[11] >= 1/limit &&
            std::all_of(rows.begin(), rows.end(), [=](double v) { return std::abs(v) <= limit; });
        if (local_serial && scene.retained_pose_serial && camera_safe && world &&
            local.size()==old_local && pose.size()==old_vertices && refresh_local(scene)) return;
        if (local_serial) {
            // Returning to CPU projection or to ordinary mutable submissions.
            // A failed range check may have already touched part of local.
            local_dirty={0,local.size()};
            pose_dirty={0,pose.size()};
            local_serial=0;
        }
        outlined=false;
        runs.clear();
        // Predict repeated fallback so an unchanged CPU-clip frame need not
        // overwrite retained positions with world coordinates first.
        const bool try_world=camera_safe && !(geometric_clip_fallback &&
            std::any_of(scene.triangles.begin(),scene.triangles.end(),[&](const auto& t) {
                if (t.material>=scene.materials.size()) throw std::invalid_argument("invalid triangle material");
                if (t.model!=no_scene_model && !shader_scene_model(scene,t).visible) return false;
                return scene.materials[t.material].toon_interior_ink ||
                    std::any_of(t.vertices.begin(),t.vertices.end(),[](const auto& c){return !world_range(c.position);});
            }));
        world = try_world;
        const auto orthographic_toward = view.to_camera({});
        for (std::size_t i = 0; i < n; ++i) {
            const auto& t = scene.triangles[i];
            if (t.material >= scene.materials.size()) throw std::invalid_argument("invalid triangle material");
            const auto& m = scene.materials[t.material];
            const auto first=i*3;
            const bool shown=t.model==no_scene_model || shader_scene_model(scene,t).visible;
            const SceneModelVertex* local_input=nullptr;
            bool local_fallback=false;
            ShaderLocalVertex local_row[3];
            if (shown) {
                if (uses_shader_vertex(m)) {
                    if (t.model_vertices>=scene.model_vertices.size())
                        throw std::invalid_argument("missing authored vertex model-local geometry");
                    const auto& input=scene.model_vertices[t.model_vertices];
                    local_input=input.data();
                    local_fallback=zero(input[0].normal) || zero(input[1].normal) || zero(input[2].normal);
                    if (local_fallback) shader_local_triangle(scene,t,local_row);
                }
                if (runs.empty() || runs.back().slot!=t.material || runs.back().first+runs.back().count!=i ||
                    (scene.triangles[i-1].point_count!=0)!=(t.point_count!=0) ||
                    (t.point_count && scene.triangles[i-1].point_count!=3) ||
                    (t.model!=no_scene_model && scene.triangles[runs.back().first].model!=t.model)) {
                    runs.push_back({t.material,i,1,t.render_layers,t.render_layers});
                } else {
                    auto& run=runs.back();
                    ++run.count;
                    run.common_layers &= t.render_layers;
                    run.any_layers |= t.render_layers;
                }
                has_ink |= m.toon_interior_ink.has_value();
                outlined |= m.toon_outline.has_value();
            }
            const auto hull=m.toon_outline.has_value();
            const auto& a=t.vertices;
            float winding=0;
            Vec3 face{};
            const bool missing[]{zero(a[0].normal),zero(a[1].normal),zero(a[2].normal)};
            if (hull || missing[0] || missing[1] || missing[2]) {
                face=face_normal({a[0].position,a[1].position,a[2].position},
                    view.perspective() ? view.to_camera(a[0].position) : orthographic_toward,winding);
            }
            PoseVertex pose_row[3];
            UvVertex uv_row[3];
            for (std::size_t j=0;j<3;++j) {
                const auto& c=a[j];
                const auto p=c.position;
                bool same=false;
                if (local_input && !local_fallback) {
                    const auto& src=local_input[j];
                    if (!finite(src.position) || !finite(src.normal))
                        throw std::invalid_argument("non-finite authored model-local position or normal");
                    local_row[j]={src.position,unit_normal(src.normal)};
                    same=same_normal(c.normal,src.normal);
                }
                if (shown) {
                    // Identical local normals were already checked. Most
                    // positions also pass both finite and projection checks
                    // with a single comparison per component.
                    if (!same && !finite(c.normal)) throw std::invalid_argument("non-finite scene position or normal");
                    if (!world || !world_range(p)) {
                        if (!finite(p)) throw std::invalid_argument("non-finite scene position or normal");
                        world=false;
                    }
                }
                const auto normal=same ? local_row[j].normal : missing[j] ? face : unit_normal(c.normal);
                const auto position=flat || try_world ? Float4{p.x,p.y,p.z,1} : clip(view.clip(p));
                pose_row[j]={position,{normal.x,normal.y,normal.z,hull ? winding==0 || missing[j] ? winding : 1.f : 0.f}};
                uv_row[j]={c.uv,c.uv2};
            }
            if (local_input) set_row(local.data()+first,local_row,local_dirty,first);
            set_row(pose.data()+first,pose_row,pose_dirty,first);
            if (std::memcmp(uv.data()+first,uv_row,sizeof(uv_row))!=0) {
                for (const auto& c:uv_row) {
                    if (!(std::isfinite(c.base.u) && std::isfinite(c.base.v) && std::isfinite(c.bake.u) && std::isfinite(c.bake.v)))
                        throw std::invalid_argument("non-finite scene UV");
                }
                std::memcpy(uv.data()+first,uv_row,sizeof(uv_row));
                uv_dirty.include(first,3);
            }
        }
        world &= !has_ink;
        geometric_clip_fallback = camera_safe && !world;
        if (try_world && !world) {
            // Unusual coordinate ranges and ink need double-precision clip.
            for (std::size_t i=0;i<n;++i) for (std::size_t j=0;j<3;++j)
                pose[i*3+j].position=clip(view.clip(scene.triangles[i].vertices[j].position));
            pose_dirty={0,pose.size()};
        }
        if (has_ink) interior_ink::build_vertices(scene, view.viewport(), [&](std::size_t t, unsigned j) -> const auto& {
            return pose[t*3+j].position;
        }, ink);
        else ink.clear();
        if (!scene.shader_pose.empty()) overlay_pose(scene);
        if (scene.retained_pose_serial && world && !outlined && !runs.empty() &&
            std::all_of(runs.begin(),runs.end(),[&](const auto& run){return uses_shader_vertex(scene.materials[run.slot]);}))
            local_serial=scene.retained_pose_serial;
    }

    void filter_view(const RenderScene& scene, const CameraView& view, bool camera_capture) {
        view_runs.clear();
        for (const auto& run : runs) {
            if (camera_capture && samples_camera_texture(scene,scene.materials[run.slot])) continue;
            const auto mask=view.cull_mask();
            if (!(mask & run.any_layers)) continue;
            if (mask & run.common_layers) {
                view_runs.push_back(run);
                continue;
            }
            visible_triangle_spans(scene,view.cull_mask(),run.first,run.count,[&](auto first,auto count) {
                view_runs.push_back({run.slot,first,count});
            });
        }
    }

    void sort_transparency(const RenderScene& scene,const CameraView& view,const std::vector<Vec3>& captured) {
        transparent.clear();
        for (const auto& run:view_runs) {
            if (!scene.materials[run.slot].blend) continue;
            for (auto i=run.first;i<run.first+run.count;++i)
                transparent.push_back({i,scene_effects::transparent_depth(scene,view,captured,i)});
        }
        std::sort(transparent.begin(),transparent.end(),[](const auto& a, const auto& b) {
            return a.depth != b.depth ? a.depth > b.depth : a.index < b.index;
        });
    }
};
} // namespace domiro::vk
