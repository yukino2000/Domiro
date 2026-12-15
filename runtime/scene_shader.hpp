// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <cstring>
#include "shader_uniform_type.hpp"
#include "scene_spatial_coverage.hpp"
#include <vector>

namespace domiro {

// Four raw 32-bit words matching one std140 slot, even in legacy float SPIR-V.
struct ShaderSlot {
    std::array<std::uint32_t,4> words{};
    ShaderSlot() = default;
    ShaderSlot(float x,float y=0,float z=0,float w=0) {
        const std::array<float,4> values{x,y,z,w};
        std::memcpy(words.data(),values.data(),sizeof(words));
    }
    float real(std::size_t i) const noexcept {
        float out;
        std::memcpy(&out,&words[i],sizeof(out));
        return out;
    }
    void set_real(std::size_t i,float value) noexcept { std::memcpy(&words[i],&value,sizeof(value)); }
    std::int32_t integer(std::size_t i=0) const noexcept {
        std::int32_t out;
        std::memcpy(&out,&words[i],sizeof(out));
        return out;
    }
    void set_integer(std::int32_t value,std::size_t i=0) noexcept { words[i]=static_cast<std::uint32_t>(value); }
    std::uint32_t unsigned_integer(std::size_t i) const noexcept { return words[i]; }
    void set_unsigned_integer(std::uint32_t value,std::size_t i) noexcept { words[i]=value; }
    friend bool operator==(const ShaderSlot& a,const ShaderSlot& b) {return a.words==b.words;}
    friend bool operator!=(const ShaderSlot& a,const ShaderSlot& b) {return !(a==b);}
};
static_assert(sizeof(ShaderSlot)==16 && sizeof(float)==4);

enum class ShaderUniformScope { Material, Instance, Global };
enum class ShaderCullMode { Back, Front, Disabled };
enum class ShaderMode { Spatial, CanvasItem, Particles, Sky, Fog, TextureBlit };
enum class ShaderBackend { Gl, Vk };
struct ShaderStageArtifact {
    std::string glsl;
    std::vector<std::uint32_t> spirv;
};
struct ShaderStageKey {
    ShaderBackend backend;
    std::string name;
    unsigned variant;
};
struct ShaderStageOrder {
    using is_transparent = void;
    using View = std::tuple<ShaderBackend, std::string_view, unsigned>;
    static View view(const ShaderStageKey& key) { return {key.backend,key.name,key.variant}; }
    bool operator()(const ShaderStageKey& a,const ShaderStageKey& b) const { return view(a)<view(b); }
    bool operator()(const ShaderStageKey& a,const View& b) const { return view(a)<b; }
    bool operator()(const View& a,const ShaderStageKey& b) const { return a<view(b); }
};
inline constexpr std::size_t max_shader_uniforms = 16;
inline constexpr std::size_t max_scene_shaders = 16;
inline constexpr std::size_t max_spatial_samplers = 4;

enum class SpatialSamplerFilter { Nearest, Linear, NearestMipmap, LinearMipmap };
struct SpatialSampler {
    std::string name;
    SpatialSamplerFilter filter;
    bool srgb, repeat;
    bool screen = false;
    bool depth = false;
    bool normal_roughness = false;
};

// Only the trust boundary constructs this snapshot after validating each
// artifact against the authorized package. Scene parsing does not reopen it.
using AuthorizedShaderAssets = std::map<std::string, std::string, std::less<>>;

struct ShaderParameterValue {
    std::array<ShaderSlot,4> slots{};
    ShaderParameterValue() = default;
    ShaderParameterValue(float x,float y=0,float z=0,float w=0) : slots{ShaderSlot{x,y,z,w}} {}
    float real(std::size_t row,std::size_t col=0) const noexcept { return slots[col].real(row); }
    void set_real(std::size_t row,float value,std::size_t col=0) noexcept { slots[col].set_real(row,value); }
    friend bool operator==(const ShaderParameterValue& a,const ShaderParameterValue& b){return a.slots==b.slots;}
};

struct ShaderUniform {
    std::string name;
    std::uint8_t components = 1;
    ShaderUniformScope scope = ShaderUniformScope::Material;
    ShaderParameterValue value{};
    ShaderScalar scalar = ShaderScalar::Float;
    std::uint8_t columns = 1;
    bool source_color = false;
};

enum class SpatialStencilOp : std::uint8_t { None, Read, Write, WriteDepthFail };
enum class SpatialStencilCompare : std::uint8_t { Equal, NotEqual };
struct SpatialStencil {
    SpatialStencilOp op = SpatialStencilOp::None;
    SpatialStencilCompare compare = SpatialStencilCompare::Equal;
    std::uint8_t reference = 0;
    std::uint8_t mask = 0xff;
};

struct ShaderBytecode {
    std::string asset_id;
    ShaderMode mode = ShaderMode::Spatial;
    std::map<std::string,std::string,std::less<>> metadata;
    std::map<ShaderStageKey,ShaderStageArtifact,ShaderStageOrder> stages;
    std::vector<SpatialSampler> spatial_samplers;
    std::vector<SpatialSampler> canvas_screen_samplers;
    ShaderCullMode cull = ShaderCullMode::Back;
    bool uses_alpha = false;
    bool uses_vertex = false;
    std::uint8_t vertex_channels = 0; // color, custom0..3
    bool color_passthrough = false; // Generated interpolation stage, no authored vertex effects.
    bool spatial_view = false;
    bool spatial_vertex_lighting = false;
    bool uses_discard = false;
    bool sky_environment = false;
    bool spatial_varyings = false;
    bool spatial_fragment_model = false;
    bool spatial_pass_inputs = false;
    bool spatial_writes_matrices = false;
    bool spatial_shadow_incompatible = false;
    bool spatial_shadow_vertex = false; // Authored vertex() reads IN_SHADOW_PASS.
    bool spatial_writes_light_vertex = false;
    bool spatial_point_size = false, spatial_point_coord = false;
    bool spatial_wireframe = false;
    bool spatial_particle_trails = false;
    bool spatial_depth_test_disabled = false; // Visual alpha queue only; pick keeps ordinary depth.
    bool spatial_fragment_depth = false; // Authored fragment writes device depth.
    bool spatial_streaming_feedback = false;
    bool spatial_fog_override = false; // No scene fog; authored FOG replacement is evaluated by the color shader.
    bool spatial_skin_diffusion = false;
    bool spatial_depth_prepass_alpha = false;
    bool spatial_depth_test_inverted = false;
    bool spatial_instance_custom = false;
    bool shadow_to_opacity = false; // Vulkan blend-only; no picking or depth ownership.
    SpatialStencil stencil{};
    SpatialColorPolicy spatial_color{};
    bool occlusion_visual_only() const {
        return spatial_depth_test_inverted || (stencil.op==SpatialStencilOp::Read && spatial_depth_test_disabled);
    }

