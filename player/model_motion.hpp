// SPDX-License-Identifier: MIT
#pragma once
#include "../behavior-session/behavior_position.hpp"
#include "presentation.hpp"
#include "scene.hpp"
#include "scene_hierarchy.hpp"
#include <set>
namespace domiro::player {
// Translation is relative to the authored world transform, applied to freshly
// evaluated pose geometry. Never integrate deltas back into the base mesh.
class ModelMotion {
    struct Range{std::string id;size_t begin,end;DomiroJsPosition origin;bool grabbed=false;};
    std::vector<Range> ranges_;
    std::vector<Triangle> result_;
    std::vector<DomiroJsPosition> current_;
    std::vector<DomiroJsPosition> worldDelta_;
    std::map<std::string,size_t,std::less<>> slots_;
public:
    const SceneHierarchy hierarchy;
    ModelMotion(const Json& manifest,size_t count):hierarchy(manifest,count){
        const bool scripted=manifest.contains("behavior")||manifest.contains("nativeFrame");
        if(!manifest.contains("behaviorModels")){check(!scripted,"missing behavior occurrence ranges");return;}
        check(scripted,"unexpected behavior model ranges");
        const auto& rows=manifest.at("behaviorModels");check(rows.is_array()&&rows.size()<=64,"invalid behavior model inventory");std::set<std::string> seen;size_t index=0;
        for(const auto& row:rows){keys(row,{"id","triangleOffset","triangleCount","translation"});const auto name=id(row.at("id"));check(seen.insert(name).second,"duplicate behavior model");const auto offset=row.at("triangleOffset").get<size_t>(),n=row.at("triangleCount").get<size_t>();check(offset==index&&n<=count-index,"invalid behavior range");const auto& tr=row.at("translation");check(tr.is_array()&&tr.size()==3,"invalid model origin");auto v=tr.get<std::array<double,3>>();for(auto x:v)check(std::isfinite(x),"nonfinite origin");ranges_.push_back({name,index,index+n,{v[0],v[1],v[2]}});index+=n;}
        check(index==count,"incomplete behavior model ranges");
        for(size_t i=0;i<ranges_.size();++i){slots_.emplace(ranges_[i].id,i);current_.push_back(ranges_[i].origin);}
        worldDelta_.resize(ranges_.size());
        if(!hierarchy.nodes().empty()){
            check(hierarchy.nodes().size()==ranges_.size(),"hierarchy and behavior occurrence counts differ");
            for(size_t i=0;i<ranges_.size();++i){
                const auto& h=hierarchy.nodes()[i];const auto& r=ranges_[i];
                check(h.id==r.id&&h.offset==r.begin&&h.count==r.end-r.begin,"hierarchy and behavior occurrences differ");
            }
        }
    }
    // Playback already translated the mesh. Readers see the absolute position,
    // but composing the same translation through a script would move it twice.
    DomiroJsPosition observeGrab(const std::string& id,double x,double y,double z){
        auto& r=ranges_.at(slots_.at(id));
        r.grabbed=true;
        return {r.origin.x+x,r.origin.y+y,r.origin.z+z};
    }
    void compose(const std::vector<Triangle>& base,const std::vector<BehaviorPosition>* js,const std::vector<BehaviorPosition>* native){
        if(js){
            check(js->size()==ranges_.size(),"behavior geometry inventory mismatch");
            for(size_t i=0;i<js->size();++i){
                check(js->at(i).id==ranges_[i].id,"behavior model order mismatch");
                current_[i]=ranges_[i].grabbed?ranges_[i].origin:js->at(i).position;
            }
        }
        if(native)for(const auto& row:*native)current_.at(slots_.at(row.id))=row.position;
        for(size_t i=0;i<ranges_.size();++i){const auto& o=ranges_[i].origin;const auto& p=current_[i];
            worldDelta_[i]={p.x-o.x,p.y-o.y,p.z-o.z};}
        for(auto i:hierarchy.order()){
            const auto parent=hierarchy.nodes()[i].parent;if(parent==SceneHierarchy::root)continue;
            auto& d=worldDelta_[i];const auto& p=worldDelta_[parent];d.x+=p.x;d.y+=p.y;d.z+=p.z;
        }
        // Controllers often animate uniforms or UI only. In that case the
        // already published pose is also the final world-space geometry.
        if (std::none_of(worldDelta_.begin(),worldDelta_.end(),[](const auto& d) {
                return d.x!=0 || d.y!=0 || d.z!=0;
            })) {
            result_.clear();
            return;
        }
        result_.resize(base.size());
        for(size_t i=0;i<ranges_.size();++i){const auto& r=ranges_[i];const auto& d=worldDelta_[i];
            for(size_t j=r.begin;j<r.end;++j)for(size_t k=0;k<3;++k){const auto& p=base[j][k];Vec3 next{float(p.x+d.x),float(p.y+d.y),float(p.z+d.z)};check(std::isfinite(next.x)&&std::isfinite(next.y)&&std::isfinite(next.z),"behavior motion outside render range");result_[j][k]=next;}
        }
    }
    Vec3 addMotion(Vec3 point,std::string_view id)const{
        if(const auto it=slots_.find(id);it!=slots_.end()){const auto& d=worldDelta_[it->second];
            return {float(point.x+d.x),float(point.y+d.y),float(point.z+d.z)};}
        return point;
    }
    void composeShaderFrames(RenderScene& draw) const {
        auto range = ranges_.begin();
        for (auto& model : draw.models) {
            while (range != ranges_.end() && range->end <= model.first_triangle) ++range;
            if (range == ranges_.end()) break;
            const auto& d = worldDelta_[range-ranges_.begin()];
            auto& r = model.world_from_model;
            r[3] += d.x; r[7] += d.y; r[11] += d.z;
        }
        for (std::size_t i=0;i<draw.particle_collision_models.size();++i) {
            if (const auto it=slots_.find(draw.particle_collision_models[i].instance);it!=slots_.end()) {
                const auto& d=worldDelta_[it->second];
                auto& r=draw.particle_collision_pose[i].world;
                r[3]+=d.x; r[7]+=d.y; r[11]+=d.z;
            }
        }
    }
    bool translated() const noexcept {return !result_.empty();}
    const std::vector<Triangle>& geometry(const std::vector<Triangle>& base) const noexcept {
        return translated() ? result_ : base;
    }
};
}
