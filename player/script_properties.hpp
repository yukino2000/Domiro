// SPDX-License-Identifier: MIT
#pragma once
#include "property_playback.hpp"
#include "../js-host/js_host.h"
#include <array>
#include <cmath>

namespace domiro::player {
class ScriptProperties {
public:
    struct Grant {
        Json selector;
        std::optional<PropertyPlayback::Binding> binding;
        std::string panel, node; // Only text uses a native widget, never an OS handle.
        std::optional<std::size_t> component; // Index in Live's frozen input component inventory.
        bool read, write;
    };
    using ComponentRect = std::array<int,4>;
    using Value = std::variant<animation::PropertyValue,std::string,ComponentRect>;
    struct Pending { const Grant* grant; Value value; std::string program; };
private:
    using Programs = std::map<std::string,std::vector<Grant>,std::less<>>;
    Programs js_, native_;
    using Writer = std::tuple<int,std::string,std::string,std::size_t>;
    static Json selector(const animation::PropertyTarget& t) {
        using K=animation::PropertyKind;
        if(std::holds_alternative<animation::PropertyCanvasTarget>(t.metadata)){
            const bool light=t.kind==K::CanvasLightPosition||t.kind==K::CanvasLightEnabled;
            return {{light?"canvasLight":"canvasOccluder",t.id},{"property",animation::canvasVisibility(t.kind)?"enabled":"position"}};
        }
        if(const auto* p=std::get_if<animation::PropertyPanelTarget>(&t.metadata)){
            Json s{{"panel",t.id},{"property",t.kind==K::PanelPosition?"transform.position":t.kind==K::PanelScale?"transform.scale":"transform.rotation"}};
            if(!p->node.empty())s["node"]=p->node;
            if(p->travel)s["space"]="travel";
            return s;
        }
        if(const auto* u=std::get_if<animation::PropertyUniformTarget>(&t.metadata)){
            if(u->host==animation::PropertyShaderHost::Global)return {{"shaderGlobal",u->name},{"property","value"}};
            if(u->host!=animation::PropertyShaderHost::Material){
                Json selector{{std::string(animation::shaderHostSelector(u->host)),t.id},{"property","uniforms."+u->name}};
                if(!u->node.empty())selector["node"]=u->node;
                return selector;
            }
            Json s{{"material",t.id},{"property","uniforms."+u->name}};
            if(!u->instance.empty())s["instance"]=u->instance;
            return s;
        }
        if(t.kind==K::LightPosition||t.kind==K::LightDirection)
            return {{"light",t.id},{"property",t.kind==K::LightPosition?"position":"direction"}};
        if(t.kind==K::MaterialOpacity)return {{"material",t.id},{"property","opacity"}};
        return {{"model",t.id},{"property",t.kind==K::ModelPosition?"transform.position":t.kind==K::ModelScale?"transform.scale":"transform.rotation"}};
    }
public:
    static std::optional<ComponentRect> parseComponentRect(const double* lanes) noexcept {
        ComponentRect rect{};
        for(std::size_t i=0;i<rect.size();++i){
            const auto lane=lanes[i];
            if(!(lane>=(i<2?-65536:0)&&lane<=65536)||std::trunc(lane)!=lane)return std::nullopt;
            rect[i]=static_cast<int>(lane);
        }
        return rect;
    }
    template<class Definitions,class RegularPanels,class Components>
    void load(const Json& manifest,PropertyPlayback& playback,const PlaybackScene& scene,SceneAsset* rich,
              const SceneHierarchy& hierarchy,const Definitions& definitions,const RegularPanels& regularPanels,
              const Components& components){
        const auto rows=manifest.find("scriptProperties");
        if(rows==manifest.end())return;
        check(rows->is_array()&&!rows->empty()&&rows->size()<=2048,"invalid script property inventory");
        std::set<Writer> writers;
        for(const auto& row:*rows){
            keys(row,{"program","runtime","target","access"});
            const auto program=id(row.at("program"));
            const auto& engine=row.at("runtime");
            check(engine=="js"||engine=="native","unknown script property runtime");
            const bool js=engine=="js";
            check(manifest.contains(js?"behavior":"nativeFrame"),"script property grant without a declared runtime");
            if(!js){
                const auto& modules=manifest.at("nativeFrame").at("modules");
                check(std::any_of(modules.begin(),modules.end(),[&](const auto& module){return module.at("model")==program;}),"unknown property native binding");
            }
            const auto& access=row.at("access");
            check(access=="read"||access=="write"||access=="readWrite","unknown script property access");
            auto& grants=(js?js_:native_)[program];
            check(grants.size()<16,"too many property grants for one binding");
            Grant g{{},{},{},{},{},access!="write",access!="read"};
            Writer writer;
            const auto& target=row.at("target");
            if(target.at("kind")=="panel.text"){
                keys(target,{"kind","id","node"});
                g.panel=id(target.at("id"));
                g.node=id(target.at("node"));
                check(definitions.count(g.panel)!=0,"unknown panel in text grant");
                const auto& nodes=definitions.at(g.panel)->nodes;
                check(std::any_of(nodes.begin(),nodes.end(),[&](const auto& node){return node.id==g.node&&(node.kind==panel::Kind::TextInput||node.kind==panel::Kind::Text);}),
                      "text grants require an exact text or textInput node");
                g.selector={{"panel",g.panel},{"node",g.node},{"property","text"}};
                writer={-1,g.panel,g.node,0};
            }else if(target.at("kind")=="component.rect"){
                keys(target,{"kind","id"});
                const auto name=id(target.at("id"));
                const auto found=std::find_if(components.begin(),components.end(),[&](const auto& c){return c.id==name;});
                check(found!=components.end(),"unknown input component in rectangle grant");
                g.component=static_cast<std::size_t>(found-components.begin());
                g.selector={{"component",name},{"property","rect"}};
                writer={-2,name,{},0};
            }else{
                auto typed=animation::parsePropertyTarget(target.dump());
                g.selector=selector(typed);
                g.binding=playback.bindProperty(std::move(typed),manifest,scene,rich,hierarchy,definitions,regularPanels);
                const auto& [kind,first,second,slot]=g.binding->destination();
                writer={static_cast<int>(kind),first,second,slot};
            }
            check(std::none_of(grants.begin(),grants.end(),[&](const auto& other){return other.selector==g.selector;}),"duplicate script property grant");
            if(g.write)check(writers.insert(writer).second,"competing script property writers");
            grants.push_back(std::move(g));
        }
        playback.validateBindings();
    }
    bool hasJs()const noexcept{return !js_.empty();}
    const Grant* grant(std::string_view program,const DomiroJsData& selector,bool write)const {
        const auto found=js_.find(program);
        if(found==js_.end())return nullptr;
        for(const auto& g:found->second){
            if((write?!g.write:!g.read)||g.selector.size()!=selector.count)continue;
            const auto match=std::all_of(selector.fields,selector.fields+selector.count,[&](const auto& field){
                const auto it=g.selector.find(field.key);
                return field.kind==DOMIRO_JS_TEXT&&it!=g.selector.end()&&*it==field.value.text;
            });
            if(match)return &g;
        }
        return nullptr;
    }
    const Grant* nativeGrant(std::string_view program,std::uint32_t ordinal,bool write)const {
        const auto found=native_.find(program);
        if(found==native_.end()||ordinal>=found->second.size())return nullptr;
        const auto& g=found->second[ordinal];
        return (write?g.write:g.read)?&g:nullptr;
    }
    static std::optional<Value> parse(const Grant& g,const DomiroJsPropertyValue& raw) {
        if(g.component){
            if(raw.components!=4)return std::nullopt;
            if(auto rect=parseComponentRect(raw.numbers))return *rect;
            return std::nullopt;
        }
        if(!g.binding){
            if(raw.components)return std::nullopt;
            const auto* end=static_cast<const char*>(std::memchr(raw.text,0,sizeof(raw.text)));
            if(!end)return std::nullopt;
            return std::string(raw.text,end);
        }
        if(const auto width=domiro_js_property_bool_width(raw.components)){
            bool lanes[4]{};
            for(std::size_t i=0;i<width;++i){
                if(raw.numbers[i]!=0&&raw.numbers[i]!=1)return std::nullopt;
                lanes[i]=raw.numbers[i]!=0;
            }
            return animation::parsePropertyValue(g.binding->target,lanes,width);
        }
        if(const auto width=domiro_js_property_int_width(raw.components)){
            const auto* t=std::get_if<animation::PropertyUniformTarget>(&g.binding->target.metadata);
            if(!t||t->scalar!=ShaderScalar::Int)return std::nullopt;
            return animation::parsePropertyValue(g.binding->target,raw.numbers,width);
        }
        if(const auto width=domiro_js_property_uint_width(raw.components)){
            const auto* t=std::get_if<animation::PropertyUniformTarget>(&g.binding->target.metadata);
            if(!t||t->scalar!=ShaderScalar::UInt)return std::nullopt;
            return animation::parsePropertyValue(g.binding->target,raw.numbers,width);
        }
        if(const auto dimension=domiro_js_property_matrix_dimension(raw.components)){
            const auto* t=std::get_if<animation::PropertyUniformTarget>(&g.binding->target.metadata);
            if(!t||t->columns!=dimension)return std::nullopt;
            return animation::parsePropertyValue(g.binding->target,raw.matrix,dimension*dimension);
        }
        if(raw.components>4)return std::nullopt;
        return animation::parsePropertyValue(g.binding->target,raw.numbers,raw.components);
    }
    static void encode(const Grant& g,const Value& value,DomiroJsPropertyValue& out) {
        out={};
        if(const auto* rect=std::get_if<ComponentRect>(&value)){
            out.components=4;
            std::copy(rect->begin(),rect->end(),out.numbers);
            return;
        }
        if(auto* text=std::get_if<std::string>(&value)){
            std::memcpy(out.text,text->data(),text->size());
            return;
        }
        std::visit([&](const auto& v){
            using T=std::decay_t<decltype(v)>;
            if constexpr(std::is_same_v<T,double>){out.components=1;out.numbers[0]=v;}
            else if constexpr(std::is_same_v<T,animation::CameraPose>){
                throw std::logic_error("camera.view cannot be bound by scripts");
            }
            else if constexpr(std::is_same_v<T,animation::Quaternion>){
                out.components=4;out.numbers[0]=v.x;out.numbers[1]=v.y;out.numbers[2]=v.z;out.numbers[3]=v.w;
            }else if constexpr(std::is_same_v<T,animation::PropertyUniformValue>){
                if(animation::canvasVisibility(g.binding->target.kind)){
                    out.components=DOMIRO_JS_PROPERTY_BOOL;
                    out.numbers[0]=std::get<animation::PropertyUniformValue::Bools>(v.discrete)[0];
                    return;
                }
                const auto& target=std::get<animation::PropertyUniformTarget>(g.binding->target.metadata);
                const auto width=static_cast<uint32_t>(target.components);
                if(target.columns>1){
                    out.components=static_cast<uint32_t>(DOMIRO_JS_PROPERTY_MAT2+target.columns-2);
                    for(std::size_t i=0;i<target.columns*width;++i)out.matrix[i]=v.data[i];
                    return;
                }
                if(const auto* b=std::get_if<animation::PropertyUniformValue::Bools>(&v.discrete)){
                    out.components=width==1?DOMIRO_JS_PROPERTY_BOOL:DOMIRO_JS_PROPERTY_BVEC2+width-2;
                    std::copy_n(b->begin(),width,out.numbers);
                }else if(const auto* i=std::get_if<animation::PropertyUniformValue::Ints>(&v.discrete)){
                    out.components=width==1?DOMIRO_JS_PROPERTY_INT:DOMIRO_JS_PROPERTY_IVEC2+width-2;
                    std::copy_n(i->begin(),width,out.numbers);
                }else if(const auto* u=std::get_if<animation::PropertyUniformValue::UInts>(&v.discrete)){
                    out.components=DOMIRO_JS_PROPERTY_UINT+width-1;
                    std::copy_n(u->begin(),width,out.numbers);
                }else{
                    out.components=width;
                    std::copy_n(v.data.begin(),width,out.numbers);
                }
            }else{out.components=static_cast<uint32_t>(v.size());std::copy(v.begin(),v.end(),out.numbers);}
        },std::get<animation::PropertyValue>(value));
    }
};
}