    bool reads_screen() const {
        if (!canvas_screen_samplers.empty()) return true;
        for (const auto& sampler : spatial_samplers) if (sampler.screen) return true;
        return false;
    }
    bool reads_depth() const {
        for (const auto& sampler : spatial_samplers) if (sampler.depth) return true;
        return false;
    }
    bool reads_normal_roughness() const {
        for (const auto& sampler : spatial_samplers) if (sampler.normal_roughness) return true;
        return false;
    }

    bool needs_coverage_fragment() const { return (uses_alpha && !shadow_to_opacity) || uses_discard || spatial_fragment_depth; }

    const ShaderStageArtifact* find_stage(ShaderBackend backend,std::string_view name,unsigned variant=0) const {
        const auto item=stages.find(ShaderStageOrder::View{backend,name,variant});
        return item==stages.end()?nullptr:&item->second;
    }
};

using ShaderValues = std::array<ShaderSlot, max_shader_uniforms>;
static_assert(sizeof(ShaderValues)==256);

inline bool valid_shader_value(const ShaderUniform& uniform, const ShaderParameterValue& value) {
    if (uniform.components<1 || uniform.components>4 || uniform.columns<1 || uniform.columns>4 ||
        (uniform.columns!=1 && (uniform.columns!=uniform.components || uniform.scalar!=ShaderScalar::Float ||
            uniform.scope==ShaderUniformScope::Instance))) return false;
    if (uniform.scalar==ShaderScalar::Int || uniform.scalar==ShaderScalar::UInt) return true;
    if (uniform.scalar==ShaderScalar::Bool) {
        const auto& words=value.slots[0].words;
        return std::all_of(words.begin(),words.begin()+uniform.components,[](auto word){return word<=1;});
    }
    for (unsigned col=0;col<uniform.columns;++col)
        for (unsigned row=0;row<uniform.components;++row) if (!std::isfinite(value.real(row,col))) return false;
    return true;
}

inline bool same_shader_type(const ShaderUniform& lhs,const ShaderUniform& rhs) noexcept {
    return lhs.components==rhs.components && lhs.scalar==rhs.scalar && lhs.columns==rhs.columns;
}

inline std::size_t shader_slot_offset(const std::vector<ShaderUniform>& declarations,std::size_t end) {
    std::size_t count=0;
    for(std::size_t i=0;i<end;++i) count+=declarations[i].columns;
    return count;
}

// Reflected uniforms are material values. Cloning a material copies these
// values so instance overrides cannot alter the shared material defaults.
struct ShaderProgram {
    std::vector<ShaderUniform> uniforms;
    std::shared_ptr<const ShaderBytecode> code;
    std::array<int,max_spatial_samplers> spatial_textures{-1,-1,-1,-1};
};

inline ShaderValues pack_shader_values(const ShaderProgram& shader, const std::vector<ShaderUniform>* globals = nullptr) {
    if (!shader.code || shader_slot_offset(shader.uniforms,shader.uniforms.size()) > max_shader_uniforms) {
        throw std::invalid_argument("invalid authored shader program");
    }
    ShaderValues out{};
    std::size_t slot=0;
    for (const auto& uniform : shader.uniforms) {
        const auto* value=&uniform;
        if (uniform.scope==ShaderUniformScope::Global) {
            if (!globals) throw std::invalid_argument("global shader uniform has no Run table: "+uniform.name);
            const auto binding=std::lower_bound(globals->begin(),globals->end(),uniform.name,
                [](const ShaderUniform& a,const std::string& name) { return a.name<name; });
            if (binding==globals->end() || binding->name!=uniform.name || binding->scope!=ShaderUniformScope::Global ||
                !same_shader_type(*binding,uniform))
                throw std::invalid_argument("missing or incompatible global shader uniform: "+uniform.name);
            value=&*binding;
        }
        if (!valid_shader_value(uniform,value->value)) throw std::invalid_argument("invalid shader uniform value");
        std::copy_n(value->value.slots.begin(),uniform.columns,out.begin()+slot);
        // Typed API values stay in authored color space. Convert only the packed GPU
        // copy; the same global may also be read by a raw vec4 or a non-HDR canvas.
        if (uniform.source_color && shader.code->mode!=ShaderMode::CanvasItem) {
            for (unsigned i=0;i<3;++i) {
                const auto s=out[slot].real(i);
                const auto linear=s<0.04045f ? s/12.92f : std::pow((s+0.055f)/1.055f,2.4f);
                if (!std::isfinite(linear)) throw std::invalid_argument("shader source_color exceeds linear range");
                out[slot].set_real(i,linear);
            }
        }
        slot+=uniform.columns;
    }
    return out;
}

} // namespace domiro
