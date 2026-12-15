// SPDX-License-Identifier: MIT
#pragma once
#include "scene_shader_texture.hpp"
#include <cmath>
#include <optional>

namespace domiro::player {
// A locality declaration is an author guarantee: fragment sampling uses UV0
// and no vertex warp while the named uniform matches. Project the footprint,
// not the input component (which may be larger or smaller than the mesh).
inline std::optional<RenderRect> project_web_damage(const RenderScene& scene,
        const std::vector<Triangle>& geometry, const CameraView& view,
        const std::vector<std::size_t>& faces, std::size_t slot,
        const CanvasRgbaFrame& previous, const CanvasRgbaFrame& image) {
    if (view.perspective() || geometry.size()!=scene.triangles.size() ||
        previous.width!=image.width || previous.height!=image.height) return {};
    const auto dirty=web_damage(previous,image);
    if (!dirty.width) return {};
    const auto extent=view.viewport();
    double left=extent.width,top=extent.height,right=0,bottom=0;
    // One source texel around linear samples; expand the projected bounds
    // again below for subpixel coverage, MSAA and float projection error.
    const double u0=(double(dirty.x)-1)/image.width, v0=(double(dirty.y)-1)/image.height;
    const double u1=double(dirty.x+dirty.width+1)/image.width, v1=double(dirty.y+dirty.height+1)/image.height;
    for (auto i:faces) {
        const auto& face=scene.triangles[i];
        if (!(face.render_layers & view.cull_mask())) continue;
        const auto& shader=*scene.materials[face.material].shader;
        if (face.point_count || shader.code->spatial_writes_matrices || shader.code->metadata.count("writes_position")) return {};
        for (std::size_t j=0;j<shader.code->spatial_samplers.size();++j) {
            if (static_cast<std::size_t>(shader.spatial_textures[j])!=slot) continue;
            const auto& sampler=shader.code->spatial_samplers[j];
            if (sampler.repeat || (sampler.filter!=SpatialSamplerFilter::Linear &&
                sampler.filter!=SpatialSamplerFilter::Nearest)) return {};
        }
        const auto& vertices=face.vertices;
        for (const auto& v:vertices) if (!(v.uv.u>=0 && v.uv.u<=1 && v.uv.v>=0 && v.uv.v<=1)) return {};
        const auto a=vertices[0].uv,b=vertices[1].uv,c=vertices[2].uv;
        const double bu=double(b.u)-a.u,bv=double(b.v)-a.v,cu=double(c.u)-a.u,cv=double(c.v)-a.v;
        const double det=bu*cv-cu*bv;
        if (std::abs(det)<1e-6) return {};
        const auto& tri=geometry[i];
        const auto p=view.project(tri[0]),q=view.project(tri[1]),r=view.project(tri[2]);
        if (!p.in_front || !q.in_front || !r.in_front) return {};
        // Extrapolating the rectangle over each triangle is conservative for
        // every affine mapping, including rotated and mirrored faces.
        for (double u:{u0,u1}) for (double v:{v0,v1}) {
            const double s=((u-a.u)*cv-(v-a.v)*cu)/det,t=((v-a.v)*bu-(u-a.u)*bv)/det;
            const double x=p.x+(q.x-p.x)*s+(r.x-p.x)*t, y=p.y+(q.y-p.y)*s+(r.y-p.y)*t;
            if (!std::isfinite(x) || !std::isfinite(y)) return {};
            left=std::min(left,x); right=std::max(right,x);
            top=std::min(top,y); bottom=std::max(bottom,y);
        }
    }
    if (left>=right || top>=bottom) return {};
    // Two extra pixels for the local depth neighborhood (e.g. ink outlines).
    const int x=int(std::max(0.,std::floor(left)-4)), y=int(std::max(0.,std::floor(top)-4));
    const int w=int(std::min(double(extent.width),std::ceil(right)+4))-x;
    const int h=int(std::min(double(extent.height),std::ceil(bottom)+4))-y;
    if (w<=0 || h<=0 || 2LL*w*h>=1LL*extent.width*extent.height) return {};
    return RenderRect{x,y,w,h};
}

class WebProjection {
    // Immutable sampler topology. Positions and active cameras come from
    // the candidate frame, never from the last presented picking snapshot.
    struct WebReceiver { std::size_t slot; std::vector<std::size_t> faces; };
    std::vector<WebReceiver> webReceivers;
public:
    void index(const Live& live) {
        if (!live.web || live.spatialSlots.empty()) return;
        const auto& scene=live.rich->scene;
        // A secondary capture can consume the texture outside the main view.
        if (!scene.camera_textures.empty() || live.textureResidency || !scene.reflection_probes.empty() ||
            !scene.particles.empty()) return;
        for (auto slot : live.spatialSlots) {
            WebReceiver receiver{slot,{}};
            for (std::size_t i=0;i<scene.triangles.size();++i) {
                const auto& shader=scene.materials[scene.triangles[i].material].shader;
                if (!shader || !shader->code) continue;
                for (std::size_t j=0;j<shader->code->spatial_samplers.size();++j)
                    if (static_cast<std::size_t>(shader->spatial_textures[j])==slot) {
                        receiver.faces.push_back(i);
                        break;
                    }
            }
            if (!receiver.faces.empty()) webReceivers.push_back(std::move(receiver));
        }
    }

