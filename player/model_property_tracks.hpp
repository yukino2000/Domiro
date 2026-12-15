// SPDX-License-Identifier: MIT
#pragma once
#include "property_clip.hpp"
#include "playback.hpp"
#include "scene_hierarchy.hpp"
#include <map>

namespace domiro::player {

// One immutable bind pose and one set of retained TRS channels per model,
// shared across every clip that targets the occurrence.
class ModelPropertyTracks {
    using Target = animation::PropertyModelTarget;
    using Vector = std::array<double,3>;
    struct Model {
        Target target;
        animation::Mat4 basis, inverseBasis, parentBasis;
        std::vector<Triangle> bind, normals;
        Vector radius{};
        Vector position{}, scale{1,1,1};
        animation::Quaternion rotation{};
        bool dirty = false;
        explicit Model(const Target& t) : target(t) {}
    };
    std::map<std::string,Model,std::less<>> models_;
    bool dirty_ = false;

    static animation::Mat4 linear(const std::array<double,9>& a) {
        return {{a[0],a[1],a[2],0, a[3],a[4],a[5],0, a[6],a[7],a[8],0, 0,0,0,1}};
    }
    struct Sample {
        animation::Vec3 translation, origin;
        animation::Mat4 delta;
        animation::NormalTransform normals;
        bool shape = false;
    };
    static Sample sample(const Model& model,const Vector& position,const Vector& scale,
                         const animation::Quaternion& rotation) {
        Sample result;
        const auto& [sx,sy,sz]=scale;
        const auto& [tx,ty,tz]=position;
        const auto& pivot=model.target.pivot;
        result.translation=model.parentBasis.transformPoint({tx,ty,tz});
        result.origin={pivot[0]+result.translation.x,pivot[1]+result.translation.y,pivot[2]+result.translation.z};
        result.shape=scale!=Vector{1,1,1}||rotation.x!=0||rotation.y!=0||rotation.z!=0;
        if(result.shape)result.delta=model.basis*animation::Mat4::fromTRS({{},rotation,{sx,sy,sz}})*model.inverseBasis;
        constexpr double max=std::numeric_limits<float>::max();
        const Vector center{result.origin.x,result.origin.y,result.origin.z};
        for(std::size_t row=0;row<3;++row){
            double bound=std::abs(center[row]);
            for(std::size_t col=0;col<3;++col)bound+=std::abs(result.delta.elements[4*row+col])*model.radius[col];
            check(bound<=max,"property transform outside render coordinates");
        }
        if(result.shape){
            result.normals=result.delta.normalTransform();
            check(std::any_of(result.normals.rows.begin(),result.normals.rows.end(),[](const auto& n){
                return n.x!=0||n.y!=0||n.z!=0;
            }),"property transform normal map is singular");
        }
        return result;
    }
public:
    bool contains(std::string_view id) const { return models_.find(id) != models_.end(); }

    void bind(const animation::PropertyTarget& binding,const Json& manifest,const PlaybackScene& scene,
              const SceneAsset* rich,const SceneHierarchy& hierarchy) {
        const auto& target = std::get<Target>(binding.metadata);
        const auto offset = target.triangleOffset, count = target.triangleCount;
        auto [iter, inserted] = models_.try_emplace(binding.id,target);
        auto& model = iter->second;
        if (!inserted) {
            const auto& old = model.target;
            check(old.triangleOffset==offset && old.triangleCount==count && old.pivot==target.pivot &&
                  old.basis==target.basis && old.parentBasis==target.parentBasis,
                  "inconsistent property transform binding for model");
            return;
        }
        check(hierarchy.matchesRange(binding.id,offset,count) && !hierarchy.isParent(binding.id),
              "property transform requires the declared leaf occurrence range");
        check(scene.allowsStaticTransform(binding.id,offset,count,manifest),
              "property transform overlaps another writer or invalid range");
        for (const auto& other : models_) {
            if (&other.second==&model) continue;
            const auto& t = other.second.target;
            check(!grip_detail::overlaps({t.triangleOffset,t.triangleCount},{offset,count}),
                  "property transform model ranges overlap");
        }
        constexpr double max = std::numeric_limits<float>::max();
        for (const auto p : target.pivot) check(std::abs(p)<=max, "property transform pivot outside render coordinates");
        model.basis = linear(target.basis);
        model.inverseBasis = linear(target.inverseBasis);
        model.parentBasis = linear(target.parentBasis);
        const auto first = scene.triangles().begin()+offset;
        model.bind.assign(first,first+count);
        const auto& [x,y,z] = target.pivot;
        for (const auto& tri : model.bind) for (const auto& v : tri) {
            model.radius[0] = std::max(model.radius[0],std::abs(v.x-x));
            model.radius[1] = std::max(model.radius[1],std::abs(v.y-y));
            model.radius[2] = std::max(model.radius[2],std::abs(v.z-z));
        }
        if (rich) {
            const auto& posed = rich->scene.triangles;
            check(offset<=posed.size() && count<=posed.size()-offset,"property transform outside rich scene range");
            model.normals.resize(count);
            for (std::size_t i=0;i<count;++i) for (std::size_t j=0;j<3;++j)
                model.normals[i][j] = posed[offset+i].vertices[j].normal;
        }
    }

    animation::PropertyValue read(const animation::PropertyTarget& binding) const {
        const auto& model = models_.at(binding.id);
        if (binding.kind==animation::PropertyKind::ModelRotation) return model.rotation;
        return binding.kind==animation::PropertyKind::ModelPosition ? model.position : model.scale;
    }
    void validate(const animation::PropertyTarget& binding,const animation::PropertyValue& value)const {
        using K=animation::PropertyKind;
        const auto& model=models_.at(binding.id);
        (void)sample(model,binding.kind==K::ModelPosition?std::get<Vector>(value):model.position,
                     binding.kind==K::ModelScale?std::get<Vector>(value):model.scale,
                     binding.kind==K::ModelRotation?std::get<animation::Quaternion>(value):model.rotation);
    }

    void write(const animation::PropertyTarget& binding,const animation::PropertyValue& value) {
        auto& model = models_.at(binding.id);
        bool changed = false;
        if (binding.kind==animation::PropertyKind::ModelRotation) {
            const auto next = std::get<animation::Quaternion>(value);
            const auto old = model.rotation;
            changed = old.x!=next.x || old.y!=next.y || old.z!=next.z || old.w!=next.w;
            model.rotation = next;
        } else {
            auto& slot = binding.kind==animation::PropertyKind::ModelPosition ? model.position : model.scale;
            const auto& next = std::get<Vector>(value);
            changed = slot!=next;
            slot = next;
        }
        if (changed) model.dirty = dirty_ = true;
    }

    bool flush(PlaybackScene& scene,SceneAsset* rich) {
        if (!dirty_) return false;
        for (auto& entry : models_) {
            auto& model = entry.second;
            if (!model.dirty) continue;
            const auto pose=sample(model,model.position,model.scale,model.rotation);
            scene.applyStaticTransform(model.target.triangleOffset,model.bind,model.normals,model.target.pivot,
                                       pose.origin,pose.translation,pose.shape?&pose.delta:nullptr,pose.normals,
                                       rich?&rich->scene:nullptr);
            model.dirty = false;
        }
        dirty_ = false;
        return true;
    }
};

} // namespace domiro::player
