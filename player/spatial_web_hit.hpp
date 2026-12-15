// SPDX-License-Identifier: MIT
#pragma once
#include "scene.hpp"
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>

namespace domiro::player {
struct SpatialWebHit {
    std::size_t texture;
    float x, y;
};

namespace spatial_web_detail {
// Source-order blocks, not a per-frame BVH. Only refit a block when a pick
// needs it and its presented positions have changed. In particular a miss on
// the web geometry never touches the (usually much larger) occluder geometry.
struct Block {
    std::size_t first, end;
    std::uint32_t layers;
    ShaderCullMode cull;
    std::uint64_t pose = 0;
    Vec3 lo{}, hi{};

    template<class Relative>
    bool possible(const std::vector<Triangle>& geometry, std::uint64_t current, const Relative& relative) {
        if (end-first<8) return true;
        if (pose!=current) {
            pose=current;
            lo=hi=geometry[first][0];
            for (auto i=first;i<end;++i) for (const auto& p:geometry[i]) {
                lo.x=std::min(lo.x,p.x); lo.y=std::min(lo.y,p.y); lo.z=std::min(lo.z,p.z);
                hi.x=std::max(hi.x,p.x); hi.y=std::max(hi.y,p.y); hi.z=std::max(hi.z,p.z);
            }
        }
        if (lo.x==hi.x && lo.y==hi.y && lo.z==hi.z) return false; // masked lifecycle range
        // Each sample-relative clip half-space is affine, even when the box
        // straddles the eye. Reject only if all eight corners are outside it.
        // Leave near/far boundary rounding to the exact depth calculation.
        unsigned outside=15;
        for (unsigned k=0;k<8 && outside;++k) {
            const auto p=relative(Vec3{k&1 ? hi.x : lo.x,k&2 ? hi.y : lo.y,k&4 ? hi.z : lo.z});
            outside&=(p.x<0 ? 1u : p.x>0 ? 2u : 0u) | (p.y<0 ? 4u : p.y>0 ? 8u : 0u);
        }
        return !outside;
    }
};

struct Index {
    std::vector<Block> pages, solids;
    std::uint64_t pose=0;

