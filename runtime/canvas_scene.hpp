// SPDX-License-Identifier: MIT
#pragma once

#include "canvas_item.hpp"
#include <algorithm>
#include <numeric>
#include <set>
#include <string_view>

namespace domiro {
struct CanvasNodeMaterial { std::string panel, node; CanvasItemDraw draw; bool explicit_color; };
struct CanvasQuad {
    std::string id;
    CanvasItemDraw draw;
    std::shared_ptr<const CanvasRgbaFrame> frame{};
};
struct CanvasScene {
    std::vector<CanvasQuad> quads;
    std::vector<CanvasNodeMaterial> nodes;
    std::vector<CanvasLight> lights;
    std::vector<CanvasOccluder> occluders;
    CanvasProjection projection;
    bool empty() const { return quads.empty() && nodes.empty(); }
    bool quads_have_gl() const {
        return std::all_of(quads.begin(),quads.end(),[](const auto& q) {
            const auto& code=*q.draw.program->code;
            return code.find_stage(ShaderBackend::Gl,"vertex") && code.find_stage(ShaderBackend::Gl,"fragment");
        });
    }
};

namespace canvas_scene {
inline void require(bool valid, const char* reason) {
    if (!valid) throw std::invalid_argument(reason);
}
inline std::string identifier(std::string_view s) {
    require(!s.empty() && s.size()<=96 && std::all_of(s.begin(),s.end(),[](char c) {
        return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c==':'||c=='-';
    }),"invalid canvas mount identifier");
    return std::string(s);
}
inline std::shared_ptr<const CanvasProgram> program(const ShaderProgram& from) {
    const auto& code=*from.code;
    const auto* vertex=code.find_stage(ShaderBackend::Vk,"vertex");
    const auto* fragment=code.find_stage(ShaderBackend::Vk,"fragment");
    const auto time=code.metadata.find("usesTime");
    const auto genericTime=code.metadata.find("uses_time");
    const auto lighting=code.metadata.find("canvas_lighting");
    const auto topology=code.metadata.find("canvas_topology");
    const auto blend=code.metadata.find("canvas_blend");
    constexpr std::array<std::string_view,6> modes{"mix","add","sub","mul","premul_alpha","disabled"};
    const auto selected=std::find(modes.begin(),modes.end(),blend==code.metadata.end()?"mix":std::string_view(blend->second));
    require(code.mode==ShaderMode::CanvasItem&&vertex&&fragment&&!vertex->spirv.empty()&&!fragment->spirv.empty()&&
        time!=code.metadata.end()&&(time->second=="0"||time->second=="1")&&
        (genericTime==code.metadata.end()||(genericTime->second=="1"&&time->second=="1"))&&
        (lighting==code.metadata.end()||lighting->second=="unshaded"||lighting->second=="lit"||lighting->second=="light_only")&&
        (topology==code.metadata.end()||topology->second=="godot_quad")&&
        code.metadata.size()==1u+(genericTime!=code.metadata.end())+(lighting!=code.metadata.end())+
            (topology!=code.metadata.end())+(blend!=code.metadata.end())&&
        selected!=modes.end()&&(blend==code.metadata.end()||topology!=code.metadata.end()),
        "invalid canvas_item shader ABI (Vulkan vertex/fragment and valid canvas metadata required)");
    return std::make_shared<const CanvasProgram>(CanvasProgram{from.uniforms,from.code,time->second=="1",
        lighting!=code.metadata.end()&&lighting->second!="unshaded",topology!=code.metadata.end(),
        static_cast<CanvasBlend>(selected-modes.begin())});
}

template<class Token,class GetInt,class GetReal,class GetTexture>
void read_light(std::vector<CanvasLight>& lights, std::set<std::string>& names, bool extended, Token token, GetInt integer,
                GetReal real, GetTexture get_texture) {
    require(lights.size()<max_canvas_lights,"too many canvas lights");
    auto id=identifier(token());
    require(names.insert(id).second,"duplicate canvas light");
    const auto kind=token();
    require(kind=="directional"||kind=="point","unknown canvas light kind");
    const int mask=integer();
    const int blend=integer();
    require(mask>0&&mask<=65535&&blend>=0&&blend<=2,"invalid canvas light mask or blend");
    CanvasLight light{kind=="directional",static_cast<unsigned>(blend),static_cast<unsigned>(mask),{},{},{},0,0,{}};
    light.id=std::move(id);
    for (auto& p:light.location) { p=real(); require(std::abs(p)<=32768,"invalid canvas light location"); }
    light.height=real();
    light.energy=real();
    require(light.height>=0&&light.height<=(light.directional?1:32768)&&light.energy>=0&&light.energy<=64,
        "invalid canvas light height or energy");
    for (auto& c:light.color) { c=real(); require(c>=0&&c<=1,"invalid canvas light color"); }
    if (light.directional) {
        const double magnitude=std::hypot(double(light.location[0]),double(light.location[1]));
        require(magnitude>0,"zero canvas directional light");
        for (auto& p:light.location) p=static_cast<float>(p/magnitude);
    } else {
        for (auto& s:light.size) { s=real(); require(s>=1&&s<=32768,"invalid canvas point light footprint"); }
        const int tex=integer();
        require(tex>=-1,"invalid canvas point light texture");
        if (tex>=0) light.cookie=get_texture(tex);
    }
    if (extended) {
        const auto visible=integer(), shadow_mask=integer();
        require((visible==0||visible==1)&&shadow_mask>=0&&shadow_mask<=65535,"invalid canvas light visibility/shadow mask");
        light.enabled=visible!=0;
        light.shadow_mask=static_cast<unsigned>(shadow_mask);
        for (auto& c:light.shadow_color) { c=real(); require(c>=0&&c<=1,"invalid canvas shadow color"); }
    }
    lights.push_back(std::move(light));
}

template<class Token,class GetInt,class GetReal>
void read_occluder(CanvasScene& scene, Token token, GetInt integer, GetReal real) {
    auto name=identifier(token());
    require(scene.occluders.size()<max_canvas_contours&&std::none_of(scene.occluders.begin(),scene.occluders.end(),
        [&](const auto& c){return c.id==name;}),"too many or duplicate canvas occluders");
    const auto mask=integer(), visible=integer(), sdf=integer(), size=integer();
    require(mask>=0&&mask<=65535&&(visible==0||visible==1)&&(sdf==0||sdf==1)&&size>=3&&size<=24,
        "invalid canvas occluder mask, visibility, SDF flag or vertex count");
    require(std::size_t(size)+std::accumulate(scene.occluders.begin(),scene.occluders.end(),std::size_t(0),
        [](std::size_t count,const auto& c){return count+c.points.size();})<=max_canvas_edges,"too many canvas occluder edges");
    CanvasOccluder shape{std::move(name),{},{},{},static_cast<unsigned>(mask),visible!=0,sdf!=0};
    for (auto& p:shape.origin) { p=real(); require(std::abs(p)<=32768,"invalid canvas occluder position"); }
    shape.points.resize(size);
    for (auto& p:shape.points) for(auto& n:p) { n=real(); require(std::abs(n)<=32768,"invalid canvas occluder vertex"); }
    double area=0;
    for (std::size_t i=0;i<shape.points.size();++i) {
        const auto& a=shape.points[i]; const auto& b=shape.points[(i+1)%shape.points.size()];
        require(std::hypot(double(a[0])-b[0],double(a[1])-b[1])>=1.0/1024,"degenerate canvas occluder edge");
        area+=double(a[0])*b[1]-double(b[0])*a[1];
    }
    require(std::abs(area)>1.0/1024,"degenerate canvas occluder area");
    scene.occluders.push_back(std::move(shape));
}

inline void refresh_environment(CanvasScene& scene) {
    std::shared_ptr<const std::vector<CanvasLight>> lights;
    if (!scene.lights.empty()) {
        auto visible=std::make_shared<std::vector<CanvasLight>>();
        visible->reserve(scene.lights.size());
        for (auto light : scene.lights) if (light.enabled) {
            if (!light.directional) {
                light.location=scene.projection.map({light.location[0]+light.offset[0],light.location[1]+light.offset[1]});
                light.height*=scene.projection.zoom;
                for(auto& n:light.size) n*=scene.projection.zoom;
            }
            visible->push_back(std::move(light));
        }
        std::stable_partition(visible->begin(),visible->end(),[](const auto& light){return light.directional;});
        lights=std::move(visible);
    }
    std::shared_ptr<const CanvasContours> contours;
    if (!scene.occluders.empty()) {
        auto visible=std::make_shared<CanvasContours>();
        std::size_t edge=0;
        for (const auto& shape:scene.occluders) if (shape.enabled) {
            visible->ranges[visible->count++]={float(edge),float(shape.points.size()),float(shape.mask),shape.sdf?1.f:0.f};
            const auto projected=[&](std::size_t i) {
                const auto& p=shape.points[i];
                return scene.projection.map({p[0]+shape.origin[0]+shape.offset[0],p[1]+shape.origin[1]+shape.offset[1]});
            };
            for (std::size_t i=0;i<shape.points.size();++i) {
                const auto a=projected(i),b=projected((i+1)%shape.points.size());
                visible->edges[edge++]={a[0],a[1],b[0],b[1]};
            }
        }
        contours=std::move(visible);
    }
    for(auto& quad:scene.quads) {
        quad.draw.lights=quad.draw.program->receives_lights?lights:nullptr;
        quad.draw.contours=contours;
        quad.draw.projection=scene.projection;
    }
}

// Signed scene directives are decoded by the existing scene tokenizer. A
// texture lookup must reject an index into an unsigned/loose texture row.
template<class Token,class GetInt,class GetReal,class ReadUniform,class GetProgram,class GetTexture>
void read(CanvasScene& scene, bool node, bool maps, int light_mask, Token token, GetInt integer, GetReal real,
          ReadUniform read_uniform, GetProgram get_program, GetTexture get_texture) {
    const auto id=identifier(token());
    const auto child=node?identifier(token()):std::string{};
    require(node?scene.nodes.size()<64:scene.quads.size()<64,"too many canvas mounts");
    if (node) require(std::none_of(scene.nodes.begin(),scene.nodes.end(),[&](const auto& n){return n.panel==id&&n.node==child;}),"duplicate canvas node");
    else require(std::none_of(scene.quads.begin(),scene.quads.end(),[&](const auto& q){return q.id==id;}),"duplicate canvas quad");
    CanvasItemDraw draw;
    require(light_mask>=0&&light_mask<=65535,"invalid canvas item light mask");
    draw.light_mask=static_cast<unsigned>(light_mask);
    draw.program=get_program(token());
    require(!node||!draw.program->reads_screen(),"canvas screen readers require the primary viewport, not a native child node");
    require(!node||draw.program->blend==CanvasBlend::Mix,"canvas destination blend requires the primary viewport");
    const int texture=integer();
    require(texture>=-1,"invalid canvas texture index");
    if (texture!=-1) draw.texture=get_texture(texture);
    if (maps) {
        require(draw.program->indexed_quad,"canvas material inputs require the current quad ABI");
        const auto normal=integer(), specular=integer();
        require(normal>=-1&&specular>=-1,"invalid canvas material map index");
        if (normal>=0) draw.normal_texture=get_texture(normal);
        if (specular>=0) draw.specular_texture=get_texture(specular);
        for (auto& lane:draw.specular_shininess) { lane=real(); require(lane>=0&&lane<=1,"invalid canvas specular factor"); }
    }
    const auto safe=[](float f) { return std::isfinite(f)&&std::abs(f)<=32768; };
    if (!node) {
        for (auto& k:draw.size) { k=real(); require(k>0&&k<=8192,"invalid canvas quad size"); }
        for (auto& k:draw.transform) { k=real(); require(safe(k),"invalid canvas affine"); }
        require(double(draw.transform[0])*draw.transform[3]-double(draw.transform[1])*draw.transform[2]!=0,"singular canvas affine");
        const int clipped=integer(); require(clipped==0||clipped==1,"invalid canvas clip flag");
        if (clipped) {
            const CanvasRect clip{integer(),integer(),integer(),integer()};
            require(std::abs(double(clip.x))<=32768&&std::abs(double(clip.y))<=32768&&
                clip.width>0&&clip.height>0&&clip.width<=8192&&clip.height<=8192,"invalid canvas clip");
            draw.clip=clip;
        }
    }
    const int color=integer(); require(color==0||color==1,"invalid canvas color flag");
    if (color) for (auto& c:draw.color) { c=real(); require(c>=0&&c<=1,"invalid canvas draw color"); }
    require(integer()==static_cast<int>(draw.program->uniforms.size()),"canvas uniform count differs from reflection");
    std::size_t slot=0;
    for(const auto& u:draw.program->uniforms){
        if(u.scope!=ShaderUniformScope::Global){
            const auto value=read_uniform(u);
            std::copy_n(value.slots.begin(),u.columns,draw.values.begin()+slot);
        }
        slot+=u.columns;
    }
    if (node) scene.nodes.push_back({id,child,std::move(draw),color==1});
    else scene.quads.push_back({id,std::move(draw)});
}

inline CanvasItemDraw snapshot(const CanvasItemDraw& live,const std::vector<ShaderUniform>& globals) {
    auto draw=live;
    std::size_t slot=0;
    for(const auto& u:draw.program->uniforms){
        const auto first=slot;
        slot+=u.columns;
        if (u.scope!=ShaderUniformScope::Global) continue;
        const auto found=std::lower_bound(globals.begin(),globals.end(),u.name,
            [](const auto& row,const std::string& name){return row.name<name;});
        require(found!=globals.end()&&found->name==u.name&&found->scope==ShaderUniformScope::Global&&
            same_shader_type(*found,u),"canvas global uniform missing or incompatible");
        std::copy_n(found->value.slots.begin(),u.columns,draw.values.begin()+first);
    }
    return draw;
}

inline CanvasItemDraw snapshot(const CanvasQuad& quad,const std::vector<ShaderUniform>& globals) {
    auto draw=snapshot(quad.draw,globals);
    if (quad.frame) {
        draw.frame=quad.frame;
        draw.frame_slot=quad.id;
    }
    return draw;
}

}
} // namespace domiro
