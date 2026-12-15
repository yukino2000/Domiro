// SPDX-License-Identifier: MIT
#pragma once
#include "host.hpp"
#include <array>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace domiro::player {
enum class ClipTransport { None, Pause, Resume, Seek, Rate };
struct MaterialTint {
    std::string instance;
    std::size_t slot,offset,count;
    std::optional<std::array<float,3>> rgb;
};
struct Binding {std::string action,marker;bool visible=false;std::string panel,instance,clip;bool loop=false;std::string camera;Json update,pose;std::string surface,viewport,propertyClip;std::optional<bool> mount;ClipTransport transport=ClipTransport::None;double transportValue=0;std::optional<MaterialTint> tint;bool is_surface()const{return !surface.empty();}};
struct Surface {
    std::string id="main", viewport="desktop", layer="regular";
    int width=512,height=512;
    bool transparent=false,borderless=false,movable=true,resizable=true,monitor=false;
    std::vector<Binding> bindings;
    // Only the primary owns bindings and the ordered list of other surfaces.
    std::vector<Surface> secondary;
};
inline constexpr std::size_t max_surfaces=16;
inline void check(bool value,const char* why){if(!value)throw std::invalid_argument(why);}
inline void keys(const Json& o,std::initializer_list<std::string_view> allowed){
    check(o.is_object(),"expected object");for(auto it=o.begin();it!=o.end();++it)check(std::find(allowed.begin(),allowed.end(),it.key())!=allowed.end(),"unknown surface or presentation field");
}
inline std::string id(const Json& j){const auto s=j.get<std::string>();check(!s.empty()&&s.size()<=96&&s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:")==std::string::npos,"invalid surface/viewport ID");return s;}
inline int extent(const Json& j){check(j.is_number_integer()&&j>=16&&j<=2048,"fixed DIP extent must be 16..2048");return j.get<int>();}
inline Surface surface_config(const Json& s){
    Surface v;
    keys(s,{"id","viewport","layer","extent","borderless","transparent","windowMovable","resizable"});
    v.id=id(s.at("id"));v.viewport=id(s.at("viewport"));v.layer=s.at("layer").get<std::string>();check(v.layer=="regular"||v.layer=="overlay"||v.layer=="wallpaper","unsupported surface layer");
    const auto& e=s.at("extent");v.monitor=e.at("mode")=="monitor";
    if(v.monitor)keys(e,{"mode"});else{keys(e,{"mode","unit","width","height"});check(e.at("mode")=="fixed"&&e.at("unit")=="dip","expected fixed DIP or monitor extent");v.width=extent(e.at("width"));v.height=extent(e.at("height"));}
    v.transparent=s.value("transparent",v.layer!="regular");v.borderless=s.value("borderless",v.layer!="regular"||v.monitor);v.movable=s.value("windowMovable",!v.monitor);v.resizable=s.value("resizable",!v.monitor&&v.layer=="regular");
    check(!v.monitor||(v.borderless&&!v.movable&&!v.resizable),"monitor extent requires a nonmovable borderless surface");
    check(v.layer!="wallpaper"||v.monitor,"wallpaper requires monitor extent");
    check((v.layer=="regular"&&!v.transparent)||(v.transparent&&v.borderless&&!v.resizable),"unsupported surface flags");
    return v;
}
inline Surface config(const Json& m){
    check(m.at("format")=="domiro.app/1"&&m.at("scene")=="scene.tri","unsupported app format or scene");
    Surface v;
    if(m.contains("display")){
        const auto& display=m.at("display");
        keys(display,{"surfaces"});
        const auto& surfaces=display.at("surfaces");
        check(surfaces.is_array()&&!surfaces.empty()&&surfaces.size()<=max_surfaces,"expected 1 to 16 surfaces");
        v=surface_config(surfaces.at(0));
        v.secondary.reserve(surfaces.size()-1);
        for(std::size_t i=1;i<surfaces.size();++i){
            auto next=surface_config(surfaces.at(i));
            check(next.id!=v.id,"duplicate surface ID");
            check(next.viewport!=v.viewport,"duplicate surface viewport ID");
            for(const auto& prev:v.secondary){
                check(next.id!=prev.id,"duplicate surface ID");
                check(next.viewport!=prev.viewport,"duplicate surface viewport ID");
            }
            v.secondary.push_back(std::move(next));
        }
    }
    if(m.contains("presentation")){
        const auto& p=m.at("presentation");keys(p,{"bindings"});const auto& b=p.at("bindings");check(b.is_array()&&b.size()<=256,"invalid presentation bindings");
        const auto declared_surface=[&](std::string_view name, std::string Surface::* field){
            return v.*field==name||std::any_of(v.secondary.begin(),v.secondary.end(),
                [&](const Surface& s){return s.*field==name;});
        };
        for(const auto& row:b){
            const auto& op=row.at("op");
            Binding bind;
            bind.action=row.at("action").get<std::string>();
            bind.marker=row.at("marker").get<std::string>();
            bind.visible=op=="surface.show"||op=="panel.show";
            if(op=="surface.show"||op=="surface.hide"){
                keys(row,{"action","marker","op","surface"});
                bind.surface=id(row.at("surface"));
                check(declared_surface(bind.surface,&Surface::id),"unknown presentation surface");
            }
            else if(op=="camera.activate"){
                keys(row,{"action","marker","op","viewport","camera"});
                bind.viewport=id(row.at("viewport"));
                check(declared_surface(bind.viewport,&Surface::viewport),"unknown camera viewport");
                bind.camera=id(row.at("camera"));
            }
            else if(op=="animation.play"){keys(row,{"action","marker","op","instance","clip","loop"});bind.instance=id(row.at("instance"));bind.clip=row.at("clip").get<std::string>();bind.loop=row.value("loop",false);}
            else if(op=="animation.pause"||op=="animation.resume"||op=="animation.seek"||op=="animation.rate"){
                bind.instance=id(row.at("instance"));bind.clip=row.at("clip").get<std::string>();
                if(op=="animation.seek"||op=="animation.rate"){
                    const char* field=op=="animation.seek"?"seconds":"rate";
                    keys(row,{"action","marker","op","instance","clip",field});
                    check(row.at(field).is_number(),"expected numeric clip transport value");
                    bind.transportValue=row.at(field).get<double>();
                    bind.transport=op=="animation.seek"?ClipTransport::Seek:ClipTransport::Rate;
                }else{
                    keys(row,{"action","marker","op","instance","clip"});
                    bind.transport=op=="animation.pause"?ClipTransport::Pause:ClipTransport::Resume;
                }
            }
            else if(op=="material.tint"){
                const bool clear=row.contains("clear");
                keys(row,{"action","marker","op","instance","slot","triangleOffset","triangleCount",clear?"clear":"rgb"});
                const auto index=[&](const char* field){
                    const auto& n=row.at(field);
                    check(n.is_number_unsigned()||(n.is_number_integer()&&n.get<std::int64_t>()>=0),"expected nonnegative material tint index");
                    return n.get<std::size_t>();
                };
                MaterialTint tint{id(row.at("instance")),index("slot"),index("triangleOffset"),index("triangleCount"),std::nullopt};
                if(clear)check(row.at("clear")==true,"material tint clear must be true");
                else{
                    const auto& rgb=row.at("rgb");
                    check(rgb.is_array()&&rgb.size()==3,"material tint requires linear RGB");
                    tint.rgb.emplace();
                    for(std::size_t i=0;i<3;++i){
                        check(rgb[i].is_number()&&rgb[i]>=0&&rgb[i]<=1,"material tint RGB outside [0,1]");
                        (*tint.rgb)[i]=rgb[i].get<float>();
                    }
                }
                bind.tint=std::move(tint);
            }
            else if(op=="model.mount"||op=="model.unmount"){keys(row,{"action","marker","op","instance"});bind.instance=id(row.at("instance"));bind.mount=op=="model.mount";}
            else if(op=="property.play"){keys(row,{"action","marker","op","clip","loop"});bind.propertyClip=id(row.at("clip"));bind.loop=row.value("loop",false);}
            else if(op=="animation.parameter"||op=="animation.ik"||op=="animation.morph")bind.pose=row;
            else if(op=="panel.show"||op=="panel.hide"){keys(row,{"action","marker","op","panel"});bind.panel=id(row.at("panel"));}
            else if(op=="panel.update"){bind.panel=id(row.at("panel"));bind.update=row;}
            else throw std::invalid_argument("unsupported presentation operation");
            bool emitted=false;
            for(const auto& tool:m.at("tools"))if(tool.at("name")==bind.action&&tool.contains("plan")){
                std::vector<const Json*> nodes{&tool.at("plan").at("root")};while(!nodes.empty()){
                    const auto& n=*nodes.back();nodes.pop_back();
                    if(n.at("op")=="emit"&&n.value("marker",std::string{})==bind.marker)emitted=true;
                    if(n.contains("children"))for(const auto& child:n.at("children"))nodes.push_back(&child);
                }
            }
            check(emitted,"presentation marker not declared in selected action");for(const auto& prev:v.bindings)check(prev.action!=bind.action||prev.marker!=bind.marker,"duplicate surface marker binding");v.bindings.push_back(std::move(bind));
        }
    }
    return v;
}
}
