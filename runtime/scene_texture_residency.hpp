// SPDX-License-Identifier: MIT
#pragma once

#include "scene_camera_texture.hpp"
#include <array>
#include <cmath>
#include <cstring>
#include <memory>

namespace domiro {

// Generated once from the decoded, digest-verified package bytes. Level zero
// stays in SceneTexture; lower levels can be shared by both view sessions.
inline std::shared_ptr<const std::vector<Frame>> build_resident_mips(const SceneTexture& texture) {
    static const auto color=[](double t) {
        return t<=.04045 ? t/12.92 : std::pow((t+.055)/1.055,2.4);
    };
    static const auto linear=[] {
        std::array<double,256> values{};
        for (int i=0;i<256;++i) values[i]=color(i/255.0);
        return values;
    }();
    static const auto thresholds=[] {
        std::array<double,255> values{};
        for (int i=0;i<255;++i) values[i]=color((i+.5)/255.0);
        return values;
    }();
    auto tail=std::make_shared<std::vector<Frame>>();
    int width=texture.width,height=texture.height;
    const Pixel* pixels=texture.pixels.data();
    while (width>1 || height>1) {
        const int w=std::max(1,width/2),h=std::max(1,height/2);
        auto& next=tail->emplace_back(Frame{w,h,std::vector<Pixel>(std::size_t(w)*h)});
        for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
            const int x0=x*width/w,x1=(x+1)*width/w,y0=y*height/h,y1=(y+1)*height/h;
            const int count=(x1-x0)*(y1-y0);
            double b=0,g=0,r=0;
            int a=0;
            for (int sy=y0;sy<y1;++sy) for (int sx=x0;sx<x1;++sx) {
                const auto p=pixels[std::size_t(sy)*width+sx];
                b+=linear[p.b]; g+=linear[p.g]; r+=linear[p.r]; a+=p.a;
            }
            const auto encode=[&](double value) {
                return static_cast<std::uint8_t>(std::upper_bound(thresholds.begin(),thresholds.end(),value/count)-thresholds.begin());
            };
            next.pixels[std::size_t(y)*w+x]={encode(b),encode(g),encode(r),static_cast<std::uint8_t>((a+count/2)/count)};
        }
        width=w; height=h; pixels=next.pixels.data();
    }
    return tail;
}

struct TextureResidencyFrame {
    struct MipView { int width,height; const Pixel* pixels; };
    static constexpr unsigned absent=255;
    static constexpr int coarse_extent=64;

    explicit TextureResidencyFrame(const RenderScene& scene) : scene_(scene) {
        sizes_.fill(absent);
        for (std::size_t i=0;i<scene.textures.size();++i) {
            const auto& t=scene.textures[i];
            if (!t.camera_resident) continue;
            if (i>=sizes_.size() || slots_.size()>=max_resident_textures || t.camera_capture || t.drawable ||
                t.width<=0 || t.height<=0 || std::max(t.width,t.height)>max_resident_texture_extent ||
                t.pixels.size()!=std::size_t(t.width)*t.height || !t.resident_mips)
                throw std::invalid_argument("invalid immutable camera-resident texture data");
            sizes_[i]=unsigned(slots_.size());
            unsigned coarse=0;
            for (int e=std::max(t.width,t.height);e>coarse_extent;e/=2) ++coarse;
            slots_.push_back({coarse});
        }
    }