    // Material bindings, layers and primitive types are fixed for a Run.
    void build(const RenderScene& scene) {
        for (std::size_t i=0;i<scene.triangles.size();) {
            const auto& face=scene.triangles[i];
            const auto first=i++;
            while (i<scene.triangles.size() && i-first<96) {
                const auto& next=scene.triangles[i];
                if (next.material!=face.material || next.render_layers!=face.render_layers ||
                    next.point_count!=face.point_count) break;
                ++i;
            }
            if (face.point_count || !face.render_layers) continue;
            const auto& material=scene.materials[face.material];
            const auto& shader=material.shader;
            const auto* code=shader ? shader->code.get() : nullptr;
            if (shadow_composite(material) || (code && code->occlusion_visual_only())) continue;
            bool web=false;
            if (code) for (std::size_t j=0;j<code->spatial_samplers.size();++j) {
                const auto slot=static_cast<std::size_t>(shader->spatial_textures[j]);
                if (slot<scene.textures.size() && !scene.textures[slot].web_id.empty()) { web=true; break; }
            }
            (web ? pages : solids).push_back({first,i,face.render_layers,code ? code->cull : ShaderCullMode::Disabled});
        }
    }
};

// Geometry and camera belong to the same presentation. Scene rows supply only
// topology, material and UV0. Fragment discard/alpha and authored vertex or UV
// warps cannot be reconstructed here: ordinary triangles occlude as solid faces.
inline std::optional<SpatialWebHit> trace(const RenderScene& scene,
        const std::vector<Triangle>& geometry, const CameraView& view, double x, double y,
        std::size_t requiredTexture, Index* index) {
    const auto viewport=view.viewport();
    if (geometry.size()!=scene.triangles.size() || !(x>=0 && x<viewport.width && y>=0 && y<viewport.height))
        return std::nullopt;
    const double sx=2*x/viewport.width-1, sy=1-2*y/viewport.height;
    const auto relative=[&](Vec3 p) {
        auto c=view.clip(p);
        c.x-=sx*c.w;
        c.y-=sy*c.w;
        return c;
    };
    const auto edge=[](const ClipPoint& a,const ClipPoint& b) { return a.x*b.y-a.y*b.x; };
    std::size_t nearest=SIZE_MAX;
    double depth=-1, u=0, v=0;
    const auto test=[&](std::size_t i,ShaderCullMode cull) {
        const auto& tri=geometry[i];
        const auto a=relative(tri[0]), b=relative(tri[1]), c=relative(tri[2]);
        // Solve sum(weight * (clip.xy - sample * clip.w)) == 0 directly.
        // These are pre-divide barycentrics, including across the near plane.
        const double wa=edge(b,c), wb=edge(c,a), wc=edge(a,b);
        if (!((wa>=0 && wb>=0 && wc>=0) || (wa<=0 && wb<=0 && wc<=0))) return false;
        const double sum=wa+wb+wc;
        if (!sum) return false;
        // Authored spatial passes use clockwise fronts in Y-up clip space.
        if (sum>0 ? cull==ShaderCullMode::Back : cull==ShaderCullMode::Front) return false;
        const double w=wa*a.w+wb*b.w+wc*c.w;
        if (!(sum>0 ? w>0 : w<0)) return false;
        const double z=(wa*a.z+wb*b.z+wc*c.z)/w;
        // Reversed Z, near = +1. Later source rows win ties even when
        // visited out of order (pages first, then ordinary blockers).
        if (!(z>=depth && z<=1) || (z==depth && nearest!=SIZE_MAX && i<nearest)) return false;
        depth=z;
        nearest=i;
        const auto& vertices=scene.triangles[i].vertices;
        u=(wa*vertices[0].uv.u+wb*vertices[1].uv.u+wc*vertices[2].uv.u)/sum;
        v=(wa*vertices[0].uv.v+wb*vertices[1].uv.v+wc*vertices[2].uv.v)/sum;
        return true;
    };
    if (index) {
        const auto visit=[&](Block& block,bool blocker) {
            if (!(block.layers & view.cull_mask()) || !block.possible(geometry,index->pose,relative)) return false;
            for (auto i=block.first;i<block.end;++i) if (test(i,block.cull) && blocker) return true;
            return false;
        };
        for (auto& block:index->pages) visit(block,false);
        if (nearest==SIZE_MAX) return std::nullopt;
        for (auto& block:index->solids) if (visit(block,true)) return std::nullopt;
    } else {
        for (std::size_t i=0;i<geometry.size();++i) {
            const auto& face=scene.triangles[i];
            if (face.point_count || !(face.render_layers & view.cull_mask())) continue;
            const auto& material=scene.materials[face.material];
            const auto* code=material.shader ? material.shader->code.get() : nullptr;
            if (shadow_composite(material) || (code && code->occlusion_visual_only())) continue;
            test(i,code ? code->cull : ShaderCullMode::Disabled);
        }
    }
    // Resolve the sampler only after visibility: a non-web mesh (or another
    // page outside the active island) must never expose a page behind it.
    if (nearest==SIZE_MAX || !std::isfinite(u) || !std::isfinite(v)) return std::nullopt;
    const auto& shader=scene.materials[scene.triangles[nearest].material].shader;
    if (!shader || !shader->code) return std::nullopt;
    std::optional<SpatialWebHit> result;
    const auto& samplers=shader->code->spatial_samplers;
    for (std::size_t i=0;i<samplers.size();++i) {
        const auto slot=static_cast<std::size_t>(shader->spatial_textures[i]);
        if (slot>=scene.textures.size() || (requiredTexture!=SIZE_MAX && requiredTexture!=slot)) continue;
        const auto& texture=scene.textures[slot];
        if (texture.web_id.empty()) continue;
        if (result && result->texture!=slot) return std::nullopt; // ambiguous without an explicit gate
        const auto pixel=[&](double value,int extent) {
            if (samplers[i].repeat) value-=std::floor(value);
            return static_cast<float>(std::clamp(value*extent,0.0,double(extent-1)));
        };
        result=SpatialWebHit{slot,pixel(u,texture.width),pixel(v,texture.height)};
    }
    return result;
}
} // namespace spatial_web_detail

inline std::optional<SpatialWebHit> spatialWebHit(const RenderScene& scene,
        const std::vector<Triangle>& geometry, const CameraView& view, double x, double y,
        std::size_t requiredTexture=SIZE_MAX) {
    return spatial_web_detail::trace(scene,geometry,view,x,y,requiredTexture,nullptr);
}

// One per surface. Neither the mutable simulation pose nor a recycled raw
// address identifies the image under the cursor. Cache misses as well as hits
// for the common WM_SETCURSOR / WM_MOUSEMOVE pair.
class SpatialWebPicker {
    spatial_web_detail::Index index_;
    std::weak_ptr<const std::vector<Triangle>> geometry_;
    CameraView::ProjectionRows projection_{};
    Viewport viewport_{};
    std::uint32_t mask_=0;
    double x_=0, y_=0;
    std::size_t required_=SIZE_MAX;
    std::optional<SpatialWebHit> result_;
public:
    std::optional<SpatialWebHit> hit(const RenderScene& scene,
            const std::shared_ptr<const std::vector<Triangle>>& geometry, const CameraView& view,
            double x, double y, std::size_t requiredTexture) {
        if (!geometry) return std::nullopt;
        const auto viewport=view.viewport();
        const auto projection=view.projection_rows();
        if (geometry_.lock()!=geometry) {
            if (!index_.pose) index_.build(scene);
            ++index_.pose;
            geometry_=geometry;
        } else if (x==x_ && y==y_ && requiredTexture==required_ && mask_==view.cull_mask() &&
                   viewport.width==viewport_.width && viewport.height==viewport_.height && projection==projection_) {
            return result_;
        }
        x_=x; y_=y; required_=requiredTexture;
        viewport_=viewport; mask_=view.cull_mask(); projection_=projection;
        result_=spatial_web_detail::trace(scene,*geometry,view,x,y,requiredTexture,&index_);
        return result_;
    }
};
} // namespace domiro::player
