// SPDX-License-Identifier: MIT
#pragma once

#include "particle_collision_model.hpp"
#include "vulkan_device.hpp"
#include <cstring>
#include <numeric>

namespace domiro::vk {
// Stable packed preorder. Rigid meshes touch only their seven root rows on
// motion. Deformed meshes retain the same ordinal topology and refit only on
// changed committed corners. No readback or repacking for a repeated pose.
class ParticleModelCollision {
    using Row=std::array<float,4>;
    static constexpr std::size_t root_rows=7;
    struct Slot {
        std::uint32_t first, count;
        bool deformed;
        std::size_t start=0, end=0, vertices=0;
        std::vector<std::uint32_t> order;
        std::vector<Triangle> previous;
        std::optional<ParticleCollisionPose> pose;
    };
    std::vector<Slot> slots;
    std::vector<Row> rows;
    Buffer storage;

    static Row point(Vec3 p) { return {p.x,p.y,p.z,0.f}; }
    static Row axis(const ParticleModelAffine& a,std::size_t r) {
        return {float(a[r]),float(a[r+1]),float(a[r+2]),float(a[r+3])};
    }
    static bool equal(Vec3 a,Vec3 b) {return a.x==b.x && a.y==b.y && a.z==b.z;}
    static float midpoint(const Triangle& t,std::size_t k) {
        return (point(t[0])[k]+point(t[1])[k]+point(t[2])[k])/3.f;
    }
    static void include(Row& lo,Row& hi,Row minimum,Row maximum) {
        for (unsigned k=0;k<3;++k) {lo[k]=std::min(lo[k],minimum[k]);hi[k]=std::max(hi[k],maximum[k]);}
    }
    void bounds(std::size_t node,std::uint32_t first,std::uint32_t last,const Slot& s,const std::vector<Triangle>& triangles) {
        auto& lo=rows[node];auto& hi=rows[node+1];
        std::fill_n(lo.begin(),3,std::numeric_limits<float>::infinity());
        std::fill_n(hi.begin(),3,-std::numeric_limits<float>::infinity());
        for (auto i=first;i<last;++i) for (auto p : triangles[s.order[i]]) {const auto v=point(p);include(lo,hi,v,v);}
    }
    void build(Slot& s,const std::vector<Triangle>& triangles,std::uint32_t first,std::uint32_t last) {
        const auto node=rows.size();rows.resize(node+2);
        bounds(node,first,last,s,triangles);
        if (last-first==1) {
            rows[node+1][3]=float(s.vertices+3*first);
        } else {
            unsigned axis=0;
            for (unsigned k=1;k<3;++k) if (rows[node+1][k]-rows[node][k]>rows[node+1][axis]-rows[node][axis]) axis=k;
            const auto middle=first+(last-first)/2;
            std::nth_element(s.order.begin()+first,s.order.begin()+middle,s.order.begin()+last,[&](auto a,auto b){
                const auto x=midpoint(triangles[a],axis),y=midpoint(triangles[b],axis);
                return x==y?a<b:x<y;
            });
            build(s,triangles,first,middle);
            build(s,triangles,middle,last);
        }
        rows[node][3]=float(rows.size());
    }
    void upload(std::size_t first,std::size_t end) {
        std::memcpy(static_cast<unsigned char*>(storage.mapped)+first*sizeof(Row),rows.data()+first,(end-first)*sizeof(Row));
    }
    bool refit(Slot& s,const std::vector<SceneTriangle>& triangles) {
        bool dirty=false;
        for (std::size_t k=0;k<s.count;++k) {
            auto& stored=s.previous[s.order[k]];
            const auto& current=triangles.at(s.first+s.order[k]).vertices;
            bool changed=false;
            for (unsigned j=0;j<3;++j) changed|=!equal(stored[j],current[j].position);
            if (!changed) continue;
            for (unsigned j=0;j<3;++j) {
                stored[j]=particle_model_point(particle_identity,current[j].position);
                rows[s.vertices+3*k+j]=point(stored[j]);
            }
            dirty=true;
        }
        if (!dirty) return false;
        for (auto node=s.end;node>s.start;) {
            node-=2;
            auto& lo=rows[node];auto& hi=rows[node+1];
            std::fill_n(lo.begin(),3,std::numeric_limits<float>::infinity());
            std::fill_n(hi.begin(),3,-std::numeric_limits<float>::infinity());
            if (hi[3]!=0.f) {
                for (unsigned j=0;j<3;++j) {const auto v=rows[std::size_t(hi[3])+j];include(lo,hi,v,v);}
            } else {
                const auto left=node+2, right=std::size_t(rows[left][3]);
                include(lo,hi,rows[left],rows[left+1]);include(lo,hi,rows[right],rows[right+1]);
            }
        }
        upload(s.start,s.vertices+3*s.count);
        return true;
    }
public:
    void init(Device& d,const RenderScene& scene) {
        if (scene.particle_collision_models.size()>max_particle_collision_models ||
            scene.particle_collision_models.size()!=scene.particle_collision_pose.size())
            throw std::invalid_argument("invalid particle collider pose inventory");
        if (scene.particle_collision_models.empty()) {
            storage=d.buffer(sizeof(Row),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            return;
        }
        rows.resize(root_rows*max_particle_collision_models);
        for (const auto& m : scene.particle_collision_models) {
            Slot s{m.first,m.count,m.deformed};
            if (!m.local || m.local->size()!=m.count || !m.count) throw std::invalid_argument("missing particle collider bind mesh");
            if (s.deformed) {
                s.previous.resize(m.count);
                for (std::size_t t=0;t<m.count;++t) for (unsigned j=0;j<3;++j)
                    s.previous[t][j]=particle_model_point(particle_identity,scene.triangles.at(m.first+t).vertices[j].position);
            }
            const auto& triangles=s.deformed?s.previous:*m.local;
            s.order.resize(m.count);std::iota(s.order.begin(),s.order.end(),0u);
            s.start=rows.size();s.vertices=s.start+(2*m.count-1)*2;
            build(s,triangles,0,m.count);
            s.end=rows.size();
            for (auto t : s.order) for (auto p : triangles[t]) rows.push_back(point(p));
            if (!s.deformed) s.order={};
            slots.push_back(std::move(s));
        }
        if (rows.size()*sizeof(Row)>d.properties.limits.maxStorageBufferRange)
            throw std::runtime_error("Vulkan particle collision buffer exceeds device storage range");
        storage=d.buffer(rows.size()*sizeof(Row),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        upload(0,rows.size());
        prepare(scene);
    }
    VkDescriptorBufferInfo descriptor() const {return {storage.buffer,0,storage.size};}
    void prepare(const RenderScene& scene) {
        if (slots.size()!=scene.particle_collision_pose.size()) throw std::logic_error("particle collider inventory changed");
        bool dirty=false;
        for (std::size_t i=0;i<slots.size();++i) {
            auto& s=slots[i];
            const auto& current=scene.particle_collision_pose[i];
            const auto m=s.deformed?particle_identity:current.world;
            if (!s.pose || s.pose->active!=current.active || s.pose->world!=m) {
                const auto r=i*root_rows;
                const auto inv=particle_model_inverse(m);
                if (current.active && !inv) throw std::invalid_argument("committed particle collider affine is outside collision range or singular");
                rows[r]={float(s.start),current.active?float(s.end):float(s.start),0,0};
                if (current.active) for (std::size_t j=0;j<3;++j) {
                    rows[r+1+j]=axis(*inv,4*j);rows[r+4+j]=axis(m,4*j);
                }
                upload(r,r+root_rows);dirty=true;
                s.pose=ParticleCollisionPose{m,current.active};
            }
            if (current.active && s.deformed) dirty|=refit(s,scene.triangles);
        }
        if (dirty) storage.flush();
    }
};
} // namespace domiro::vk
