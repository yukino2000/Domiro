// SPDX-License-Identifier: MIT
#pragma once
#include "anchor.hpp"
#include "property_clip.hpp"
#include "views.hpp"
#include "model_property_tracks.hpp"
#include "material_uniform_bindings.hpp"
#include "shader_uniform_access.hpp"
#include "shader_host_frames.hpp"
#include "popup.hpp"
#include <tuple>

namespace domiro::player {
// Slots are bound once, then sampled on the presentation owner. Interruption
// stops the older clip as a unit; its last published values remain held.
class PropertyPlayback {
    using Kind = animation::PropertyKind;
    using Material = animation::PropertyMaterialTarget;
    using Uniform = animation::PropertyUniformTarget;
    using Panel = animation::PropertyPanelTarget;
    using PanelKey = std::pair<std::string,std::string>;
    using Destination = std::tuple<Kind,std::string,std::string,std::size_t>;
    struct PanelState {
        panel::PanelTransform value;
        bool changed=false, authored=false;
        bool snapshotMode=false, active=false, nextActive=false;
    };
    using Panels = std::map<PanelKey,PanelState>;
    struct Bound {
        Destination key;
        Panels::value_type* panel = nullptr;
        std::optional<MaterialUniformBindings::Binding> uniform;
        std::optional<ShaderHostUniformBindings::Binding> hostUniform;
        std::array<float,2>* canvasOffset = nullptr;
        bool* canvasEnabled = nullptr;
        Vec3* lightVector = nullptr;
        Camera* camera = nullptr;
    };
    struct Clip {
        animation::PropertyClip asset;
        std::vector<Destination> writes;
        std::vector<Bound> targets;
        std::vector<animation::PropertyValue> values;
        Clock::time_point start{};
        bool playing=false, loop=false;
    };
    std::map<std::string,Clip> clips_;
    std::function<void(std::string_view clip, bool completed)> ended_;
    std::vector<std::string_view> completed_;
    ModelPropertyTracks models_;
    MaterialUniformBindings uniforms_;
    ShaderHostUniformBindings shaderHosts_;
    std::function<void()> shaderGlobalsChanged_;
    Views* views_=nullptr;
    std::set<std::size_t> opacitySlots_;
    std::size_t originalMaterials_ = 0;
    bool scriptDirty_ = false;
    bool cameraOnly_ = false;
    bool hasLightTargets_ = false;
    Panels panels_;
    std::vector<Panels::value_type*> changedPanels_;
    std::vector<Panels::value_type*> activePanels_, nextActivePanels_;

    static auto pair(const Json& row, const char* message) {
        check(row.is_array()&&row.size()==2&&row[0].is_number()&&row[1].is_number(),message);
        return std::array<double,2>{row[0].get<double>(),row[1].get<double>()};
    }
    static bool presentationActive(const Panels::value_type& slot) {
        return slot.second.active&&(!slot.first.second.empty()||slot.second.snapshotMode);
    }
    void changed(Panels::value_type& slot) {
        if(!std::exchange(slot.second.changed,true))changedPanels_.push_back(&slot);
    }
    void writePanel(Panels::value_type& slot,Kind kind,const Panel& target,const animation::PropertyValue& sample) {
        auto& state=slot.second;
        auto& v=state.value;
        if(kind==Kind::PanelPosition){
            const auto [x,y]=std::get<std::array<double,2>>(sample);
            const auto space=target.travel?panel::PositionSpace::Travel:panel::PositionSpace::Relative;
            if(v.x==x&&v.y==y&&v.space==space)return;
            v.x=x;v.y=y;v.space=space;
        }else if(kind==Kind::PanelScale){
            const auto [x,y]=std::get<std::array<double,2>>(sample);
            if(v.scale_x==x&&v.scale_y==y)return;
            v.scale_x=x;v.scale_y=y;
        }else{
            const auto angle=std::get<double>(sample);
            if(v.rotation==angle)return;
            v.rotation=angle;
        }
        state.authored=true;
        changed(slot);
    }

