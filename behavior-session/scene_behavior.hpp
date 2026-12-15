// SPDX-License-Identifier: MIT
#pragma once
#include "behavior_position.hpp"
#include "../js-host/behavior_loader.hpp"
#include "../js-host/framework_event_types.hpp"
#include "../runtime-host/vendor/json.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>
namespace domiro {
class BehaviorOccurrence {
    friend class SceneBehavior;
    struct Lifetime {};
    std::weak_ptr<const Lifetime> lifetime_;
    size_t index_ = 0;
};
struct BehaviorEffect {
    std::string model, action;
    nlohmann::json args;
    BehaviorOccurrence occurrence;
};
struct BehaviorPublication {
    std::string model, type;
    nlohmann::json data;
    BehaviorOccurrence occurrence;
};
// The owner must authenticate the supplied bytes before constructing this class.
// One VM and one fixed-step clock per Run. No filesystem lookup relative to a project.
class SceneBehavior {
public:
    using PublishValidator = std::function<bool(std::string_view, std::string_view, const nlohmann::json&)>;
private:
    DomiroJsSceneApi ownerApi_{};
    DomiroJsBindingFault ownerFault_ = nullptr;
    PublishValidator publishValidator_;
    std::vector<BehaviorPublication> publications_;
    size_t publicationBase_ = 0, publicationAttempts_ = 0;
    bool publicationFault_ = false;
    behavior::OptionalRuntime run_;
    std::vector<BehaviorPosition> positions_;
    std::vector<std::string> controllers_;
    std::vector<std::shared_ptr<const BehaviorOccurrence::Lifetime>> active_;
    std::map<std::string,std::set<behavior::FrameworkEventKey>,std::less<>> subjectEventRoutes_;
    enum class Mirror : std::uint8_t { local, present, absent };
    std::vector<Mirror> mirrors_; // allocated at mixed startup only
    std::vector<BehaviorEffect> effects_;
    double dt_=0,accumulator_=0;std::uint64_t ticks_=0;
    static void need(bool ok,const char* diagnostic){if(!ok)throw std::invalid_argument(diagnostic);}
    static const std::string& text(const nlohmann::json& j){const auto& s=j.get_ref<const std::string&>();need(!s.empty()&&s.find('\0')==s.npos,"invalid behavior string");return s;}
    static bool bounded(std::string_view s, size_t max, bool empty_ok=false) {
        return (empty_ok || !s.empty()) && s.size()<=max && s.find('\0')==s.npos;
    }
    static void names(const nlohmann::json& array,std::vector<const char*>& dst) {
        need(array.is_array()&&array.size()<=DOMIRO_JS_CAP_LIMIT,"invalid capability names");
        for(const auto& name:array)dst.push_back(text(name).c_str());
    }
    std::optional<size_t> indexOf(std::string_view id) const noexcept {
        const auto it=std::find_if(positions_.begin(),positions_.end(),[&](const auto& m){return m.id==id;});
        if(it!=positions_.end())return static_cast<size_t>(it-positions_.begin());
        const auto controller=std::find(controllers_.begin(),controllers_.end(),id);
        if(controller==controllers_.end())return std::nullopt;
        return positions_.size()+static_cast<size_t>(controller-controllers_.begin());
    }
    const std::string& identity(size_t index) const noexcept {
        return index<positions_.size()?positions_[index].id:controllers_[index-positions_.size()];
    }
    bool visible(size_t index) const noexcept {
        return active_[index] && (index>=mirrors_.size() || mirrors_[index]!=Mirror::absent);
    }
    std::function<void(SceneBehavior&)> inputPump_;
    static nlohmann::json decodeData(const DomiroJsData& data) {
        auto out=nlohmann::json::object();
        for(size_t i=0;i<data.count;++i) {
            const auto& f=data.fields[i];
            switch(f.kind){
                case DOMIRO_JS_NULL:out[f.key]=nullptr;break;
                case DOMIRO_JS_BOOL:out[f.key]=f.value.boolean;break;
                case DOMIRO_JS_NUMBER:out[f.key]=f.value.number;break;
                case DOMIRO_JS_TEXT:out[f.key]=f.value.text;break;
            }
        }
        return out;
    }
    static void publicationFault(void* context,const char* model,const DomiroJsError* error) noexcept {
        auto& self=*static_cast<SceneBehavior*>(context);
        self.publicationFault_=true;
        self.ownerFault_(self.ownerApi_.context,model,error);
    }
    DomiroJsSceneApi publicationApi() noexcept {
        return {this,
            [](void* ctx,const char* model,const DomiroJsData* target,DomiroJsPropertyValue* out) {
                const auto& api=static_cast<SceneBehavior*>(ctx)->ownerApi_;
                return api.get&&api.get(api.context,model,target,out);
            },
            [](void* ctx,const char* model,const DomiroJsData* target,const DomiroJsPropertyValue* value) {
                const auto& api=static_cast<SceneBehavior*>(ctx)->ownerApi_;
                return api.set&&api.set(api.context,model,target,value);
            },
            [](void* ctx,const char* model,const char* type,const DomiroJsData* raw) noexcept {
                auto& self=*static_cast<SceneBehavior*>(ctx);
                if(self.publicationAttempts_>=DOMIRO_JS_MESSAGE_LIMIT)return false;
                ++self.publicationAttempts_;
                try {
                    const auto origin=self.occurrence(model);
                    if(!self.isCurrent(origin))return false;
                    auto data=decodeData(*raw);
                    if(!self.publishValidator_(model,type,data))return false;
                    self.publications_.push_back({model,type,std::move(data),origin});
                    return true;
                }catch(...){return false;}
            },
            [](void* ctx,bool success) {
                const auto& api=static_cast<SceneBehavior*>(ctx)->ownerApi_;
                if(api.finish)api.finish(api.context,success);
            },
            [](void* ctx,const char* model,uint32_t generation,unsigned op,const DomiroJsData* scope,
               const char* query,uint32_t match,bool reverse,uint32_t* out) {
                const auto& api=static_cast<SceneBehavior*>(ctx)->ownerApi_;
                return api.ui_text&&api.ui_text(api.context,model,generation,op,scope,query,match,reverse,out);
            }
        };
    }
    bool dispatchStep() {
        if(inputPump_)inputPump_(*this);
        DomiroJsError error{};
        publicationBase_=publications_.size();
        publicationAttempts_=0;
        publicationFault_=false;
        const auto success=run_.api()->step(run_.get(),dt_,&error);
        if(!success||publicationFault_)publications_.resize(publicationBase_);
        if(!success)throw std::runtime_error(std::string("behavior step: ")+error.message);
        ++ticks_;
        collectEffects();
        bool changed=false;
        for(size_t i=0;i<positions_.size();++i){
            if(!visible(i))continue;
            auto& m=positions_[i];
            DomiroJsPosition p{};
            need(run_.api()->position(run_.get(),m.id.c_str(),&p),"lost behavior model");
            changed|=p.x!=m.position.x||p.y!=m.position.y||p.z!=m.position.z;
            m.position=p;
        }
        return changed;
    }
    void collectEffects() {
        if(!run_.supportsEvents())return;
        DomiroBehaviorEffect effect;
        while(run_.api()->take_effect(run_.get(),&effect)){
            auto args=decodeData(effect.args);
            auto origin=occurrence(effect.model);
            if(isCurrent(origin))effects_.push_back({effect.model,effect.action,std::move(args),std::move(origin)});
        }
    }
public:
    // paired entries are optional, aligned to bindings, and must originate from
    // a separately authenticated compiler artifact. Never pass untrusted bytes.
    explicit SceneBehavior(std::string_view verified,
        const std::vector<DomiroBehaviorTrustedBytecode>& paired = {}, bool requireMixedStep = false,
        const DomiroJsSceneApi* sceneApi = nullptr, DomiroJsBindingFault fault = nullptr,
        const char* runId = nullptr, PublishValidator publishValidator = {},
        const package_verification::BehaviorComponent* component = nullptr)
        : ownerApi_(sceneApi?*sceneApi:DomiroJsSceneApi{}), ownerFault_(fault), publishValidator_(std::move(publishValidator)){
        need(!ownerApi_.publish,"SceneBehavior requires a pure publication validator");
        using J=nlohmann::json;const J req=J::parse(verified);need(req.at("format")=="domiro.behavior.input/1","unsupported behavior document");
        dt_=req.at("fixedStep").at("dt").get<double>();need(std::isfinite(dt_)&&dt_>0&&dt_<=1,"invalid behavior fixed step");
        const auto& models=req.at("scene").at("models");const auto& bindings=req.at("behaviors");
        need(models.is_array()&&models.size()<=64&&bindings.is_array()&&!bindings.empty()&&bindings.size()<=64,"invalid behavior inventory");
        need(paired.empty()||paired.size()==bindings.size(),"invalid paired behavior inventory");
        std::vector<DomiroBehaviorModel> rows;std::vector<DomiroBehaviorBinding> scripts;std::vector<std::vector<const char*>> references(bindings.size());std::set<std::string> seen;
        std::vector<std::vector<const char*>> eventNames(bindings.size()),actionNames(bindings.size());
        std::vector<DomiroJsCapabilities> grants(bindings.size());
        std::vector<std::uint8_t> policies(bindings.size());
        bool hasGrants=false, hasReadonly=false;
        for(const auto& m:models){const auto& id=text(m.at("id"));need(seen.insert(id).second,"duplicate model ID");const auto& value=m.at("position");need(value.is_array()&&value.size()==3,"invalid model position");auto p=value.get<std::array<double,3>>();for(double v:p)need(std::isfinite(v),"nonfinite model position");positions_.push_back({id,{p[0],p[1],p[2]}});rows.push_back({id.c_str(),positions_.back().position});}
        for(size_t i=0;i<bindings.size();++i){const auto& b=bindings.at(i);const auto& ids=b.at("refs");need(ids.is_array()&&ids.size()<=64,"invalid behavior references");for(const auto& r:ids)references[i].push_back(text(r).c_str());scripts.push_back({text(b.at("model")).c_str(),text(b.at("label")).c_str(),text(b.at("source")).c_str(),references[i].data(),references[i].size(),nullptr});}
        for(size_t i=0;i<paired.size();++i)scripts[i].trusted_bytecode=&paired[i];
        bool projection=false, listeners=false;
        for(size_t i=0;i<bindings.size();++i){
            const auto& b=bindings.at(i);
            const bool controller=b.contains("controller");
            need(b.is_object()&&b.size()==4u+b.contains("capabilities")+controller,"unexpected behavior fields");
            if(controller){
                need(b.at("controller")==true&&b.at("refs").empty(),"invalid behavior controller");
                controllers_.push_back(text(b.at("model")));
                policies[i]|=2;
                hasReadonly=true;
            }
            if(b.contains("capabilities")){
                const auto& c=b.at("capabilities");
                const bool readonly=c.contains("positions");
                need(c.is_object()&&c.size()==2u+readonly+c.contains("localEvents")+c.contains("uiText")+
                     c.contains("frameworkEvents")+c.contains("projection"),"invalid behavior capabilities");
                projection|=c.contains("projection");
                listeners|=c.contains("frameworkEvents");
                if(readonly){
                    need(c.at("positions")=="read","positions must be 'read'");
                    policies[i]|=1;
                    hasReadonly=true;
                }
                names(c.at("events"),eventNames[i]);names(c.at("actions"),actionNames[i]);
                for(const auto name:{"localEvents","frameworkEvents"})if(c.contains(name)){
                    const auto& selectors=c.at(name);
                    need(selectors.is_array()&&selectors.size()<=DOMIRO_JS_CAP_LIMIT,"invalid targeted event selectors");
                    for(const auto& selector:selectors){
                        const auto& type=text(selector.at("type"));
                        const auto group=behavior::frameworkEvent(type);
                        if(group==behavior::FrameworkEvent::inputPointer||group==behavior::FrameworkEvent::inputKey||
                           group==behavior::FrameworkEvent::webMessage){
                            need(std::string_view(name)=="frameworkEvents","invalid scoped framework selector");
                            auto key=behavior::frameworkEventKey(type,selector);
                            need(bool(key)&&(group!=behavior::FrameworkEvent::inputKey||
                                 behavior::validInputKey(std::get<2>(*key)))&&
                                 (group!=behavior::FrameworkEvent::webMessage||selector.size()==2),
                                 "invalid scoped framework selector");
                            subjectEventRoutes_[text(b.at("model"))].insert(std::move(*key));
                        }
                        if(std::none_of(eventNames[i].begin(),eventNames[i].end(),[&](const auto* name){return name==type;}))
                            eventNames[i].push_back(type.c_str());
                    }
                }
            }
            hasGrants|=controller||b.contains("capabilities");
            grants[i]={eventNames[i].data(),eventNames[i].size(),actionNames[i].data(),actionNames[i].size()};
        }
        DomiroBehaviorRelease release{text(req.at("releaseId")).c_str(),rows.data(),rows.size(),scripts.data(),scripts.size()};DomiroJsError e{};
        DomiroJsSceneApi emptyApi{};
        const auto gateway=publicationApi();
        const auto* activeApi=publishValidator_?&gateway:sceneApi?sceneApi:controllers_.empty()?nullptr:&emptyApi;
        need(positions_.size()+controllers_.size()<=64,"too many scene models and controllers");
        if(!run_.start(release,grants.data(),hasReadonly?policies.data():nullptr,hasGrants?grants.size():0,&e,requireMixedStep,
                       activeApi,projection,listeners,publishValidator_&&fault?publicationFault:fault,runId,component))
            throw std::runtime_error(std::string("behavior mount: ")+e.message);
        active_.reserve(positions_.size()+controllers_.size());
        while(active_.size()<positions_.size()+controllers_.size())active_.push_back(std::make_shared<const BehaviorOccurrence::Lifetime>());
        if(requireMixedStep)mirrors_.resize(positions_.size(),Mirror::local);
    }
    void setInputPump(std::function<void(SceneBehavior&)> pump){inputPump_=std::move(pump);}
    bool supportsLifecycle() const noexcept {return run_.supportsLifecycle();}
    bool supportsReadonlyPositions() const noexcept {return run_.supportsReadonlyPositions();}
    bool supportsMixedStep() const noexcept {return run_.supportsMixedStep();}
    bool canStep() const noexcept {
        return effects_.size()<=7*DOMIRO_JS_MESSAGE_LIMIT && publications_.size()<=7*DOMIRO_JS_MESSAGE_LIMIT;
    }
    // Owner-thread primitive; exactly one dispatch, independent of wall-time accumulation.
    bool fixedStep(){
        if(!canStep())throw std::logic_error("behavior output must be drained before stepping");
        return dispatchStep();
    }
    std::optional<DomiroJsPosition> samplePosition(size_t index) const noexcept {
        if(index>=positions_.size() || !visible(index))return std::nullopt;
        return positions_[index].position;
    }
    // A desktop grab owns this row, not a mixed-runtime writer. It follows
    // the model's own lifetime, so it never creates an absent mirror.
    bool observeGrabPosition(std::string_view id,DomiroJsPosition position){
        const auto index=indexOf(id);
        if(!index||*index>=positions_.size())return false;
        if(!active_[*index])return true;
        auto& row=positions_[*index];
        if(!supportsMixedStep()||!run_.api()->seed_external_position(run_.get(),row.id.c_str(),&position))return false;
        row.position=position;
        return true;
    }
    // Owner-thread only. Caller resolves the authenticated native-writer intersection.
    // This mirrors the committed native pre-step state, not a new occurrence.
    bool seedExternalPosition(size_t index,std::optional<DomiroJsPosition> position) {
        if(index>=mirrors_.size())return false;
        if(!active_[index]){
            if(position)return false;
            mirrors_[index]=Mirror::absent;
            return true;
        }
        auto& row=positions_[index];
        if(!run_.api()->seed_external_position(run_.get(),row.id.c_str(),position?&*position:nullptr))return false;
        if(position)row.position=*position;
        else if(mirrors_[index]!=Mirror::absent)
            effects_.erase(std::remove_if(effects_.begin(),effects_.end(),[&](const auto& effect){
                return effect.occurrence.index_==index;
            }),effects_.end());
        mirrors_[index]=position?Mirror::present:Mirror::absent;
        return true;
    }
    bool modelActive(std::string_view id) const noexcept {
        auto index=indexOf(id);
        return index && visible(*index);
    }
    BehaviorOccurrence occurrence(std::string_view id) const noexcept {
        BehaviorOccurrence token;
        if(auto index=indexOf(id)){
            token.index_=*index;
            token.lifetime_=active_[*index];
        }
        return token;
    }
    bool isCurrent(const BehaviorOccurrence& token) const noexcept {
        return token.index_<active_.size() && visible(token.index_) &&
            !token.lifetime_.owner_before(active_[token.index_]) &&
            !active_[token.index_].owner_before(token.lifetime_);
    }
    bool isCurrent(const BehaviorEffect& effect) const noexcept {
        return isCurrent(effect.occurrence) && identity(effect.occurrence.index_)==effect.model;
    }
    bool isCurrent(const BehaviorPublication& publication) const noexcept {
        return isCurrent(publication.occurrence) && identity(publication.occurrence.index_)==publication.model;
    }
    // Owner thread only, between advances and outside protected UI callbacks.
    bool deactivateModel(std::string_view id){
        if(!supportsLifecycle())throw std::runtime_error("behavior component has no lifecycle capability");
        const auto index=indexOf(id);
        if(!index || *index>=positions_.size() || !active_[*index])return false;
        const auto& model=positions_[*index].id;
        if(!run_.api()->deactivate_model(run_.get(),model.c_str()))return false;
        active_[*index].reset();
        if(!mirrors_.empty() && mirrors_[*index]!=Mirror::local)mirrors_[*index]=Mirror::absent;
        effects_.erase(std::remove_if(effects_.begin(),effects_.end(),[&](const auto& effect){
            return !isCurrent(effect);
        }),effects_.end());
        return true;
    }
    bool reactivateModel(std::string_view id){
        if(!supportsLifecycle())throw std::runtime_error("behavior component has no lifecycle capability");
        const auto index=indexOf(id);
        if(!index || *index>=positions_.size() || active_[*index])return false;
        auto token=std::make_shared<const BehaviorOccurrence::Lifetime>();
        auto& model=positions_[*index];
        DomiroJsError error{};
        if(!run_.api()->reactivate_model(run_.get(),model.id.c_str(),&error)){
            if(error.message[0])throw std::runtime_error(std::string("behavior reactivate: ")+error.message);
            return false;
        }
        if(!run_.api()->position(run_.get(),model.id.c_str(),&model.position)){
            run_.api()->deactivate_model(run_.get(),model.id.c_str());
            throw std::logic_error("lost reactivated behavior model");
        }
        if(!mirrors_.empty() && mirrors_[*index]==Mirror::absent &&
           !run_.api()->seed_external_position(run_.get(),model.id.c_str(),nullptr)){
            run_.api()->deactivate_model(run_.get(),model.id.c_str());
            throw std::logic_error("could not mask reactivated external model");
        }
        active_[*index]=std::move(token);
        return true;
    }
    bool advance(double wallSeconds){
        need(std::isfinite(wallSeconds)&&wallSeconds>=0,"invalid behavior elapsed time");accumulator_=(std::min)(accumulator_+wallSeconds,dt_*8);bool changed=false;
        for(int i=0;i<8&&accumulator_>=dt_;++i){
            // Leave the whole next tick pending until the owner drains output.
            if(!canStep())break;
            accumulator_-=dt_;
            changed|=dispatchStep();
        }return changed;
    }
    // Route only pre-authorized, projected local data; this never dispatches.
    bool enqueue(std::string_view model,std::string_view type,const nlohmann::json& projectedData){
        return enqueue(occurrence(model),type,projectedData);
    }
    bool enqueue(const BehaviorOccurrence& token,std::string_view type,const nlohmann::json& projectedData){
        if(!isCurrent(token))return false;
        if(!run_.supportsEvents()||!bounded(type,DOMIRO_JS_NAME_LIMIT)||
           !projectedData.is_object()||projectedData.size()>DOMIRO_JS_CAP_LIMIT)return false;
        if(type=="web.message"){
            const auto target=subjectEventRoutes_.find(identity(token.index_));
            if(target==subjectEventRoutes_.end())return false;
            const auto exact=behavior::frameworkEventKey(type,projectedData);
            if(!exact||!target->second.count(*exact))return false;
        }else if(type.substr(0,6)=="input."){
            const auto target=subjectEventRoutes_.find(identity(token.index_));
            if(target==subjectEventRoutes_.end())return false;
            const auto surface=projectedData.find("surface");
            if(surface==projectedData.end()||!surface->is_string())return false;
            const auto group=behavior::frameworkEvent(type);
            if(group==behavior::FrameworkEvent::inputKey){
                const auto key=projectedData.find("key");
                if(key==projectedData.end()||!key->is_string())return false;
                const auto exact=behavior::frameworkEventKey(type,projectedData);
                if(!exact)return false;
                const auto any=behavior::frameworkInputAnyKey(*exact);
                if(!any||(!target->second.count(*exact)&&!target->second.count(*any)))return false;
            }else if(group==behavior::FrameworkEvent::inputPointer){
                const auto exact=behavior::frameworkEventKey(type,projectedData);
                if(!exact||!target->second.count(*exact))return false;
            }else return false;
        }
        DomiroJsData data{};
        for(const auto& [key,v]:projectedData.items()){
            if(!bounded(key,DOMIRO_JS_NAME_LIMIT))return false;
            auto& f=data.fields[data.count++];
            std::memcpy(f.key,key.data(),key.size());
            if(v.is_null())f.kind=DOMIRO_JS_NULL;
            else if(v.is_boolean()){f.kind=DOMIRO_JS_BOOL;f.value.boolean=v.get<bool>();}
            else if(v.is_number()){
                f.kind=DOMIRO_JS_NUMBER;f.value.number=v.get<double>();
                if(!std::isfinite(f.value.number))return false;
            }else if(const auto* s=v.get_ptr<const std::string*>()){
                if(!bounded(*s,DOMIRO_JS_TEXT_LIMIT,true))return false;
                f.kind=DOMIRO_JS_TEXT;std::memcpy(f.value.text,s->c_str(),s->size()+1);
            }else return false;
        }
        const std::string typeName(type);
        return run_.api()->enqueue(run_.get(),identity(token.index_).c_str(),typeName.c_str(),&data);
    }
    // After advance, execute these through the existing declared action path.
    std::vector<BehaviorEffect> takeEffects(){
        std::vector<BehaviorEffect> result;
        result.swap(effects_);
        return result;
    }
    std::vector<BehaviorPublication> takePublications(){
        std::vector<BehaviorPublication> result;
        result.swap(publications_);
        return result;
    }
    // Used when a paired scheduler aborts a step; drop any undrained output.
    void discardEffects() noexcept {
        effects_.clear();
        publications_.clear();
        if(!run_.supportsEvents())return;
        DomiroBehaviorEffect ignored;
        while(run_.api()->take_effect(run_.get(),&ignored)){}
    }
    double stepSeconds()const{return dt_;}
    const std::vector<BehaviorPosition>& positions()const{return positions_;}
    std::uint64_t ticks()const{return ticks_;}
};
}
