// SPDX-License-Identifier: MIT
#pragma once

#include "scene_shader.hpp"
#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <vector>

namespace domiro {

inline constexpr std::size_t max_texture_blits = 32;

enum class TextureBlitBlend { disabled, mix, add, sub, mul, premul_alpha };
struct TextureBlitSampler { bool nearest = true, mipmaps = false, repeat = false; };
struct BlitInput { std::uint8_t source; TextureBlitSampler sampler; };

enum class DrawableFormat { rgba8, rgba8_srgb, rgbah, rgbaf };
struct DrawableSpec {
    DrawableFormat format = DrawableFormat::rgba8;
    std::optional<std::array<float,4>> initial_color;
};

inline constexpr std::array<std::string_view,4> drawable_format_names{"rgba8","rgba8_srgb","rgbah","rgbaf"};

inline bool valid_drawable_seed(float value, DrawableFormat format) {
    if (!std::isfinite(value)) return false;
    if (format==DrawableFormat::rgbaf) return true;
    if (format==DrawableFormat::rgbah) return std::abs(value)<=65504;
    return value>=0 && value<=1;
}

struct TextureBlitPass {
    std::string id;
    ShaderProgram shader;
    std::array<int, 4> rect{}; // Upper-left x, y and nonempty width, height at level zero.
    std::array<float, 4> modulate{1,1,1,1};
    std::array<int, 4> sources{-1,-1,-1,-1}; // Missing slots follow Godot RD's white fallback.
    std::vector<int> targets;
    unsigned target_mip = 0;
    TextureBlitBlend blend = TextureBlitBlend::disabled;
    std::array<BlitInput,16> inputs{{{0,{}},{1,{}},{2,{}},{3,{}}}};
    unsigned input_count=4;
    bool uses_time = false;
};

inline unsigned blit_max_mip(unsigned width, unsigned height) {
    unsigned level=0;
    for (auto n=std::max(width,height);n>1;n/=2) ++level;
    return level;
}

inline void decode_blit_metadata(TextureBlitPass& pass) {
    if (!pass.shader.code || pass.shader.code->mode!=ShaderMode::TextureBlit)
        throw std::invalid_argument("texture_blit requires a texture_blit program");
    const auto& code=*pass.shader.code;
    const auto blend=code.metadata.find("blend"), time=code.metadata.find("uses_time");
    constexpr std::array<std::string_view,6> blends{"disabled","mix","add","sub","mul","premul_alpha"};
    if (blend==code.metadata.end() || (time!=code.metadata.end() && time->second!="1"))
        throw std::invalid_argument("invalid texture_blit blend or uses_time metadata");
    const auto selected=std::find(blends.begin(),blends.end(),blend->second);
    if (selected==blends.end()) throw std::invalid_argument("invalid texture_blit blend");
    pass.blend=static_cast<TextureBlitBlend>(selected-blends.begin());
    pass.uses_time=time!=code.metadata.end();
    unsigned independent=0; bool legacy=false;
    for (const auto& [key,value] : code.metadata) {
        if (key=="blend" || key=="uses_time") continue;
        if (key=="srgb_output") {
            if (value!="1") throw std::invalid_argument("invalid texture_blit sRGB output metadata");
            continue;
        }
        unsigned index, source;
        std::string_view state=value;
        if (key.size()==8 && key.compare(0,7,"sampler")==0 && key[7]>='0' && key[7]<='3') {
            legacy=true;
            index=source=unsigned(key[7]-'0');
        } else if (key.size()==7 && key.compare(0,5,"input")==0 && key[5]>='0' && key[5]<='1' &&
                key[6]>='0' && key[6]<='9' && state.size()>2 && state[1]==':' && state[0]>='0' && state[0]<='3') {
            index=unsigned((key[5]-'0')*10+key[6]-'0');
            if (index>=16) throw std::invalid_argument("invalid texture_blit input binding");
            independent |= 1u << index;
            source=unsigned(state[0]-'0');
            state.remove_prefix(2);
        } else throw std::invalid_argument("unknown texture_blit shader metadata");
        constexpr std::array<std::string_view,8> names{"linear_clamp","nearest_clamp","linear_mipmap_clamp","nearest_mipmap_clamp",
            "linear_repeat","nearest_repeat","linear_mipmap_repeat","nearest_mipmap_repeat"};
        const auto sampler=std::find(names.begin(),names.end(),state);
        if (sampler==names.end()) throw std::invalid_argument("invalid texture_blit source sampler");
        const auto flags=static_cast<unsigned>(sampler-names.begin());
        pass.inputs[index]={static_cast<std::uint8_t>(source),{bool(flags&1),bool(flags&2),bool(flags&4)}};
    }
    if (independent) {
        if (legacy || (independent & (independent+1u))) throw std::invalid_argument("mixed or incomplete texture_blit input bindings");
        unsigned count=0; while (independent) {++count; independent>>=1;}
        pass.input_count=count;
    }
    if (code.stages.size()!=4) throw std::invalid_argument("texture_blit requires four Vulkan target-count variants");
    for (unsigned i=0;i<4;++i) {
        const auto* artifact=code.find_stage(ShaderBackend::Vk,"fragment",i);
        if (!artifact || artifact->spirv.empty()) throw std::invalid_argument("missing texture_blit Vulkan fragment variant");
    }
}

inline void validate_blit_pass(const TextureBlitPass& pass) {
    if (pass.targets.empty() || pass.targets.size()>4)
        throw std::invalid_argument("texture_blit requires 1 to 4 target textures");
    bool gap = false;
    for (const auto source : pass.sources) {
        if (source==-1) gap=true;
        else if (source<0 || gap) throw std::invalid_argument("texture_blit source slots must be contiguous");
    }
    for (auto p=pass.targets.begin();p!=pass.targets.end();++p) {
        if (*p<0 || std::find(pass.targets.begin(),p,*p)!=p ||
            std::find(pass.sources.begin(),pass.sources.end(),*p)!=pass.sources.end())
            throw std::invalid_argument("texture_blit duplicate targets or source/target feedback");
    }
    const auto& r=pass.rect;
    if (r[0]<0 || r[1]<0 || r[2]<=0 || r[3]<=0)
        throw std::invalid_argument("texture_blit requires a nonempty upper-left target rectangle");
    for (const auto v : pass.modulate) if (!std::isfinite(v)) throw std::invalid_argument("invalid texture_blit modulation");
}

} // namespace domiro
