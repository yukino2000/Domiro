// SPDX-License-Identifier: MIT
#include "property_clip.hpp"
#include "clip_sampling.hpp"
#include <json.hpp>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace domiro::animation {
namespace {
using Json = nlohmann::json;

void require(bool valid, const char* reason) {
    if (!valid) throw std::invalid_argument(reason);
}

void fields(const Json& row, std::initializer_list<std::string_view> names) {
    require(row.is_object(), "property clip expected an object");
    for (auto i = row.begin(); i != row.end(); ++i)
        require(std::find(names.begin(), names.end(), i.key()) != names.end(), "unknown property clip field");
}

const Json& field(const Json& row, const char* name) {
    const auto i = row.find(name);
    if (i == row.end()) throw std::invalid_argument(std::string("missing property clip field: ") + name);
    return *i;
}

void list(const Json& value, std::size_t max, const char* reason) {
    require(value.is_array() && !value.empty() && value.size() <= max, reason);
}

const std::string& text(const Json& v) {
    require(v.is_string(), "property clip expected a string");
    const auto& s = v.get_ref<const std::string&>();
    require(!s.empty() && std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; }),
            "invalid property clip string");
    return s;
}

double number(const Json& v) {
    require(v.is_number(), "property clip expected a number");
    const double n = v.get<double>();
    require(std::isfinite(n), "nonfinite property clip number");
    return n;
}

std::size_t index(const Json& v) {
    require(v.is_number_unsigned() || (v.is_number_integer() && v.get<std::int64_t>() >= 0),
            "property target index must be a nonnegative integer");
    const auto n = v.get<std::uint64_t>();
    require(n <= std::numeric_limits<std::size_t>::max(), "property target index overflow");
    return static_cast<std::size_t>(n);
}

template<std::size_t N>
std::array<double,N> tuple(const Json& v) {
    require(v.is_array() && v.size() == N, "property clip tuple has wrong dimension");
    std::array<double,N> result;
    for (std::size_t i = 0; i < N; ++i) result[i] = number(v[i]);
    return result;
}

std::array<double,9> inverseModelBasis(std::array<double,9> m) {
    double scale = 0;
    for (const auto n : m) scale = std::max(scale,std::abs(n));
    require(scale > 0, "property model basis is singular");
    for (auto& n : m) n /= scale;
    const auto [a,b,c,d,e,f,g,h,i] = m;
    std::array<double,9> adj{e*i-f*h,c*h-b*i,b*f-c*e,f*g-d*i,a*i-c*g,c*d-a*f,d*h-e*g,b*g-a*h,a*e-b*d};
    const double det = a*adj[0] + b*adj[3] + c*adj[6];
    require(det > 0, "property model basis must be right-handed and nonsingular");
    for (auto& n : adj) {
        n = (n/det)/scale;
        require(std::isfinite(n), "property model basis inverse outside finite range");
    }
    return adj;
}

ShaderScalar uniformScalar(const Json& row) {
    if (!row.contains("scalar")) return ShaderScalar::Float; // Sealed float/vector targets.
    const auto type=discrete_shader_scalar(text(row.at("scalar")));
    require(type!=ShaderScalar::Float,"invalid discrete shader property type");
    return type;
}

std::size_t uniformColumns(const Json& row,std::size_t rows,ShaderScalar scalar) {
    if(!row.contains("columns"))return 1;
    const auto columns=index(row.at("columns"));
    require(columns>=2&&columns==rows&&scalar==ShaderScalar::Float,"invalid shader matrix shape");
    return columns;
}