    template<class Definitions,class RegularPanels>
    Bound bind(const animation::PropertyTarget& target,const Json& m,const PlaybackScene& scene,SceneAsset* rich,
               const SceneHierarchy& hierarchy,const Definitions& definitions,const RegularPanels& regularPanels) {
        if(const auto* lens=std::get_if<animation::PropertyCameraTarget>(&target.metadata)){
            check(views_,"camera animation requires a viewport");
            Bound result{{target.kind,target.id,{},0}};
            result.camera=&views_->animationTarget(target.id);
            check(lens->perspective==(result.camera->projection==ProjectionKind::perspective),
                  "animated camera projection mismatch");
            return result;
        }
        if(std::holds_alternative<animation::PropertyModelTarget>(target.metadata)){
            models_.bind(target,m,scene,rich,hierarchy);
            return {{target.kind,target.id,{},0}};
        }
        if(const auto* material=std::get_if<Material>(&target.metadata)){
            check(rich && material->slot<originalMaterials_&&rich->scene.materials[material->slot].blend &&
                  !shadow_composite(rich->scene.materials[material->slot]),"property opacity requires an ordinary blended material");
            check(std::any_of(rich->scene.triangles.begin(),rich->scene.triangles.end(),[&](const auto& t){
                return t.material==material->slot;
            }),"opacity property slot is not rendered");
            opacitySlots_.insert(material->slot);
            return {{target.kind,{},{},material->slot}};
        }
        if(const auto* uniform=std::get_if<Uniform>(&target.metadata)){
            if (uniform->host != animation::PropertyShaderHost::Material) {
                const auto slot=shaderHosts_.bind(target.id,*uniform);
                return {{target.kind,{},uniform->name,slot.destination},nullptr,std::nullopt,slot};
            }
            check(rich&&!scene.hasLifecycleSlot(uniform->instance),"shader uniform requires a rendered material and a fixed occurrence");
            const auto resolved=uniforms_.bind(rich->scene,hierarchy,*uniform);
            return {{target.kind,{},uniform->name,resolved.material},nullptr,resolved};
        }
        if(std::holds_alternative<animation::PropertyCanvasTarget>(target.metadata)){
            check(rich,"canvas motion requires a rendered canvas scene");
            Bound result{{target.kind,target.id,{},0}};
            const auto bindCanvas=[&](auto& values){
                const auto found=std::find_if(values.begin(),values.end(),[&](const auto& value){return value.id==target.id;});
                check(found!=values.end(),"unknown canvas motion target");
                if(animation::canvasVisibility(target.kind))result.canvasEnabled=&found->enabled;
                else result.canvasOffset=&found->offset;
                return found;
            };
            if(target.kind==Kind::CanvasLightPosition||target.kind==Kind::CanvasLightEnabled) {
                const auto found=bindCanvas(rich->canvas.lights);
                check(target.kind!=Kind::CanvasLightPosition||!found->directional,"directional canvas light has no position");
            } else bindCanvas(rich->canvas.occluders);
            return result;
        }
        if(std::holds_alternative<animation::PropertyLightTarget>(target.metadata)){
            check(rich,"light motion requires a rendered 3D scene");
            auto& lighting=rich->scene;
            auto found=std::find_if(lighting.additional_lights.begin(),lighting.additional_lights.end(),
                [&](const SceneLight& light){return light.id==target.id;});
            SceneLight* light=lighting.light.id==target.id ? &lighting.light :
                found!=lighting.additional_lights.end() ? &*found : nullptr;
            check(light,"unknown named 3D light");
            const bool position=target.kind==Kind::LightPosition;
            check(position?light->kind!=SceneLightKind::Directional:light->kind!=SceneLightKind::Omni,
                position?"directional 3D light has no position":"omni 3D light has no direction");
            Bound bound{{target.kind,target.id,{},0}};
            bound.lightVector=position?&light->position:&light->direction;
            hasLightTargets_=true;
            return bound;
        }
        const auto& panelTarget=std::get<Panel>(target.metadata);
        const bool regular=regularPanels.count(target.id)!=0;
        const bool relative=panelTarget.node.empty()&&target.kind==Kind::PanelPosition&&!panelTarget.travel;
        if(regular&&panelTarget.node.empty())check(relative,"a regular viewport child supports only relative root position");
#ifndef _WIN32
        check(regular&&relative,"this panel transform requires Windows");
#endif
        const auto& node=panelTarget.node;
        const auto definition=definitions.find(target.id);
        check(definition!=definitions.end(),"property targets an unknown panel");
        auto [slot,inserted]=panels_.try_emplace(PanelKey{target.id,node});
        if(!node.empty()){
            const auto& nodes=definition->second->nodes;
            const auto found=std::find_if(nodes.begin(),nodes.end(),[&](const auto& entry){return entry.id==node;});
            check(found!=nodes.end()&&found->parent!=panel::none,"property targets an unknown or root panel node");
            if(inserted&&found->transform)slot->second.value=*found->transform;
        }
        return {{target.kind,target.id,node,0},&*slot};
    }
    bool write(const animation::PropertyTarget& target,const Bound& bound,const animation::PropertyValue& value,SceneAsset* rich) {
        if(bound.camera){
            auto& c=*bound.camera;
            const auto& pose=std::get<animation::CameraPose>(value);
            const auto [x,y,z,w]=pose.rotation;
            const auto [a,b,d]=pose.focus;
            const double r=pose.distance;
            // Rotate camera-local +Z and +Y, not the world-space look-at endpoints.
            const Vec3 eye{float(a+2*r*(x*z+y*w)),float(b+2*r*(y*z-x*w)),float(d+r*(1-2*(x*x+y*y)))};
            const Vec3 focus{float(a),float(b),float(d)};
            const Vec3 up{float(2*(x*y-z*w)),float(1-2*(x*x+z*z)),float(2*(y*z+x*w))};
            auto& size=c.projection==ProjectionKind::perspective?c.fov_y_degrees:c.ortho_height;
            const auto same=[](Vec3 l,Vec3 r){return l.x==r.x && l.y==r.y && l.z==r.z;};
            if(same(eye,c.eye)&&same(focus,c.target)&&same(up,c.up)&&size==pose.size)return false;
            c.eye=eye;c.target=focus;c.up=up;size=pose.size;
            return true;
        }
        if(bound.panel)writePanel(*bound.panel,target.kind,std::get<Panel>(target.metadata),value);
        else if(bound.uniform)return uniforms_.write(rich->scene,*bound.uniform,std::get<animation::PropertyUniformValue>(value));
        else if(bound.hostUniform)return bound.hostUniform->write(std::get<animation::PropertyUniformValue>(value));
        else if(bound.lightVector){
            const auto [x,y,z]=std::get<std::array<double,3>>(value);
            const auto before=std::exchange(*bound.lightVector,Vec3{float(x),float(y),float(z)});
            const auto& after=*bound.lightVector;
            return before.x!=after.x||before.y!=after.y||before.z!=after.z;
        }
        else if(bound.canvasOffset){
            const auto& next=std::get<std::array<double,2>>(value);
            const std::array<float,2> offset{float(next[0]),float(next[1])};
            if(std::exchange(*bound.canvasOffset,offset)==offset)return false;
            canvas_scene::refresh_environment(rich->canvas);
            return true;
        }else if(bound.canvasEnabled){
            const bool next=std::get<animation::PropertyUniformValue::Bools>(
                std::get<animation::PropertyUniformValue>(value).discrete)[0];
            if(std::exchange(*bound.canvasEnabled,next)==next)return false;
            canvas_scene::refresh_environment(rich->canvas);
            return true;
        }
        else if(const auto* material=std::get_if<Material>(&target.metadata)){
            auto& alpha=rich->scene.materials[material->slot].base_color[3];
            const float next=float(std::get<double>(value));
            return std::exchange(alpha,next)!=next;
        }else models_.write(target,value);
        return false;
    }
public:
    void onShaderGlobalsChanged(std::function<void()> changed) {
        shaderGlobalsChanged_=std::move(changed);
    }
    void registerShaderHost(animation::PropertyShaderHost host,std::string id,const std::vector<ShaderUniform>& declarations,
                            ShaderValues& values,std::function<void()> changed={}) {
        shaderHosts_.addPacked(host,std::move(id),{},declarations,values,std::move(changed));
    }
    void registerShaderPanelNode(std::string panel,std::string node,const std::vector<ShaderUniform>& declarations,
                                 ShaderValues& values,std::function<void()> changed={}) {
        shaderHosts_.addPacked(animation::PropertyShaderHost::PanelNode,std::move(panel),std::move(node),declarations,values,
                               std::move(changed));
    }
    struct Binding {
        animation::PropertyTarget target;
    private:
        Bound bound;
        friend class PropertyPlayback;
        Binding(animation::PropertyTarget t, Bound b):target(std::move(t)),bound(std::move(b)){}
    public:
        const auto& destination()const noexcept{return bound.key;}
    };
    template<class Definitions,class RegularPanels>
    Binding bindProperty(animation::PropertyTarget target,const Json& m,const PlaybackScene& scene,SceneAsset* rich,
                         const SceneHierarchy& hierarchy,const Definitions& definitions,const RegularPanels& regularPanels) {
        auto slot=bind(target,m,scene,rich,hierarchy,definitions,regularPanels);
        return Binding(std::move(target),std::move(slot));
    }
    void validateBindings()const {
        for(const auto slot:opacitySlots_)
            check(!uniforms_.hasOverrides(slot),"material opacity conflicts with occurrence uniform overrides");
    }
    bool canWrite(const Binding& binding)const {
        return std::none_of(clips_.begin(),clips_.end(),[&](const auto& row){
            return row.second.playing&&std::binary_search(row.second.writes.begin(),row.second.writes.end(),binding.bound.key);
        });
    }
    void validateProperty(const Binding& binding,const animation::PropertyValue& value)const {
        if(std::holds_alternative<animation::PropertyModelTarget>(binding.target.metadata))
            models_.validate(binding.target,value);
    }
    auto readProperty(const Binding& binding,const SceneAsset* rich)const -> std::optional<animation::PropertyValue> {
        const auto& target=binding.target;
        const auto& bound=binding.bound;
        if(bound.uniform)return uniforms_.read(rich->scene,*bound.uniform);
        if(bound.hostUniform)return bound.hostUniform->read();
        if(bound.lightVector)return std::array<double,3>{bound.lightVector->x,bound.lightVector->y,bound.lightVector->z};
        if(bound.canvasOffset)return std::array<double,2>{(*bound.canvasOffset)[0],(*bound.canvasOffset)[1]};
        if(bound.canvasEnabled)return animation::PropertyUniformValue{{},animation::PropertyUniformValue::Bools{*bound.canvasEnabled}};
        if(const auto* material=std::get_if<Material>(&target.metadata))
            return double(rich->scene.materials[material->slot].base_color[3]);
        if(!bound.panel)return models_.read(target);
        const auto& v=bound.panel->second.value;
        if(target.kind==Kind::PanelScale)return std::array<double,2>{v.scale_x,v.scale_y};
        if(target.kind==Kind::PanelRotation)return v.rotation;
        if(std::get<Panel>(target.metadata).travel!=(v.space==panel::PositionSpace::Travel))return std::nullopt;
        return std::array<double,2>{v.x,v.y};
    }
    void writeProperty(const Binding& binding,const animation::PropertyValue& value,SceneAsset* rich) {
        scriptDirty_|=write(binding.target,binding.bound,value,rich);
    }
    bool writes(std::string_view name)const{return models_.contains(name);}
    bool writesOpacity(std::size_t slot)const{return opacitySlots_.count(slot)!=0;}
    bool writesUniform(std::size_t slot)const{return uniforms_.uses(slot);}
    bool hasLightTargets()const{return hasLightTargets_;}
    bool contains(const std::string& id)const{return clips_.count(id)!=0;}
    bool active()const{return std::any_of(clips_.begin(),clips_.end(),[](const auto& item){return item.second.playing;});}
    void onEnd(std::function<void(std::string_view,bool)> callback){ended_=std::move(callback);}
    void stop(const std::string& id){
        const auto it=clips_.find(id);
        if(it!=clips_.end()&&std::exchange(it->second.playing,false)&&ended_)ended_(it->first,false);
    }