    // Camera feeds contribute to one union before the next logical frame.
    void publish(std::size_t index,std::uint32_t encoded) {
        if (!encoded || index>=sizes_.size() || sizes_[index]==absent) return;
        auto& slot=slots_[sizes_[index]];
        slot.feedback=std::max(slot.feedback,encoded);
    }
    unsigned mip(std::size_t slot) const {
        const auto i=sizes_.at(slot);
        return i==absent ? absent : slots_[i].current;
    }
    unsigned count(std::size_t slot) const { return unsigned(scene_.textures.at(slot).resident_mips->size())+1; }
    MipView level(std::size_t slot,unsigned absolute) const {
        const auto& texture=scene_.textures.at(slot);
        if (!absolute) return {texture.width,texture.height,texture.pixels.data()};
        const auto& f=texture.resident_mips->at(absolute-1);
        return {f.width,f.height,f.pixels.data()};
    }
    bool empty() const { return slots_.empty(); }
    bool pending() const {
        if (pending_) return true;
        for (std::size_t i=0;i<sizes_.size();++i) {
            if (sizes_[i]==absent) continue;
            const auto& slot=slots_[sizes_[i]];
            if (slot.feedback && feedback_mip(scene_.textures[i],slot.feedback)!=slot.wanted) return true;
        }
        return false;
    }
    void reset() {
        for (auto& slot:slots_) { slot.current=absent; slot.wanted=absent; slot.feedback=0; }
        cursor_=0;
        pending_=false;
    }

    // Consume one logical frame, irrespective of how many auxiliary view
    // passes subsequently sample the selected suffixes. This policy runs on
    // current committed geometry, not bind bounds or GPU sampling feedback.
    bool advance(const CameraView* views,std::size_t views_count,bool capture) {
        if (empty()) return false;
        for (auto& slot:slots_) slot.wanted=absent;
        for (const auto& triangle:scene_.triangles) {
            if (triangle.point_count || triangle.material>=scene_.materials.size()) continue;
            const auto& material=scene_.materials[triangle.material];
            if (capture && samples_camera_texture(scene_,material)) continue;
            const auto request=[&](std::size_t index) {
                if (index>=sizes_.size() || sizes_[index]==absent) return;
                auto& slot=slots_[sizes_[index]];
                for (std::size_t j=0;slot.wanted && j<views_count;++j) {
                    const auto& view=views[j];
                    if (triangle_visible_in_camera(triangle,view))
                        slot.wanted=std::min(slot.wanted,desired(triangle,view,scene_.textures[index]));
                }
            };
            request(std::size_t(material.base_texture));
            if (material.shader && material.shader->code->spatial_streaming_feedback)
                for (const auto i:material.shader->spatial_textures) request(std::size_t(i));
        }
        for (std::size_t i=0;i<sizes_.size();++i) {
            if (sizes_[i]==absent) continue;
            auto& slot=slots_[sizes_[i]];
            if (slot.feedback && slot.wanted!=absent) slot.wanted=feedback_mip(scene_.textures[i],slot.feedback);
            slot.feedback=0;
        }
        bool changed=false;
        // Eviction has no upload cost. Initial/fresh slots get at most a 64²
        // suffix each. Skip further suffix replacement in a frame that births slots.
        bool birthed=false;
        for (auto& slot:slots_) {
            if (slot.wanted==absent && slot.current!=absent) {
                slot.current=absent; changed=true;
            } else if (slot.current==absent && slot.wanted!=absent) {
                slot.current=std::max(slot.coarse,slot.wanted); birthed=changed=true;
            }
        }
        if (!birthed) {
            // One bounded upload per logical frame. Demotion releases memory
            // first; a round-robin cursor prevents stable near slots starving.
            for (const bool shrink : {true,false}) {
                bool replaced=false;
                for (std::size_t n=0;n<slots_.size();++n) {
                    const auto i=(cursor_+n)%slots_.size();
                    auto& slot=slots_[i];
                    if (slot.wanted==absent || slot.current==slot.wanted || (slot.current<slot.wanted)!=shrink) continue;
                    slot.current=shrink ? slot.wanted : slot.current-1;
                    cursor_=(i+1)%slots_.size();
                    replaced=changed=true;
                    break;
                }
                if (replaced) break;
            }
        }
        pending_=std::any_of(slots_.begin(),slots_.end(),[](const auto& s){return s.current!=s.wanted;});
        return changed;
    }

private:
    struct Slot { unsigned coarse, current=absent, wanted=absent; std::uint32_t feedback=0; };
    const RenderScene& scene_;
    std::array<unsigned,max_scene_textures> sizes_{};
    std::vector<Slot> slots_;
    std::size_t cursor_=0;
    bool pending_=false;