    bool web_in_view(const Live& live,const WebReceiver& receiver,const std::vector<Triangle>& geometry,
                     const CameraView& view) const {
        const auto& scene=live.rich->scene;
        if (geometry.size()!=scene.triangles.size()) return true;
        const auto extent=view.viewport();
        for (auto i : receiver.faces) {
            const auto& face=scene.triangles[i];
            if (!(face.render_layers & view.cull_mask())) continue;
            // Unknown GPU displacement cannot be bounded by the source mesh.
            if (face.point_count || uses_shader_vertex(scene.materials[face.material])) return true;
            // Reject only when all three vertices lie outside a common clip
            // plane. Includes a pixel of margin for jitter and rounding.
            unsigned outside=63;
            for (const auto& p : geometry[i]) {
                const auto c=view.clip(p);
                const auto margin=std::max(1.0,std::abs(c.w));
                const double x=c.w+margin*2/extent.width, y=c.w+margin*2/extent.height;
                const double z=c.w+margin*1e-5;
                outside &= (c.x < -x ? 1u : 0u) | (c.x > x ? 2u : 0u) |
                           (c.y < -y ? 4u : 0u) | (c.y > y ? 8u : 0u) |
                           (c.z < -z ? 16u : 0u) | (c.z > z ? 32u : 0u);
            }
            if (!outside) return true;
        }
        return false;
    }

    template<class Visible>
    bool ready(Live& live, Visible&& visible) const {
        bool ready=true;
        for (const auto& receiver:webReceivers)
            ready &= live.web->sample(live.rich->canvas.quads.size()+receiver.slot,visible(receiver));
        return ready;
    }

    std::optional<RenderRect> damage(const Live& live,const WebTextureFrames& frames,
            const std::vector<Triangle>& geometry,const CameraView& view,
            const std::shared_ptr<const CanvasRgbaFrame>& previous) const {
        if (!previous || !live.overlayPickRanges.empty() || !live.embeddedPanels.empty() ||
            live.renderOptions.temporal_aa || live.renderOptions.directional_shadows ||
            webReceivers.size()!=1 || live.spatialSlots.size()!=1 || live.webLocality.empty()) return {};
        const auto& receiver=webReceivers.front();
        const auto& current=frames[receiver.slot];
        if (!current || current==previous) return {};
        const auto& scene=live.rich->scene;
        const auto& rule=live.webLocality.at(receiver.slot);
        auto it=std::find_if(scene.shader_globals.begin(),scene.shader_globals.end(),
            [&](const auto& g){return g.name==rule.name;});
        if (it==scene.shader_globals.end() || it->scalar!=ShaderScalar::Float ||
            it->components!=4 || it->columns!=1 || it->source_color) return {};
        for (int i=0;i<4;++i) if (it->value.real(i)!=rule.value[i]) return {};
        for (const auto& m:scene.materials) if (m.shader && m.shader->code) {
            const auto& code=*m.shader->code;
            if (code.reads_screen() || code.reads_normal_roughness() ||
                code.spatial_skin_diffusion || code.spatial_streaming_feedback) return {};
        }
        return project_web_damage(scene,geometry,view,receiver.faces,receiver.slot,*previous,*current);
    }
};
} // namespace domiro::player
