#pragma once
#include "packed_geometry.hpp"
#include "scene.hpp"

namespace domiro::packed {
// Match the author compiler's scale-safe inverse-transpose for static geometry.
// Animated surfaces receive their normals from the pose consumer instead.
struct NormalTransform {
    double axis[3][3]{}, length[3]{};
    explicit NormalTransform(const Occurrence& draw) {
        const auto& m=draw.transform;
        for(unsigned k=0;k<3;++k) {
            length[k]=std::hypot(m[k],m[k+4],m[k+8]);
            if(length[k]>0) for(unsigned j=0;j<3;++j) axis[j][k]=m[4*j+k]/length[k];
        }
    }
    Vec3 operator()(const std::array<double,3>& n) const {
        if(n[0]==0 && n[1]==0 && n[2]==0) return {};
        double scale=std::numeric_limits<double>::infinity();
        for(unsigned k=0;k<3;++k) if(n[k]) scale=std::min(scale,length[k]);
        double a[3];
        for(unsigned k=0;k<3;++k) a[k]=n[k] ? n[k]*(scale/length[k]) : 0;
        const auto dot=[&](unsigned j){return axis[j][0]*a[0]+axis[j][1]*a[1]+axis[j][2]*a[2];};
        const double x=dot(0),y=dot(1),z=dot(2),largest=std::max({std::abs(x),std::abs(y),std::abs(z)});
        check(largest>0 && std::isfinite(largest),"invalid indexed normal transform");
        const double d=std::hypot(x/largest,y/largest,z/largest);
        check(std::isfinite(d),"invalid indexed normal");
        return {float(x/largest/d),float(y/largest/d),float(z/largest/d)};
    }
};

// Ordered spans never carry arbitrary offsets. One pass reconstructs the same
// physical row IDs used by pose playback, grabs, occlusion and the R32 owner.
class Draws {
    std::size_t current=0;
    std::vector<SceneVertex> vertices;
    struct Span {std::uint32_t count, material, layers; unsigned shadows, mask;};
    std::vector<std::vector<Span>> templates;
    bool recording=false;
public:
    void repeat(RenderScene& scene, const Geometry& g) {
        check(current<g.occurrences.size(),"unexpected indexed repeat");
        const auto& draw=g.occurrences[current];
        check(draw.first==scene.triangles.size() && draw.mesh<templates.size(),"no prior indexed draw for mesh");
        for(const auto& span:templates[draw.mesh])
            append(scene,g,span.count,span.material,span.layers,span.shadows,span.mask);
    }
    void append(RenderScene& scene, const Geometry& g, std::uint32_t count, std::uint32_t material,
                std::uint32_t layers, unsigned shadows, unsigned mask) {
        check(current<g.occurrences.size() && material<scene.materials.size() && shadows<4,"invalid indexed draw");
        const auto& draw=g.occurrences[current];
        const auto& mesh=g.meshes[draw.mesh];
        const auto start=scene.triangles.size()-draw.first;
        check(count && start<mesh.triangles.size() && count<=mesh.triangles.size()-start,"indexed draw outside mesh");
        if (!start) {
            recording=draw.mesh==templates.size();
            if(recording) templates.emplace_back();
        }
        if(recording) templates.back().push_back({count,material,layers,shadows,mask});
        const auto& surface=scene.materials[material];
        const auto& shader=surface.shader;
        const bool local=shader && shader->code->uses_vertex;
        const bool model=local || (shader && (shader->code->spatial_fragment_model ||
            (!scene.reflection_probes.empty() && shader->code->sky_environment)));
        if(model) {
            check(!scene.models.empty() && scene.models.back().world_from_model==draw.transform,"indexed shader model mismatch");
            auto& first=scene.models.back().first_triangle;
            if(first==no_scene_model) first=static_cast<std::uint32_t>(scene.triangles.size());
        }
        check((mask & ~material_mesh_channels(surface))==0,"indexed material does not accept vertex attributes");
        unsigned used=0;
        for(unsigned lane=0;lane<mesh_channel_count;++lane)
            used+=scene.mesh_channel(lane).count!=0 || (mask&(1u<<lane));
        check(g.rows*3*used<=max_mesh_channel_values,"scene vertex channel budget exceeded");
        const auto end=(scene.triangles.size()+count)*3;
        for(unsigned lane=0;lane<mesh_channel_count;++lane) if(mask&(1u<<lane)) {
            if(lane<float_mesh_channel_count) {
                check(!mesh.attributes[lane].empty(),"missing indexed attribute");
                scene.vertex_channels[lane].resize(end,mesh_channel_default(lane));
            } else {
                check(!mesh.skin[lane-bone_indices_lane].empty(),"missing indexed bones");
                scene.skin_channels[lane-bone_indices_lane].resize(end);
            }
        }
        if(!start) {
            const NormalTransform normal(draw);
            vertices.resize(mesh.vertices.size());
            for(std::size_t i=0;i<vertices.size();++i) {
                const auto& v=mesh.vertices[i];
                vertices[i]={world(draw,v),draw.animated ? Vec3{} : normal(v.normal),
                    {raster(v.uv[0]),raster(v.uv[1])},{v.uv2[0],v.uv2[1]}};
            }
        }
        for(auto i=start;i<start+count;++i) {
            const auto& indices=mesh.triangles[i];
            const auto begin=scene.triangles.size()*3;
            auto& t=scene.triangles.emplace_back();
            t.material=material;
            t.render_layers=layers;
            t.casts_shadow=(shadows&1)!=0;
            t.receives_shadow=(shadows&2)!=0;
            if(mesh.points) t.point_count=static_cast<std::uint8_t>(std::min<std::size_t>(3,mesh.vertices.size()-i*3));
            if(model) t.model=static_cast<std::uint32_t>(scene.models.size()-1);
            if(local) {
                t.model_vertices=static_cast<std::uint32_t>(scene.model_vertices.size());
                scene.model_vertices.emplace_back();
            }
            for(unsigned j=0;j<3;++j) {
                const auto index=indices[j];
                t.vertices[j]=vertices[index];
                if(local) {
                    const auto& v=mesh.vertices[index];
                    const auto vec=[](const auto& x){return Vec3{raster(x[0]),raster(x[1]),raster(x[2])};};
                    scene.model_vertices.back()[j]={vec(v.position),vec(v.normal)};
                }
                if(mask) for(unsigned lane=0;lane<mesh_channel_count;++lane) if(mask&(1u<<lane)) {
                    if(lane<float_mesh_channel_count) scene.vertex_channels[lane][begin+j]=mesh.attributes[lane][index];
                    else scene.skin_channels[lane-bone_indices_lane][begin+j]=mesh.skin[lane-bone_indices_lane][index];
                }
            }
        }
        if(start+count==mesh.triangles.size()) ++current;
    }
};
} // namespace domiro::packed
