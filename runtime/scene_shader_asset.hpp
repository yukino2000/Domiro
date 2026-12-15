// SPDX-License-Identifier: MIT
#pragma once

#include "scene_shader.hpp"
#include "scene_particles.hpp"

#include <algorithm>
#include <charconv>
#include <string_view>

namespace domiro::shader_asset {
inline constexpr std::size_t max_asset_bytes = 4 * 1024 * 1024, max_gl_bytes = 64 * 1024, max_vk_bytes = 256 * 1024;
inline void require(bool valid, const char* message) { if (!valid) throw std::invalid_argument(message); }
inline std::string_view token(std::string_view& line) {
    const auto start = line.find_first_not_of(" \t");
    require(start != line.npos, "missing shader artifact field");
    line.remove_prefix(start);
    const auto part = line.substr(0, line.find_first_of(" \t"));
    line.remove_prefix(part.size());
    return part;
}
inline void end(std::string_view line) {
    require(line.find_first_not_of(" \t") == line.npos, "unexpected trailing shader artifact fields");
}
template<class T> T number(std::string_view& line) {
    auto field = token(line);
    T value{};
    const auto parsed = std::from_chars(field.data(),field.data()+field.size(),value);
    require(parsed.ec == std::errc{} && parsed.ptr == field.data()+field.size(), "invalid shader artifact number");
    return value;
}
inline void uniform_type(ShaderUniform& uniform,std::string_view type) {
    uniform.scalar=discrete_shader_scalar(type);
    if (uniform.scalar!=ShaderScalar::Float) { uniform.components=1; return; }
    if (const auto width=shader_vector_width(type); width && (type.front()=='i' || type.front()=='b' || type.front()=='u')) {
        uniform.scalar=type.front()=='i'?ShaderScalar::Int:type.front()=='b'?ShaderScalar::Bool:ShaderScalar::UInt;
        uniform.components=width;
        return;
    }
    if(type.size()==4 && type.substr(0,3)=="mat" && type[3]>='2' && type[3]<='4'){
        uniform.columns=uniform.components=static_cast<std::uint8_t>(type[3]-'0');
        require(uniform.scope!=ShaderUniformScope::Instance,"matrix instance uniforms are not supported by Godot");
        return;
    }
    require(type.size()==1 && type[0]>='1' && type[0]<='4',"invalid shader uniform type");
    uniform.components=static_cast<std::uint8_t>(type[0]-'0');
}
inline ShaderParameterValue uniform_value(std::string_view& line,const ShaderUniform& uniform) {
    ShaderParameterValue value;
    for (unsigned col=0;col<uniform.columns;++col) for(unsigned row=0;row<uniform.components;++row) {
        auto& slot=value.slots[col];
        if (uniform.scalar==ShaderScalar::Bool) {
            const auto word=token(line);
            require(word=="true" || word=="false","shader bool must be true or false");
            slot.set_integer(word=="true",row);
        } else if (uniform.scalar==ShaderScalar::Int) slot.set_integer(number<std::int32_t>(line),row);
        else if (uniform.scalar==ShaderScalar::UInt) slot.set_unsigned_integer(number<std::uint32_t>(line),row);
        else slot.set_real(row,number<float>(line));
    }
    require(valid_shader_value(uniform,value),"invalid shader uniform value");
    return value;
}
inline int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
inline std::uint8_t byte(std::string_view hex, std::size_t index) {
    const auto hi = hex_digit(hex[2*index]), lo = hex_digit(hex[2*index+1]);
    require(hi >= 0 && lo >= 0, "invalid hexadecimal shader artifact bytes");
    return static_cast<std::uint8_t>(16*hi+lo);
}
inline bool path_name(std::string_view name) {
    return name.size() == 75 && name.substr(0,7) == "shader-" && name.substr(71) == ".dsh" &&
        std::all_of(name.begin()+7,name.begin()+71,[](char c) { return hex_digit(c)>=0; });
}
inline bool identifier(std::string_view name) {
    const auto letter=[](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    return !name.empty() && name.size() <= 64 && letter(name.front()) &&
        std::all_of(name.begin()+1,name.end(),[&](char c) { return letter(c) || (c >= '0' && c <= '9'); });
}
inline ShaderMode shader_mode(std::string_view mode) {
    if (mode=="spatial") return ShaderMode::Spatial;
    if (mode=="canvas_item") return ShaderMode::CanvasItem;
    if (mode=="particles") return ShaderMode::Particles;
    if (mode=="sky") return ShaderMode::Sky;
    if (mode=="fog") return ShaderMode::Fog;
    if (mode=="texture_blit") return ShaderMode::TextureBlit;
    throw std::invalid_argument("unknown shader artifact mode");
}
inline std::string decode_gl(std::string_view hex) {
    require(!hex.empty() && hex.size()%2==0 && hex.size()/2<=max_gl_bytes,"invalid OpenGL shader stage size");
    std::string source(hex.size()/2,'\0');
    for (std::size_t i=0;i<source.size();++i) {
        const auto c=byte(hex,i);
        require(c=='\n' || c=='\r' || c=='\t' || (c>=32 && c<=126),"non-ASCII compiled OpenGL shader stage");
        source[i]=static_cast<char>(c);
    }
    return source;
}
inline std::vector<std::uint32_t> decode_vk(std::string_view hex) {
    require(hex.size()>=40 && hex.size()%8==0 && hex.size()/2<=max_vk_bytes,"invalid Vulkan shader stage size");
    std::vector<std::uint32_t> words(hex.size()/8);
    for (std::size_t i=0;i<words.size();++i)
        for (unsigned k=0;k<4;++k) words[i]|=std::uint32_t(byte(hex,i*4+k))<<(8*k);
    require(words[0]==0x07230203 && words[1]==0x00010000 && words[4]==0,"invalid Vulkan 1.0 shader stage header");
    return words;
}

inline void validate_vk_entry(const std::vector<std::uint32_t>& words,std::string_view stage) {
    const std::uint32_t model = stage=="vertex" || stage=="pick_vertex" || stage=="shadow_vertex" ||
        stage=="trail_vertex" || stage=="owner_vertex" ? 0 :
        stage=="fragment" || stage=="pick_fragment" || stage=="alpha_depth_fragment" || stage=="shadow_fragment" || stage=="fog_fragment" ||
        stage=="particle_fragment" || stage=="particle_fog_fragment" || stage=="opaque_surface" ||
        stage=="skin_diffusion" || stage=="trail_fragment" || stage=="owner_fragment"
            ? 4 : stage=="compute" ? 5 : 0xffffffffu;
    require(model!=0xffffffffu,"unsupported Vulkan shader stage name");
    bool main=false;
    for (std::size_t i=5;i<words.size();) {
        const auto op=words[i]&0xffffu, length=words[i]>>16;
        require(length!=0 && length<=words.size()-i,"malformed Vulkan shader instruction extent");
        if (op==15) {
            // glslang emits one OpEntryPoint named main with the selected model.
            require(!main && length>=5 && words[i+1]==model && words[i+3]==0x6e69616du && words[i+4]==0,
                "Vulkan shader entry point does not match its declared stage");
            main=true;
        }
        i+=length;
    }
    require(main,"missing Vulkan shader entry point");
}

inline void validate_host_stages(const ShaderBytecode& code) {
    const auto valid=[&](std::string_view name,unsigned variant=0) {
        return code.find_stage(ShaderBackend::Vk,name,variant)!=nullptr;
    };
    switch (code.mode) {
    case ShaderMode::Spatial: return; // Includes variant-specific policy below.
    case ShaderMode::CanvasItem: {
        const bool gl=code.find_stage(ShaderBackend::Gl,"vertex") && code.find_stage(ShaderBackend::Gl,"fragment");
        require(code.stages.size()==(gl?4u:2u) && valid("vertex") && valid("fragment"),
            "canvas_item needs a Vulkan vertex/fragment pair and optionally an OpenGL pair");
        break;
    }
    case ShaderMode::Particles: {
        require(code.stages.size()==1 && valid("compute",particle_compute_variant(code)),
                "particles need exactly one supported Vulkan compute stage");
        break;
    }
    case ShaderMode::Fog:
        // Variant 1 appends the local-to-world quaternion to the volume UBO.
        require(code.stages.size()==1 && (valid("compute") || valid("compute",1)),
                "fog needs one supported Vulkan compute stage");
        break;
    case ShaderMode::Sky:
        require(code.stages.size()==2 && valid("fragment") && valid("fragment",1),"sky needs exactly two Vulkan fragment variants");
        break;
    case ShaderMode::TextureBlit:
        require(code.stages.size()==4 && valid("fragment") && valid("fragment",1) &&
            valid("fragment",2) && valid("fragment",3),"texture_blit needs exactly four Vulkan fragment variants");
        break;
    }
}
inline ShaderProgram read(std::string_view name, std::string_view remaining, ShaderMode expected=ShaderMode::Spatial) {
    require(path_name(name), "invalid shader artifact path");
    require(!remaining.empty() && remaining.size() <= max_asset_bytes, "shader artifact exceeds size limit");
    const auto next=[&] {
        const auto n = remaining.find('\n');
        auto line = remaining.substr(0,n);
        remaining.remove_prefix(n==remaining.npos?remaining.size():n+1);
        if (!line.empty() && line.back()=='\r') line.remove_suffix(1);
        return line;
    };
    require(next()=="DOMIRO_SHADER 2","unknown compiled shader format; rebuild the shader package");
    ShaderProgram result;
    auto code=std::make_shared<ShaderBytecode>();
    code->asset_id=name;
    auto mode_line=next();
    require(token(mode_line)=="mode","compiled shader requires a mode record first");
    code->mode=shader_mode(token(mode_line));
    require(code->mode==expected,"shader artifact mode differs from its host");
    end(mode_line);
    while (!remaining.empty()) {
        auto line=next();
        const auto tag=token(line);
        if (tag=="meta") {
            const auto key=token(line), value=token(line);
            require(identifier(key) && value.size()<=64 && code->metadata.size()<32 &&
                std::all_of(value.begin(),value.end(),[](char c){ return c>=33 && c<=126; }),"invalid shader metadata field");
            require(code->metadata.emplace(key,value).second,"duplicate shader metadata field");
        } else if (tag=="stage") {
            const auto backend=token(line), stage=token(line);
            const auto variant=number<unsigned>(line);
            require((backend=="gl" || backend=="vk") && identifier(stage) && variant<=15 &&
                code->stages.size()<48,"invalid shader stage key");
            const ShaderStageKey key{backend=="gl"?ShaderBackend::Gl:ShaderBackend::Vk,std::string(stage),variant};
            require(code->stages.find(key)==code->stages.end(),"duplicate shader stage key");
            ShaderStageArtifact artifact;
            if (backend=="gl") artifact.glsl=decode_gl(token(line));
            else {
                artifact.spirv=decode_vk(token(line));
                validate_vk_entry(artifact.spirv,stage);
            }
            code->stages.emplace(key,std::move(artifact));
        } else if (tag=="uniform") {
            const auto id=token(line), scope=token(line);
            require(identifier(id),"invalid shader uniform name");
            require(std::none_of(result.uniforms.begin(),result.uniforms.end(),[&](const auto& u) { return u.name==id; }),
                "duplicate shader uniform name");
            require(scope=="M" || scope=="I" || scope=="G","unknown shader uniform scope");
            ShaderUniform uniform{std::string(id),1,
                scope=="M"?ShaderUniformScope::Material:scope=="I"?ShaderUniformScope::Instance:ShaderUniformScope::Global,{}};
            uniform_type(uniform,token(line));
            require(shader_slot_offset(result.uniforms,result.uniforms.size())+uniform.columns<=max_shader_uniforms,
                "too many shader uniform slots");
            if(scope!="G") uniform.value=uniform_value(line,uniform);
            if (line.find_first_not_of(" \t") != line.npos) {
                require(token(line)=="source_color" && uniform.scalar==ShaderScalar::Float &&
                    uniform.columns==1 && (uniform.components==3 || uniform.components==4),"invalid shader color hint");
                uniform.source_color=true;
            }
            result.uniforms.push_back(std::move(uniform));
        } else if (tag=="sampler" || tag=="screen_sampler") {
            const bool canvas=tag=="screen_sampler";
            auto& samplers=canvas?code->canvas_screen_samplers:code->spatial_samplers;
            require(expected==(canvas?ShaderMode::CanvasItem:ShaderMode::Spatial) && samplers.size()<max_spatial_samplers,
                "too many material samplers or wrong shader mode");
            const auto id=token(line), colorspace=canvas?std::string_view("screen"):token(line), filter=token(line), wrap=token(line);
            require(identifier(id) && (colorspace=="srgb" || colorspace=="data" || colorspace=="screen" ||
                colorspace=="depth" || colorspace=="normal_roughness") &&
                (wrap=="repeat" || wrap=="clamp"),"invalid shader sampler record");
            require((colorspace!="depth" && colorspace!="normal_roughness") || (filter=="nearest" && wrap=="clamp"),
                "opaque viewport depth and normal/roughness samplers require nearest filtering and clamp");
            SpatialSamplerFilter policy{};
            if (filter=="nearest") policy=SpatialSamplerFilter::Nearest;
            else if (filter=="linear") policy=SpatialSamplerFilter::Linear;
            else if (filter=="nearest_mipmap") policy=SpatialSamplerFilter::NearestMipmap;
            else if (filter=="linear_mipmap") policy=SpatialSamplerFilter::LinearMipmap;
            else throw std::invalid_argument("unsupported spatial material sampler filter");
            require(std::none_of(samplers.begin(),samplers.end(),[&](const auto& t) { return t.name==id; }),
                "duplicate shader sampler");
            samplers.push_back({std::string(id),policy,colorspace=="srgb",wrap=="repeat",
                colorspace=="screen",colorspace=="depth",colorspace=="normal_roughness"});
        } else throw std::invalid_argument("unknown shader artifact record");
        end(line);
    }
    // This sealed field tracks build inputs, not a renderer option. Consume it
    // here before handing the remaining metadata to the host-specific decoder.
    if (const auto it=code->metadata.find("source_include_sha256");it!=code->metadata.end()) {
        const auto& digest=it->second;
        require(digest.size()==64 && std::all_of(digest.begin(),digest.end(),
            [](char c){ return hex_digit(c)>=0; }),"invalid shader include snapshot SHA-256");
        code->metadata.erase(it);
    }
    require(!code->stages.empty(),"missing compiled shader stages");
    validate_host_stages(*code);
    for (const auto& sampler:code->canvas_screen_samplers)
        require(std::none_of(result.uniforms.begin(),result.uniforms.end(),[&](const auto& u) {
            return u.name==sampler.name;
        }),"duplicate canvas shader uniform name");
    if (expected==ShaderMode::Spatial) {
        for (const auto& sampler:code->spatial_samplers)
            require(std::none_of(result.uniforms.begin(),result.uniforms.end(),[&](const auto& u) {
                return u.name==sampler.name;
            }),"duplicate spatial shader uniform name");
        const auto c=code->metadata.find("cull"), a=code->metadata.find("alpha"), v=code->metadata.find("vertex");
        require(c!=code->metadata.end() && a!=code->metadata.end(),"missing spatial cull or alpha policy");
        require(c->second=="back" || c->second=="front" || c->second=="disabled","invalid spatial cull mode");
        require(a->second=="0" || a->second=="1","invalid spatial ALPHA flag");
        code->cull=c->second=="back"?ShaderCullMode::Back:c->second=="front"?ShaderCullMode::Front:ShaderCullMode::Disabled;
        code->uses_alpha=a->second=="1";
        if (v!=code->metadata.end()) {
            require(v->second=="0" || v->second=="1","invalid spatial vertex flag");
            code->uses_vertex=v->second=="1";
        }
        const auto flag = [&](std::string_view name) {
            const auto item=code->metadata.find(name);
            if (item==code->metadata.end()) return false;
            require(item->second=="1","invalid spatial feature metadata");
            return true;
        };
        if (flag("particle_trails")) {
            for (const auto& meta:code->metadata)
                require(meta.first=="particle_trails" || meta.first=="cull" || meta.first=="alpha" ||
                    meta.first=="discard" || meta.first=="uses_time","unsupported particle trail metadata");
            require(!code->reads_screen() && !code->reads_depth() && !code->reads_normal_roughness() &&
                code->stages.size()==3 && code->find_stage(ShaderBackend::Vk,"trail_vertex") &&
                code->find_stage(ShaderBackend::Vk,"trail_fragment") &&
                code->find_stage(ShaderBackend::Vk,"trail_fragment",1),"invalid Vulkan particle trail shader stages");
            code->spatial_particle_trails=true;
            code->uses_discard=flag("discard");
            result.code=std::move(code);
            return result;
        }
        code->spatial_fragment_model=flag("fragment_model");
        code->spatial_pass_inputs=flag("pass_inputs");
        code->spatial_writes_matrices=flag("writes_matrices");
        code->spatial_shadow_incompatible=flag("shadow_incompatible");
        code->spatial_writes_light_vertex=flag("writes_light_vertex");
        code->spatial_point_size=flag("point_size");
        code->spatial_point_coord=flag("point_coord");
        code->spatial_wireframe=flag("wireframe");
        code->spatial_depth_test_disabled=flag("depth_test_disabled");
        code->spatial_instance_custom=flag("instance_custom");
        require(!code->spatial_instance_custom || code->uses_vertex,"INSTANCE_CUSTOM requires an authored vertex stage");
        if (const auto channels=code->metadata.find("vertex_channels");channels!=code->metadata.end()) {
            std::string_view field=channels->second;
            const auto mask=number<unsigned>(field);
            end(field);
            require(mask>0 && mask<128 && code->uses_vertex,"invalid spatial vertex channel mask");
            code->vertex_channels=static_cast<std::uint8_t>(mask);
        }
        code->color_passthrough=flag("color_passthrough");
        require(!code->color_passthrough || (code->vertex_channels==1 && !code->spatial_point_size &&
            !code->spatial_writes_matrices && !code->metadata.count("writes_position") && !code->metadata.count("varyings")),
            "contradictory spatial COLOR passthrough");
        require(!code->spatial_point_size || code->uses_vertex,"POINT_SIZE requires a compiled vertex stage");
        code->shadow_to_opacity=flag("shadow_to_opacity");
        flag("uses_time");
        code->spatial_shadow_vertex=flag("shadow_vertex");
        require(!code->spatial_writes_matrices ||
            (code->uses_vertex && !code->uses_alpha && code->spatial_shadow_incompatible),
            "spatial vertex matrix overrides do not support ALPHA or directional shadows");
        if (const auto varyings=code->metadata.find("varyings");varyings!=code->metadata.end()) {
            require(varyings->second=="1" && code->uses_vertex,"spatial varyings require a compiled vertex stage");
            code->spatial_varyings=true;
        }
        if (const auto abi=code->metadata.find("spatial_abi");abi!=code->metadata.end()) {
            require(abi->second=="view1","unsupported spatial view ABI");
            require(!code->uses_alpha || code->shadow_to_opacity,"spatial view shaders with ALPHA require view-aware ownership");
            code->spatial_view=true;
        }
        if (const auto env=code->metadata.find("sky_environment");env!=code->metadata.end()) {
            require(env->second=="1" && code->spatial_view,"sky environment requires the spatial view ABI");
            code->sky_environment=true;
        }
        if (const auto room=code->metadata.find("room_reflection");room!=code->metadata.end())
            require(room->second=="1" && code->sky_environment,"room reflection requires the spatial environment ABI");
        if (const auto discard=code->metadata.find("discard");discard!=code->metadata.end()) {
            require(discard->second=="1" && !code->uses_alpha && !code->spatial_view,
                "spatial discard requires opaque view-independent fragment coverage");
            code->uses_discard=true;
        }
        require(!code->reads_screen() || !code->uses_discard,"spatial screen texture does not support discard coverage");
        require(!code->reads_depth() || (!code->uses_discard && !code->spatial_writes_matrices),
            "spatial depth texture does not support discard or projection overrides");
        require(!code->reads_normal_roughness() || (!code->uses_discard && !code->spatial_writes_matrices &&
            !code->metadata.count("writes_position")),"spatial normal/roughness cannot use discard or position/projection overrides");
        require(!code->shadow_to_opacity || (code->uses_alpha && code->spatial_view && !code->uses_vertex &&
            !code->uses_discard && !code->reads_depth() && !code->reads_screen() && !code->reads_normal_roughness()),
            "invalid spatial shadow_to_opacity shader");
        const auto stencil_op=code->metadata.find("stencil_op");
        const auto stencil_ref=code->metadata.find("stencil_ref");
        const auto stencil_compare=code->metadata.find("stencil_compare");
        if (stencil_op!=code->metadata.end() || stencil_ref!=code->metadata.end() || stencil_compare!=code->metadata.end()) {
            require(stencil_op!=code->metadata.end() && stencil_ref!=code->metadata.end() &&
                (stencil_op->second=="write" || stencil_op->second=="write_depth_fail" || stencil_op->second=="read") && code->uses_alpha &&
                !code->uses_discard && !code->shadow_to_opacity && !code->reads_screen() && !code->reads_depth() &&
                !code->reads_normal_roughness(),
                "invalid spatial stencil operation or coverage");
            std::string_view ref=stencil_ref->second;
            const auto reference=number<unsigned>(ref);
            require(reference>=1 && reference<=255 && stencil_ref->second==std::to_string(reference),
                "invalid spatial stencil reference");
            code->stencil.reference=static_cast<std::uint8_t>(reference);
            const bool reader=stencil_op->second=="read";
            code->stencil.op=reader?SpatialStencilOp::Read:
                stencil_op->second=="write_depth_fail"?SpatialStencilOp::WriteDepthFail:SpatialStencilOp::Write;
            if (reader) {
                require(stencil_compare!=code->metadata.end() &&
                    (stencil_compare->second=="equal" || stencil_compare->second=="not_equal"),
                    "invalid spatial stencil reader comparison");
                code->stencil.compare=stencil_compare->second=="equal"?SpatialStencilCompare::Equal:SpatialStencilCompare::NotEqual;
            } else require(stencil_compare==code->metadata.end(),"spatial stencil writer may not have a comparison");
        }
        require(!code->spatial_wireframe || (!code->uses_alpha && !code->spatial_point_size &&
            !code->spatial_point_coord && !code->spatial_shadow_vertex && code->stencil.op==SpatialStencilOp::None &&
            !code->reads_screen() && !code->reads_depth() && !code->reads_normal_roughness()),
            "invalid spatial wireframe coverage or shadow vertex mode");
        require(!code->spatial_depth_test_disabled || (!code->spatial_wireframe &&
            !code->spatial_point_size && !code->spatial_point_coord && !code->spatial_shadow_vertex &&
            !code->spatial_writes_matrices && !code->metadata.count("writes_position") &&
            !code->shadow_to_opacity && (code->stencil.op==SpatialStencilOp::None ||
                (code->stencil.op==SpatialStencilOp::Read && code->stencil.compare==SpatialStencilCompare::Equal)) &&
            !code->reads_screen() && !code->reads_depth() && !code->reads_normal_roughness()),
            "depth_test_disabled has incompatible spatial features");
        code->spatial_fragment_depth=flag("fragment_depth");
        code->spatial_streaming_feedback=flag("streaming_lod");
        require(!code->spatial_streaming_feedback || (!code->uses_alpha && !code->uses_discard &&
            !code->spatial_fragment_depth && !code->spatial_wireframe && !code->spatial_depth_test_disabled &&
            !code->spatial_depth_test_inverted && !code->spatial_writes_matrices && !code->metadata.count("writes_position") &&
            !code->spatial_point_coord && !code->spatial_point_size && !code->shadow_to_opacity &&
            code->stencil.op==SpatialStencilOp::None && !code->reads_screen() && !code->reads_depth() &&
            !code->reads_normal_roughness()),"invalid STREAMING_LOD shader coverage");
        code->spatial_fog_override=flag("fog_override");
        require(!code->spatial_fragment_depth || (!code->uses_alpha && !code->spatial_view &&
            !code->spatial_depth_test_disabled && !code->spatial_wireframe && !code->spatial_shadow_vertex &&
            !code->spatial_point_size && !code->spatial_point_coord && !code->shadow_to_opacity &&
            !code->spatial_writes_matrices && !code->metadata.count("writes_position") &&
            code->stencil.op==SpatialStencilOp::None && !code->reads_screen() && !code->reads_depth() &&
            !code->reads_normal_roughness()), "invalid spatial fragment DEPTH coverage or pass configuration");
        code->spatial_vertex_lighting=flag("vertex_lighting");
        require(!code->spatial_vertex_lighting || (code->uses_vertex && code->spatial_view &&
            !code->uses_alpha && !code->uses_discard && !code->shadow_to_opacity &&
            !code->spatial_point_size && !code->spatial_point_coord && !code->spatial_depth_test_disabled),
            "vertex_lighting needs an opaque spatial vertex and view pipeline");
        code->spatial_depth_prepass_alpha=flag("alpha_depth_prepass");
        code->spatial_depth_test_inverted=flag("depth_test_inverted");
        require(!(code->spatial_depth_prepass_alpha || code->spatial_depth_test_inverted) ||
            (code->uses_alpha && !code->spatial_view && !code->uses_discard && !code->spatial_depth_test_disabled &&
            !(code->spatial_depth_prepass_alpha && code->spatial_depth_test_inverted) &&
            !code->spatial_wireframe && !code->spatial_point_size && !code->spatial_point_coord &&
            !code->spatial_shadow_vertex && !code->spatial_writes_matrices && !code->metadata.count("writes_position") &&
            !code->shadow_to_opacity && code->stencil.op==SpatialStencilOp::None &&
            !code->reads_screen() && !code->reads_depth() && !code->reads_normal_roughness()),
            "incompatible alpha depth prepass or inverted depth shader");
        const auto blend=code->metadata.find("spatial_blend");
        const auto coverage=code->metadata.find("spatial_coverage");
        const auto sampling=code->metadata.find("spatial_sample_coverage");
        if (blend!=code->metadata.end() || coverage!=code->metadata.end() || sampling!=code->metadata.end()) {
            require(blend!=code->metadata.end() && coverage!=code->metadata.end() && sampling!=code->metadata.end(),
                "incomplete spatial color policy");
            const auto mode=std::find(spatial_blend_names.begin(),spatial_blend_names.end(),blend->second);
            require(mode!=spatial_blend_names.end(),"unknown spatial blend mode");
            std::string_view flags=coverage->second, sample_mode=sampling->second;
            auto& policy=code->spatial_color;
            policy.blend=static_cast<SpatialBlend>(mode-spatial_blend_names.begin());
            policy.flags=number<unsigned>(flags);
            const unsigned samples=number<unsigned>(sample_mode);
            require(flags.empty() && sample_mode.empty() && policy.flags<=7 && samples<=2,"invalid spatial coverage profile");
            policy.samples=static_cast<SpatialAlphaToCoverage>(samples);
            require(policy.nondefault() && (!(policy.flags || samples) || (policy.blend==SpatialBlend::Mix && code->uses_alpha)) &&
                (!(policy.flags & SpatialColorPolicy::Edge) || (samples && policy.cutout())) &&
                !code->spatial_depth_prepass_alpha && !code->spatial_depth_test_inverted &&
                !code->spatial_depth_test_disabled && !code->spatial_fragment_depth &&
                !code->spatial_point_size && !code->spatial_point_coord && !code->spatial_wireframe &&
                !code->spatial_shadow_vertex && !code->spatial_writes_matrices && !code->metadata.count("writes_position") &&
                !code->shadow_to_opacity && code->stencil.op==SpatialStencilOp::None &&
                !code->reads_screen() && !code->reads_depth() && !code->reads_normal_roughness(),
                "incompatible spatial blend or coverage profile");
            require(!(policy.flags & SpatialColorPolicy::Hash) || code->uses_vertex,
                "ALPHA_HASH_SCALE requires a model-space vertex stream");
            if (policy.cutout() && !policy.sample_coverage()) code->uses_discard=true;
        }
        const bool opaque_surface=flag("opaque_surface");
        require(!opaque_surface || (!code->spatial_color.alpha_queue(code->uses_alpha) && !code->spatial_depth_test_disabled &&
            !code->reads_screen() && !code->reads_depth() &&
            !code->reads_normal_roughness()),"normal/roughness producer must be opaque and cannot sample a viewport texture");
        const bool skin=code->spatial_skin_diffusion=flag("skin_diffusion");
        require(!skin || (opaque_surface && code->spatial_view && !code->spatial_fog_override &&
            !code->spatial_wireframe && !code->spatial_point_size && !code->spatial_point_coord &&
            !code->spatial_writes_matrices && !code->metadata.count("writes_position") &&
            !code->shadow_to_opacity && !code->spatial_color.nondefault() && code->stencil.op==SpatialStencilOp::None),
            "invalid spatial skin diffusion material");
        const bool deformed_alpha=code->uses_vertex && code->uses_alpha;
        const bool sample_owners=flag("sample_owners");
        require(!code->spatial_color.sample_coverage() || sample_owners,"missing spatial multisample ownership stages");
        for (const auto& [key,stage] : code->stages) {
            const bool supported = key.backend==ShaderBackend::Gl
                ? !code->shadow_to_opacity && key.variant==0 && (key.name=="fragment" || (code->uses_vertex && key.name=="vertex"))
                : (key.name=="fragment" && (key.variant & 7u)<(code->sky_environment?8u:4u)) ||
                    (sample_owners && (key.variant&2u)==0 && key.name=="owner_fragment" &&
                        code->find_stage(ShaderBackend::Vk,"fragment",key.variant)) ||
                    (sample_owners && code->uses_vertex && key.name=="owner_vertex" && key.variant<2 &&
                        code->find_stage(ShaderBackend::Vk,"vertex",key.variant)) ||
                    (opaque_surface && key.name=="opaque_surface" && (key.variant&2u)==0 &&
                        code->find_stage(ShaderBackend::Vk,"fragment",key.variant)) ||
                    (skin && key.name=="skin_diffusion" && (key.variant&2u)==0 &&
                        code->find_stage(ShaderBackend::Vk,"fragment",key.variant)) ||
                    (!code->spatial_fog_override && (code->uses_alpha || code->spatial_depth_test_disabled) &&
                        key.name=="fog_fragment" && (key.variant & 7u)<2) ||
                    ((code->uses_discard || code->uses_vertex) && key.name=="shadow_vertex" && key.variant==1) ||
                    (code->spatial_fragment_model && !code->uses_vertex && !code->spatial_depth_test_disabled && !code->spatial_fragment_depth &&
                        ((key.name=="particle_fragment" && (key.variant==0 || (key.variant==4 && code->sky_environment))) ||
                         (!code->spatial_fog_override && key.name=="particle_fog_fragment" && key.variant==0 && code->uses_alpha))) ||
                    (code->uses_vertex && key.name=="vertex" && key.variant<=4) ||
                    (key.variant==0 && ((key.name=="pick_fragment" && code->needs_coverage_fragment()) ||
                    (key.name=="alpha_depth_fragment" && code->spatial_depth_prepass_alpha) ||
                    (code->uses_vertex && key.name=="pick_vertex") ||
                    (code->uses_discard && (key.name=="shadow_vertex" || key.name=="shadow_fragment"))));
            require(supported,"unexpected spatial stage or variant");
            if (opaque_surface && key.backend==ShaderBackend::Vk && key.name=="fragment" && (key.variant&2u)==0)
                require(code->find_stage(ShaderBackend::Vk,"opaque_surface",key.variant),"missing Vulkan opaque surface variant");
            if (sample_owners && key.backend==ShaderBackend::Vk && (key.variant&2u)==0 &&
                (key.name=="fragment" || (key.name=="vertex" && key.variant<2)))
                require(code->find_stage(ShaderBackend::Vk,key.name=="fragment"?"owner_fragment":"owner_vertex",key.variant),
                    "missing Vulkan multisample ownership variant");
            if (skin && key.backend==ShaderBackend::Vk && key.name=="fragment" && (key.variant&2u)==0)
                require(code->find_stage(ShaderBackend::Vk,"skin_diffusion",key.variant),"missing Vulkan skin diffusion variant");
        }
        const auto* capture=code->find_stage(ShaderBackend::Vk,"vertex",4);
        require(!code->spatial_shadow_vertex ||
            (capture && code->uses_vertex && !code->color_passthrough && !code->uses_alpha && !code->spatial_point_size &&
                !code->spatial_point_coord && !code->spatial_shadow_incompatible && !code->metadata.count("writes_position")),
            "authored shadow geometry requires compatible opaque vertex and capture stages");
        if (const auto position=code->metadata.find("writes_position");position!=code->metadata.end()) {
            require(!deformed_alpha,"spatial vertex POSITION overrides cannot be combined with ALPHA");
            require(!code->uses_discard,"spatial discard cannot be combined with a vertex POSITION override");
            require(position->second=="1" && code->uses_vertex && !capture,"contradictory spatial POSITION shadow state");
        }
        require(!code->reads_depth() || code->metadata.find("writes_position")==code->metadata.end(),
            "spatial depth texture does not support POSITION overrides");
        require(!(deformed_alpha || (code->uses_vertex && (code->uses_discard || code->spatial_depth_test_disabled))) || capture,
            "deformed spatial coverage requires Vulkan capture vertex variant 4");
        require(!code->uses_vertex ||
            (code->find_stage(ShaderBackend::Gl,"vertex") && code->find_stage(ShaderBackend::Vk,"vertex") &&
             code->find_stage(ShaderBackend::Vk,"pick_vertex")),"missing spatial vertex or pick vertex stage");
        require(code->shadow_to_opacity || code->find_stage(ShaderBackend::Gl,"fragment"),"missing spatial OpenGL fragment stage");
        for (unsigned variant=0;variant<(code->sky_environment?8u:4u);++variant)
            require(code->find_stage(ShaderBackend::Vk,"fragment",variant),"missing spatial Vulkan fragment variant");
        if (code->shadow_to_opacity) {
            for (unsigned variant=0;variant<(code->sky_environment?8u:4u);++variant)
                require(code->find_stage(ShaderBackend::Vk,"fragment",variant+8),"missing spatial shadow_to_opacity local variant");
        }
        require(bool(code->find_stage(ShaderBackend::Vk,"pick_fragment"))==code->needs_coverage_fragment(),
            "contradictory spatial ownership stage");
        require(bool(code->find_stage(ShaderBackend::Vk,"alpha_depth_fragment"))==code->spatial_depth_prepass_alpha,
            "contradictory spatial alpha depth prepass stage");
        require(!code->uses_discard || (code->find_stage(ShaderBackend::Vk,"shadow_vertex") &&
            code->find_stage(ShaderBackend::Vk,"shadow_fragment")),"spatial discard requires both Vulkan shadow coverage stages");
    }
    result.code=std::move(code);
    return result;
}
} // namespace domiro::shader_asset