PropertyTarget target(const Json& row) {
    const auto& kind = text(field(row,"kind"));
    const auto& id = text(field(row,"id"));
    if (kind == "model.rotation" || kind == "model.position" || kind == "model.scale") {
        fields(row,{"kind","id","triangleOffset","triangleCount","pivot","basis","parentBasis"});
        auto offset = index(field(row,"triangleOffset")), count = index(field(row,"triangleCount"));
        require(count && count <= std::numeric_limits<std::size_t>::max()-offset, "invalid property target triangle range");
        const auto basis = tuple<9>(field(row,"basis")), parent = tuple<9>(field(row,"parentBasis"));
        (void)inverseModelBasis(parent);
        const auto modelKind = kind == "model.rotation" ? PropertyKind::ModelRotation
                             : kind == "model.position" ? PropertyKind::ModelPosition : PropertyKind::ModelScale;
        return {modelKind,id,PropertyModelTarget{offset,count,tuple<3>(field(row,"pivot")),basis,parent,inverseModelBasis(basis)}};
    }
    if (kind == "material.opacity") {
        fields(row,{"kind","id","slot"});
        const auto slot = index(field(row,"slot"));
        require(slot > 0, "property material slot is one-based");
        return {PropertyKind::MaterialOpacity,id,PropertyMaterialTarget{slot}};
    }
    if (kind == "material.uniform") {
        fields(row,{"kind","id","slot","name","components","instance","scalar","columns"});
        const auto slot = index(field(row,"slot")), components = index(field(row,"components"));
        require(slot > 0 && components >= 1 && components <= 4, "invalid shader uniform slot or component count");
        const auto& name = text(field(row,"name"));
        const auto scalar=uniformScalar(row);
        const auto columns=uniformColumns(row,components,scalar);
        require(columns==1||!row.contains("instance"),"matrix instance uniforms are not supported by Godot");
        return {PropertyKind::MaterialUniform,id,PropertyUniformTarget{
            slot,components,name,row.contains("instance") ? text(row.at("instance")) : std::string{},
            PropertyShaderHost::Material,{},scalar,columns}};
    }
    if (kind == "shader.uniform") {
        fields(row,{"kind","host","id","node","name","components","scalar","columns"});
        const auto& selector = text(field(row,"host"));
        const auto components = index(field(row,"components"));
        require(components >= 1 && components <= 4, "invalid shader uniform component count");
        for (auto host : {PropertyShaderHost::FogVolume,PropertyShaderHost::Sky,PropertyShaderHost::CanvasItem,
                          PropertyShaderHost::PanelNode,PropertyShaderHost::ParticleEmitter,
                          PropertyShaderHost::TextureBlit,PropertyShaderHost::Global}) {
            if (selector != shaderHostSelector(host)) continue;
            const bool node = row.contains("node");
            require(node == (host == PropertyShaderHost::PanelNode), "only panel shader uniforms require a node");
            require(host != PropertyShaderHost::Global || id == "project", "global shader uniforms belong to the project");
            const auto scalar=uniformScalar(row);
            return {PropertyKind::ShaderUniform,id,PropertyUniformTarget{0,components,text(field(row,"name")),{},host,
                node ? text(row.at("node")) : std::string{},scalar,uniformColumns(row,components,scalar)}};
        }
        throw std::invalid_argument("unknown shader uniform host");
    }
    if (kind == "panel.position" || kind == "panel.scale" || kind == "panel.rotation") {
        fields(row,{"kind","id","node","space"});
        const auto k = kind == "panel.position" ? PropertyKind::PanelPosition
                     : kind == "panel.scale" ? PropertyKind::PanelScale : PropertyKind::PanelRotation;
        std::string node;
        if (row.contains("node")) node = text(row.at("node"));
        const bool travel = row.contains("space");
        require(!travel || (k == PropertyKind::PanelPosition && node.empty() && text(row.at("space")) == "travel"),
                "travel space requires a panel position target without a child node");
        return {k,id,PropertyPanelTarget{travel,std::move(node)}};
    }
    if(kind=="camera.view"){
        fields(row,{"kind","id","projection"});
        const auto& p=field(row,"projection");
        require(p=="perspective"||p=="orthographic","invalid animated camera projection");
        return {PropertyKind::CameraView,id,PropertyCameraTarget{p=="perspective"}};
    }
    if(kind=="light.position"||kind=="light.direction"){
        fields(row,{"kind","id"});
        return {kind=="light.position"?PropertyKind::LightPosition:PropertyKind::LightDirection,id,PropertyLightTarget{}};
    }
    for(const auto& entry : {std::pair{"canvasLight.position",PropertyKind::CanvasLightPosition},
        std::pair{"canvasLight.enabled",PropertyKind::CanvasLightEnabled},
        std::pair{"canvasOccluder.position",PropertyKind::CanvasOccluderPosition},
        std::pair{"canvasOccluder.enabled",PropertyKind::CanvasOccluderEnabled}}) {
        if (kind!=entry.first) continue;
        fields(row,{"kind","id"});
        return {entry.second,id,PropertyCanvasTarget{}};
    }
    throw std::invalid_argument("unknown property clip target kind");
}