    static unsigned feedback_mip(const SceneTexture& texture,std::uint32_t encoded) {
        const auto bits=~encoded;
        float squared;
        std::memcpy(&squared,&bits,sizeof(squared));
        if (!std::isfinite(squared) || squared<=0) squared=1;
        const auto lod=std::floor(std::log2(std::sqrt(double(squared))*std::min(texture.width,texture.height)));
        return unsigned(std::clamp(lod,0.0,double(texture.resident_mips->size())));
    }

    static unsigned desired(const SceneTriangle& triangle,const CameraView& view,const SceneTexture& texture) {
        // Homogeneous trivial rejection avoids requesting detail from entirely
        // off-screen geometry. Near-plane intersections conservatively ask
        // for detail; they still obey the upload cadence and allocation caps.
        std::array<ClipPoint,3> c;
        for (int i=0;i<3;++i) c[i]=view.clip(triangle.vertices[i].position);
        const auto all=[&](auto test){return std::all_of(c.begin(),c.end(),test);};
        if (all([](auto p){return p.x < -p.w;}) || all([](auto p){return p.x > p.w;}) ||
            all([](auto p){return p.y < -p.w;}) || all([](auto p){return p.y > p.w;}) ||
            all([](auto p){return p.z < -p.w;}) || all([](auto p){return p.z > p.w;})) return absent;
        if (std::any_of(c.begin(),c.end(),[](auto p){return p.w<=0 || p.z>p.w;})) return 0;
        const auto viewport=view.viewport();
        auto ratio=std::numeric_limits<double>::infinity();
        bool nonempty=false;
        for (int i=0;i<3;++i) {
            const int j=(i+1)%3;
            const double dx=(c[j].x/c[j].w-c[i].x/c[i].w)*viewport.width*.5;
            const double dy=(c[j].y/c[j].w-c[i].y/c[i].w)*viewport.height*.5;
            const double edge=std::hypot(dx,dy);
            if (!(edge>1e-6)) continue;
            nonempty=true;
            const auto a=triangle.vertices[i].uv,b=triangle.vertices[j].uv;
            const double u=(double(b.u)-a.u)*texture.width,v=(double(b.v)-a.v)*texture.height;
            ratio=std::min(ratio,std::max(1.0,std::hypot(u,v))/edge);
        }
        if (!nonempty) return absent;
        if (!(ratio>1)) return 0;
        const unsigned cap=unsigned(texture.resident_mips->size());
        return unsigned(std::min(double(cap),std::floor(std::log2(ratio))));
    }
};

inline bool spatial_streaming_enabled(const RenderScene& scene) {
    return std::any_of(scene.textures.begin(),scene.textures.end(),[](const auto& t){return t.streaming_feedback;});
}

// Fixed waterline per retained renderer, independent of viewport pixels.
// One GPU word per compiled material, then reduce its eligible sampler slots.
struct StreamingFeedbackRows {
    static constexpr unsigned limit=64, absent=255;
    explicit StreamingFeedbackRows(const RenderScene& scene) : rows_(scene.materials.size(),absent) {
        for (std::size_t i=0;i<scene.materials.size();++i) {
            const auto& m=scene.materials[i];
            if (!m.shader || !m.shader->code->spatial_streaming_feedback) continue;
            if (count_==limit) throw std::invalid_argument("STREAMING_LOD supports at most 64 material instances");
            materials_[count_]=i;
            rows_[i]=static_cast<std::uint8_t>(count_++);
        }
    }
    unsigned count() const { return count_; }
    unsigned row(std::size_t slot) const { return slot<rows_.size()?rows_[slot]:absent; }
    void publish(const RenderScene& scene,TextureResidencyFrame& plan,unsigned row,std::uint32_t encoded) const {
        if (!encoded) return;
        const auto& m=scene.materials[materials_[row]];
        for (const auto index:m.shader->spatial_textures)
            if (index>=0 && scene.textures[index].streaming_feedback) plan.publish(std::size_t(index),encoded);
    }
private:
    std::vector<std::uint8_t> rows_;
    std::array<std::size_t,limit> materials_{};
    unsigned count_=0;
};

} // namespace domiro