    void setRestPanel(const std::string& name,const Json& row) {
        keys(row,{"position","scale","rotation","space"});
        check(!row.empty(),"empty panel transform");
        panel::PanelTransform v;
        const bool travel=row.contains("space");
        check(!travel||(row.at("space")=="travel"&&row.contains("position")),"travel needs a panel position");
        if(auto p=row.find("position");p!=row.end()){
            const auto [x,y]=pair(*p,"panel position needs a numeric pair");
            for(auto n:{x,y})check(travel?n>=0&&n<=1:std::abs(n)<=animation::maxPanelPositionDip,
                                  "panel position outside its coordinate space");
            v.x=x;v.y=y;
            v.space=travel?panel::PositionSpace::Travel:panel::PositionSpace::Relative;
        }
        if(auto p=row.find("scale");p!=row.end()){
            const auto [x,y]=pair(*p,"panel scale needs a numeric pair");
            for(auto n:{x,y})check(n>0&&n<=animation::maxPanelScale,"panel scale must be positive and bounded");
            v.scale_x=x;v.scale_y=y;
        }
        if(auto p=row.find("rotation");p!=row.end()){
            check(p->is_number(),"panel rotation needs numeric degrees");
            v.rotation=p->get<double>();
            check(std::abs(v.rotation)<=animation::maxPanelRotationDegrees,"panel rotation outside degree bounds");
        }
        auto& state=panels_[{name,{}}];
        state.value=v;state.authored=true;
    }
    void setPanelMode(const std::string& name,const Json& mode) {
        check(mode=="live"||mode=="snapshot","panel transformMode must be live or snapshot");
        panels_[{name,{}}].snapshotMode=mode=="snapshot";
    }
    template<class Place> void mountPanel(const std::string& name,Place&& place)const {
        for(auto it=panels_.lower_bound({name,{}});it!=panels_.end()&&it->first.first==name;++it)
            if(it->second.authored||it->second.active)place(it->first.second,it->second.value,presentationActive(*it));
    }
    void load(const Json& m,const PlaybackScene& scene,SceneAsset* rich,const SceneHierarchy& hierarchy,
              const std::map<std::string,std::shared_ptr<const panel::Definition>>& definitions,
              const std::map<std::string,panel::AnchorRect>& regularPanels, Views* views=nullptr) {
        views_=views;
        originalMaterials_=rich?rich->scene.materials.size():0;
        if(rich){
            auto& render=rich->scene;
            if(!render.shader_globals.empty())
                shaderHosts_.add(animation::PropertyShaderHost::Global,"project",render.shader_globals,std::move(shaderGlobalsChanged_));
            visitSceneShaderHosts(render,[&](auto host,const auto& id,ShaderProgram& shader){
                shaderHosts_.add(host,id,shader.uniforms);
            });
        }
        if(const auto rows=m.find("materialUniformOverrides");rows!=m.end()){
            check(rows->is_array(),"expected shader uniform overrides array");
            for(const auto& row:*rows)
                check(!scene.hasLifecycleSlot(row.at("instance").get<std::string>()),
                      "shader uniform override conflicts with model lifecycle");
            uniforms_.loadOverrides(m,rich,hierarchy);
        }
        if(m.contains("propertyClips"))for(auto& asset:animation::parsePropertyClips(m.at("propertyClips").dump())) {
            const std::string name(asset.id());
            auto& clip=clips_.emplace(name,Clip{std::move(asset)}).first->second;
            const auto& targets=clip.asset.targets();
            clip.targets.reserve(targets.size());
            clip.writes.reserve(targets.size());
            for(const auto& target:targets){
                clip.targets.push_back(bind(target,m,scene,rich,hierarchy,definitions,regularPanels));
                clip.writes.push_back(clip.targets.back().key);
            }
            std::sort(clip.writes.begin(),clip.writes.end());
            check(std::adjacent_find(clip.writes.begin(),clip.writes.end())==clip.writes.end(),
                  "property clip has multiple tracks for one actual property");
        }
        validateBindings();
        changedPanels_.reserve(panels_.size());
        activePanels_.reserve(panels_.size());
        nextActivePanels_.reserve(panels_.size());
    }
    void play(const std::string& id,bool loop,Clock::time_point now) {
        auto& clip=clips_.at(id);
        for(auto& item:clips_){
            auto& other=item.second;
            if(!other.playing)continue;
            if(std::any_of(clip.writes.begin(),clip.writes.end(),[&](const auto& key){
                return std::binary_search(other.writes.begin(),other.writes.end(),key);
            }))stop(item.first);
        }
        clip.start=now;clip.loop=loop;clip.playing=true;
    }
    bool cameraOnly()const noexcept{return cameraOnly_;}
    template<class Place> bool advance(Clock::time_point now,PlaybackScene& scene,SceneAsset* rich,Place&& place){
        bool dirty=std::exchange(scriptDirty_,false);
        bool cameraDirty=false;
        for(auto& item:clips_){
            auto& clip=item.second;
            if(!clip.playing)continue;
            const double t=std::chrono::duration<double>(now-clip.start).count();
            const bool continues=clip.loop||t<clip.asset.duration();
            clip.asset.sample(t,clip.loop?animation::Playback::Loop:animation::Playback::Clamp,clip.values);
            const auto& targets=clip.asset.targets();
            for(std::size_t i=0;i<targets.size();++i){
                const auto& target=targets[i];
                const auto& value=clip.values[i];
                const auto& bound=clip.targets[i];
                if(write(target,bound,value,rich)){
                    if(bound.camera){
                        if(!cameraDirty)views_->beginCameraChanges();
                        views_->markCameraChanged(*bound.camera);
                        cameraDirty=true;
                    }else dirty=true;
                }
                if(auto* slot=bound.panel;slot&&continues&&!std::exchange(slot->second.nextActive,true))nextActivePanels_.push_back(slot);
            }
            clip.playing=continues;
            if(!continues&&ended_)completed_.push_back(item.first);
        }
        dirty|=models_.flush(scene,rich);
        for(auto* slot:activePanels_)if(!slot->second.nextActive){
            slot->second.active=false;
            changed(*slot);
        }
        for(auto* slot:nextActivePanels_){
            auto& state=slot->second;
            if(!std::exchange(state.active,true))changed(*slot);
            state.nextActive=false;
        }
        activePanels_.swap(nextActivePanels_);
        nextActivePanels_.clear();
        for(auto* slot:changedPanels_){
            const auto& state=slot->second;
            place(slot->first.first,slot->first.second,state.value,presentationActive(*slot));
            slot->second.changed=false;
        }
        changedPanels_.clear();
        for(auto id:completed_)ended_(id,true);
        completed_.clear();
        cameraOnly_=cameraDirty&&!dirty;
        return dirty||cameraDirty;
    }
};
}