std::array<double,3> lightPosition(std::array<double,3> p) {
    for(auto n:p)require(std::isfinite(n)&&std::abs(n)<=std::numeric_limits<float>::max(),
                         "light position requires finite binary32 coordinates");
    return p;
}

std::array<double,3> lightDirection(std::array<double,3> p) {
    const auto scale=std::max({std::abs(p[0]),std::abs(p[1]),std::abs(p[2])});
    require(scale>0&&std::isfinite(scale)&&scale<=std::numeric_limits<float>::max(),
            "light direction requires a nonzero finite binary32 vector");
    for(auto& n:p)n/=scale;
    const auto norm=std::hypot(p[0],p[1],p[2]);
    for(auto& n:p)n/=norm;
    return p;
}

Quaternion rotationComponents(std::array<double,4> values) {
    const auto [x,y,z,w] = values;
    require(std::abs(std::hypot(std::hypot(x,y),std::hypot(z,w))-1) <= 1e-5,
            "property rotation must be a unit XYZW quaternion");
    return detail::normalize({x,y,z,w});
}
Quaternion rotation(const Json& v) { return rotationComponents(tuple<4>(v)); }

std::array<double,3> modelScaleComponents(std::array<double,3> p) {
    for (const auto n : p) require(n > 0, "property model scale must be strictly positive");
    return p;
}
std::array<double,3> modelScale(const Json& v) { return modelScaleComponents(tuple<3>(v)); }

double opacityComponent(double value) {
    require(value >= 0 && value <= 1, "property opacity outside [0,1]");
    return value;
}
double opacity(const Json& v) { return opacityComponent(number(v)); }

PropertyUniformValue uniformComponents(PropertyUniformValue result,std::size_t components) {
    for(std::size_t i=0;i<components;++i){
        const auto n=result.data[i];
        require(std::abs(n)<=std::numeric_limits<float>::max()&&(n==0||static_cast<float>(n)!=0),
                "shader uniform key is outside float range");
    }
    return result;
}

std::int32_t int32Component(double n) {
    require(std::trunc(n)==n && n>=std::numeric_limits<std::int32_t>::min() &&
            n<=std::numeric_limits<std::int32_t>::max(),"shader uniform requires a signed int32");
    return static_cast<std::int32_t>(n);
}

std::uint32_t uint32Component(double n) {
    require(std::trunc(n)==n && n>=0 && n<=std::numeric_limits<std::uint32_t>::max(),
            "shader uniform requires an unsigned uint32");
    return static_cast<std::uint32_t>(n);
}

PropertyUniformValue uniform(const Json& v, const PropertyUniformTarget& target) {
    const auto width=target.components*target.columns;
    if (width!=1) require(v.is_array() && v.size()==width,"shader uniform key has wrong width");
    const auto lane=[&](std::size_t i) -> const Json& {return width==1 ? v : v[i];};
    PropertyUniformValue result;
    if (target.scalar==ShaderScalar::Bool) {
        auto& values=result.discrete.emplace<PropertyUniformValue::Bools>();
        for(std::size_t i=0;i<width;++i){
            require(lane(i).is_boolean(),"shader uniform requires a boolean");
            values[i]=lane(i).get<bool>();
        }
        return result;
    }
    if (target.scalar==ShaderScalar::Int) {
        auto& values=result.discrete.emplace<PropertyUniformValue::Ints>();
        for(std::size_t i=0;i<width;++i) values[i]=int32Component(number(lane(i)));
        return result;
    }
    if (target.scalar==ShaderScalar::UInt) {
        auto& values=result.discrete.emplace<PropertyUniformValue::UInts>();
        for(std::size_t i=0;i<width;++i) values[i]=uint32Component(number(lane(i)));
        return result;
    }
    for(std::size_t i=0;i<width;++i) result.data[i]=number(lane(i));
    return uniformComponents(result,width);
}

std::array<double,2> panelPositionComponents(std::array<double,2> p,bool travel) {
    for (const auto n : p) require(travel ? n >= 0 && n <= 1 : std::abs(n) <= maxPanelPositionDip,
                                  "panel position outside its coordinate space");
    return p;
}
std::array<double,2> panelPosition(const Json& v,bool travel) { return panelPositionComponents(tuple<2>(v),travel); }

std::array<double,2> panelScaleComponents(std::array<double,2> p) {
    for (const auto n : p) require(n > 0 && n <= maxPanelScale, "panel scale must be positive and bounded");
    return p;
}
std::array<double,2> panelScale(const Json& v) { return panelScaleComponents(tuple<2>(v)); }

double panelRotationComponent(double degrees) {
    require(std::abs(degrees) <= maxPanelRotationDegrees, "panel rotation outside degree bounds");
    return degrees;
}
double panelRotation(const Json& v) { return panelRotationComponent(number(v)); }

std::array<double,2> canvasOffset(std::array<double,2> p) {
    for(auto v:p) require(std::abs(v)<=32768,"canvas offset outside bounds");
    return p;
}
PropertyUniformValue canvasBoolean(bool value) {
    return {{},PropertyUniformValue::Bools{value}};
}

template<class Read>
auto keys(const Json& rows, double duration, Read read) {
    using T = decltype(read(rows.front()));
    std::vector<Key<T>> result;
    result.reserve(rows.size());
    for (const auto& row : rows) {
        fields(row,{"time","value"});
        const double time = number(field(row,"time"));
        require(result.empty() ? time == 0 : time > result.back().time && time <= duration,
                "property key times must start at zero and strictly increase within duration");
        result.push_back({time,read(field(row,"value"))});
    }
    return result;
}

Quaternion blend(Quaternion a, Quaternion b, double t) { return detail::slerp(a,b,t); }
double blend(double a, double b, double t) { return (1-t)*a + t*b; }
std::array<double,2> blend(std::array<double,2> a, std::array<double,2> b, double t) {
    return {blend(a[0],b[0],t),blend(a[1],b[1],t)};
}
std::array<double,3> blend(std::array<double,3> a, std::array<double,3> b, double t) {
    return {blend(a[0],b[0],t),blend(a[1],b[1],t),blend(a[2],b[2],t)};
}
CameraPose blend(const CameraPose& a,const CameraPose& b,double t){
    return {blend(a.focus,b.focus,t),blend(a.rotation,b.rotation,t),
            blend(a.distance,b.distance,t),blend(a.size,b.size,t)};
}
PropertyUniformValue blend(PropertyUniformValue a, const PropertyUniformValue& b, double t, std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) a.data[i] = blend(a.data[i],b.data[i],t);
    return a;
}
} // namespace

std::string_view shaderHostSelector(PropertyShaderHost host) {
    switch (host) {
    case PropertyShaderHost::Material: return "material";
    case PropertyShaderHost::FogVolume: return "fogVolume";
    case PropertyShaderHost::Sky: return "sky";
    case PropertyShaderHost::CanvasItem: return "canvasItem";
    case PropertyShaderHost::PanelNode: return "panel";
    case PropertyShaderHost::ParticleEmitter: return "particleEmitter";
    case PropertyShaderHost::TextureBlit: return "textureBlit";
    case PropertyShaderHost::Global: return "shaderGlobal";
    }
    throw std::invalid_argument("unknown shader uniform host");
}

PropertyTarget parsePropertyTarget(std::string_view input) {
    auto parsed=target(Json::parse(input.begin(),input.end()));
    require(parsed.kind!=PropertyKind::CameraView,"camera.view is an animation track only");
    return parsed;
}

PropertyUniformValue parseUniformValue(const PropertyUniformTarget& binding,std::string_view json) {
    return uniform(Json::parse(json.begin(),json.end()),binding);
}

PropertyValue parsePropertyValue(const PropertyTarget& target,const bool* c,std::size_t count) {
    if (canvasVisibility(target.kind)) {
        require(c&&count==1,"canvas visibility requires one boolean");
        return canvasBoolean(c[0]);
    }
    const auto* uniform=std::get_if<PropertyUniformTarget>(&target.metadata);
    require(uniform && uniform->scalar==ShaderScalar::Bool,"boolean property value requires a bool or bvec shader uniform");
    require(c && count==uniform->components && count>=1 && count<=4,"property value width differs from its destination");
    PropertyUniformValue::Bools lanes{};
    std::copy_n(c,count,lanes.begin());
    return PropertyUniformValue{{},lanes};
}

PropertyValue parsePropertyValue(const PropertyTarget& binding, const double* c, std::size_t count) {
    require(c&&count>=1&&count<=16&&std::all_of(c,c+count,[](double n){return std::isfinite(n);}),
            "expected finite typed property components");
    const auto width=[&](std::size_t n){require(count==n,"property value width differs from its destination");};
    switch (binding.kind) {
    case PropertyKind::CameraView: throw std::invalid_argument("camera.view is an animation track only");
    case PropertyKind::ModelRotation: width(4); return rotationComponents({c[0],c[1],c[2],c[3]});
    case PropertyKind::ModelPosition: width(3); return std::array<double,3>{c[0],c[1],c[2]};
    case PropertyKind::ModelScale: width(3); return modelScaleComponents({c[0],c[1],c[2]});
    case PropertyKind::LightPosition: width(3); return lightPosition({c[0],c[1],c[2]});
    case PropertyKind::LightDirection: width(3); return lightDirection({c[0],c[1],c[2]});
    case PropertyKind::MaterialOpacity: width(1); return opacityComponent(c[0]);
    case PropertyKind::ShaderUniform:
    case PropertyKind::MaterialUniform: {
        const auto& uniform=std::get<PropertyUniformTarget>(binding.metadata);
        width(uniform.components*uniform.columns);
        require(uniform.scalar!=ShaderScalar::Bool,"shader uniform requires a boolean");
        if (uniform.scalar==ShaderScalar::Int) {
            PropertyUniformValue::Ints lanes{};
            for(std::size_t i=0;i<count;++i) lanes[i]=int32Component(c[i]);
            return PropertyUniformValue{{},lanes};
        }
        if (uniform.scalar==ShaderScalar::UInt) {
            PropertyUniformValue::UInts lanes{};
            for(std::size_t i=0;i<count;++i) lanes[i]=uint32Component(c[i]);
            return PropertyUniformValue{{},lanes};
        }
        PropertyUniformValue value;
        std::copy_n(c,count,value.data.begin());
        return uniformComponents(value,count);
    }
    case PropertyKind::PanelPosition:
        width(2); return panelPositionComponents({c[0],c[1]},std::get<PropertyPanelTarget>(binding.metadata).travel);
    case PropertyKind::PanelScale: width(2); return panelScaleComponents({c[0],c[1]});
    case PropertyKind::PanelRotation: width(1); return panelRotationComponent(c[0]);
    case PropertyKind::CanvasLightPosition: case PropertyKind::CanvasOccluderPosition:
        width(2); return canvasOffset({c[0],c[1]});
    case PropertyKind::CanvasLightEnabled: case PropertyKind::CanvasOccluderEnabled:
        throw std::invalid_argument("canvas visibility requires a boolean");
    }
    throw std::invalid_argument("unknown typed destination");
}

std::vector<PropertyClip> parsePropertyClips(std::string_view arrayJson) {
    Json rows = Json::parse(arrayJson.begin(),arrayJson.end(),nullptr,false);
    list(rows,64,"expected 1 to 64 property clips");
    std::set<std::string_view> ids;
    std::size_t keyCount = 0;
    std::vector<PropertyClip> clips;
    clips.reserve(rows.size());
    for (const auto& row : rows) {
        fields(row,{"id","duration","tracks"});
        PropertyClip clip;
        const auto& id = text(field(row,"id"));
        require(ids.emplace(id).second, "duplicate property clip ID");
        clip.id_ = id;
        clip.duration_ = number(field(row,"duration"));
        require(clip.duration_ > 0 && clip.duration_ <= 3600, "property clip duration outside (0,3600]");
        const auto& tracks = field(row,"tracks");
        list(tracks,64,"expected 1 to 64 property tracks per clip");
        std::set<std::tuple<PropertyKind,PropertyShaderHost,std::string,std::string,std::string>> destinations;
        clip.tracks_.reserve(tracks.size());
        clip.targets_.reserve(tracks.size());
        for (const auto& row : tracks) {
            fields(row,{"target","interpolation","keys"});
            auto binding = target(field(row,"target"));
            const auto* panel = std::get_if<PropertyPanelTarget>(&binding.metadata);
            const auto* shader = std::get_if<PropertyUniformTarget>(&binding.metadata);
            require(destinations.emplace(binding.kind,shader ? shader->host : PropertyShaderHost::Material,binding.id,
                                         shader ? (shader->host==PropertyShaderHost::Material ? shader->instance : shader->node)
                                                : panel ? panel->node : std::string{},
                                         shader ? shader->name : std::string{}).second,
                    "duplicate property clip target");
            bool step = false;
            if (const auto i = row.find("interpolation"); i != row.end()) {
                const auto& mode = text(*i);
                require(mode == "linear" || mode == "step", "unknown property interpolation");
                step = (mode == "step");
            }
            if (shader && shader->scalar!=ShaderScalar::Float) {
                require(!row.contains("interpolation") || step,"discrete shader tracks require step interpolation");
                step=true;
            }
            if (canvasVisibility(binding.kind)) {
                require(!row.contains("interpolation")||step,"canvas visibility requires step interpolation");
                step=true;
            }
            const auto& values = field(row,"keys");
            list(values,256,"expected 1 to 256 property keys per track");
            keyCount += values.size();
            require(keyCount <= 16384, "property clip key budget exceeded");
            using Clip = PropertyClip;
            switch (binding.kind) {
            case PropertyKind::ModelRotation:
                clip.tracks_.emplace_back(Clip::Channel<Quaternion>{keys(values,clip.duration_,rotation),step});
                break;
            case PropertyKind::ModelPosition:
                clip.tracks_.emplace_back(Clip::Channel<std::array<double,3>>{keys(values,clip.duration_,tuple<3>),step});
                break;
            case PropertyKind::ModelScale:
                clip.tracks_.emplace_back(Clip::Channel<std::array<double,3>>{keys(values,clip.duration_,modelScale),step});
                break;
            case PropertyKind::CameraView: {
                const bool perspective=std::get<PropertyCameraTarget>(binding.metadata).perspective;
                clip.tracks_.emplace_back(Clip::Channel<CameraPose>{keys(values,clip.duration_,[&](const Json& v){
                    const auto a=tuple<9>(v);
                    const double magnitude=std::max({std::abs(a[0]),std::abs(a[1]),std::abs(a[2])});
                    require(a[7]>=0.001 && a[7]<=1e8 && magnitude<=1e8 && magnitude<=a[7]*1e5,
                            "animated camera distance outside safe coordinate range");
                    require(a[8]>=0.001 && (perspective?a[8]<180:a[8]<=1e8),"invalid animated camera size");
                    return CameraPose{{a[0],a[1],a[2]},rotationComponents({a[3],a[4],a[5],a[6]}),a[7],a[8]};
                }),step});
                break;
            }
            case PropertyKind::LightPosition:
                clip.tracks_.emplace_back(Clip::Channel<std::array<double,3>>{
                    keys(values,clip.duration_,[](const Json& v){return lightPosition(tuple<3>(v));}),step});
                break;
            case PropertyKind::LightDirection: {
                auto samples=keys(values,clip.duration_,[](const Json& v){return lightDirection(tuple<3>(v));});
                if(!step)for(std::size_t i=1;i<samples.size();++i){
                    const auto& a=samples[i-1].value;
                    const auto& b=samples[i].value;
                    require(a[0]*b[0]+a[1]*b[1]+a[2]*b[2]>-.999999,
                            "opposed light directions require an intermediate key or step interpolation");
                }
                clip.tracks_.emplace_back(Clip::Channel<std::array<double,3>>{std::move(samples),step});
                break;
            }
            case PropertyKind::MaterialOpacity:
                clip.tracks_.emplace_back(Clip::Channel<double>{keys(values,clip.duration_,opacity),step});
                break;
            case PropertyKind::ShaderUniform:
            case PropertyKind::MaterialUniform:
                clip.tracks_.emplace_back(Clip::Channel<PropertyUniformValue>{
                    keys(values,clip.duration_,[shader](const Json& v) { return uniform(v,*shader); }),step});
                break;
            case PropertyKind::PanelPosition:
                clip.tracks_.emplace_back(Clip::Channel<std::array<double,2>>{
                    keys(values,clip.duration_,[panel](const Json& v) { return panelPosition(v,panel->travel); }),step});
                break;
            case PropertyKind::PanelScale:
                clip.tracks_.emplace_back(Clip::Channel<std::array<double,2>>{keys(values,clip.duration_,panelScale),step});
                break;
            case PropertyKind::PanelRotation:
                clip.tracks_.emplace_back(Clip::Channel<double>{keys(values,clip.duration_,panelRotation),step});
                break;
            case PropertyKind::CanvasLightPosition: case PropertyKind::CanvasOccluderPosition:
                clip.tracks_.emplace_back(Clip::Channel<std::array<double,2>>{
                    keys(values,clip.duration_,[](const Json& v){return canvasOffset(tuple<2>(v));}),step});
                break;
            case PropertyKind::CanvasLightEnabled: case PropertyKind::CanvasOccluderEnabled:
                clip.tracks_.emplace_back(Clip::Channel<PropertyUniformValue>{
                    keys(values,clip.duration_,[](const Json& v) {
                        require(v.is_boolean(),"canvas visibility requires a boolean");
                        return canvasBoolean(v.get<bool>());
                    }),true});
                break;
            }
            clip.targets_.push_back(std::move(binding));
        }
        clips.push_back(std::move(clip));
    }
    return clips;
}

void PropertyClip::sample(double seconds, Playback mode, std::vector<PropertyValue>& output) const {
    const double time = detail::clipTime(seconds,duration_,mode);
    output.resize(tracks_.size());
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        output[i] = std::visit([&](const auto& channel) -> PropertyValue {
            return detail::sampleChannel(channel.keys,time,channel.keys.front().value,
                [&](const auto& a, const auto& b, double t) {
                    if(channel.step)return a;
                    if constexpr(std::is_same_v<std::decay_t<decltype(a)>,PropertyUniformValue>){
                        const auto& uniform=std::get<PropertyUniformTarget>(targets_[i].metadata);
                        return blend(a,b,t,unsigned(uniform.components)*uniform.columns);
                    } else if constexpr(std::is_same_v<std::decay_t<decltype(a)>,std::array<double,3>>){
                        auto sample=blend(a,b,t);
                        return targets_[i].kind==PropertyKind::LightDirection ? lightDirection(sample) : sample;
                    } else return blend(a,b,t);
                });
        },tracks_[i]);
    }
}

} // namespace domiro::animation
