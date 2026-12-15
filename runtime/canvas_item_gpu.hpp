// SPDX-License-Identifier: MIT
#pragma once

#include "canvas_item.hpp"
#include <thread>

namespace domiro::canvas_gpu {

inline constexpr unsigned max_items = 64;
inline constexpr std::uint16_t quad_indices[]{0,1,2,0,2,3};
inline constexpr unsigned retained_textures = 3*max_items + max_canvas_lights;
inline constexpr unsigned max_screen_samplers = 4;
struct LightUniforms {
    std::array<float,4> color_energy, location_height_mode, cookie_size;
};
struct alignas(16) Uniforms {
    ShaderValues values;
    std::array<float,4> matrix, translation_size, color, screen_origin, texture_time, target_pixel;
    std::array<LightUniforms,max_canvas_lights> lights{};
    std::array<float,4> projection{0,0,1,0};
    std::array<std::array<float,4>,max_canvas_lights> shadow_colors{};
    std::array<std::array<float,4>,max_canvas_contours> contour_ranges{};
    std::array<std::array<float,4>,max_canvas_edges> contour_edges{};
    std::array<float,4> material_inputs{};
    std::array<float,4> specular_shininess{1,1,1,1};
};
static_assert(offsetof(Uniforms,lights)==352 && offsetof(Uniforms,projection)==352+48*max_canvas_lights);
static_assert(sizeof(Uniforms)==352+48*max_canvas_lights+16*(3+max_canvas_lights+max_canvas_contours+max_canvas_edges));

inline bool valid_extent(int w,int h) {
    return w>0 && h>0 && w<=max_extent && h<=max_extent && std::uint64_t(w)*h<=max_pixels;
}
inline void validate(const CanvasDrawList& list,std::thread::id owner) {
    if (owner!=std::this_thread::get_id()) throw std::logic_error("canvas renderer must stay on its owning thread");
    const auto r=list.region;
    if (!valid_extent(list.width,list.height)||!valid_extent(r.width,r.height)||r.x<0||r.y<0||
        std::int64_t(r.x)+r.width>list.width||std::int64_t(r.y)+r.height>list.height||
        list.items.size()>max_items||!std::isfinite(list.time))
        throw std::invalid_argument("invalid canvas render region, time or packet count");
    std::array<std::string_view,max_items> slots;
    auto next=slots.begin();
    for (const auto& item:list.items) {
        if (!item.frame) continue;
        if (item.frame_slot.empty()||std::find(slots.begin(),next,item.frame_slot)!=next)
            throw std::invalid_argument("missing or duplicate dynamic canvas texture slot");
        *next++=item.frame_slot;
    }
}
inline void validate_texture(const Frame& f) {
    if (!valid_extent(f.width,f.height)||f.pixels.size()!=std::size_t(f.width)*f.height)
        throw std::invalid_argument("invalid canvas texture pixels");
}
inline void validate_texture(const CanvasRgbaFrame& f) {
    if (!f.width||!f.height||f.width>max_extent||f.height>max_extent||
        std::uint64_t(f.width)*f.height>max_pixels||f.rgba8.size()!=std::size_t(f.width)*f.height*4)
        throw std::invalid_argument("invalid dynamic canvas texture pixels");
}
inline bool uses_frame_slot(const CanvasDrawList& list,const std::string& slot) {
    return std::any_of(list.items.begin(),list.items.end(),[&](const CanvasItemDraw& item) {
        return item.frame&&item.frame_slot==slot;
    });
}
inline CanvasRect crop(const CanvasDrawList& list,const CanvasItemDraw& item) {
    const auto a=list.region;
    if (!item.clip) return a;
    const auto b=*item.clip;
    const auto x=(std::max)(a.x,b.x),y=(std::max)(a.y,b.y);
    const auto r=std::min<std::int64_t>(std::int64_t(a.x)+a.width,std::int64_t(b.x)+b.width);
    const auto d=std::min<std::int64_t>(std::int64_t(a.y)+a.height,std::int64_t(b.y)+b.height);
    return {x,y,static_cast<int>(std::max<std::int64_t>(0,r-x)),static_cast<int>(std::max<std::int64_t>(0,d-y))};
}

struct ScreenPacket {
    bool reads = false;
    bool mips = false;
    bool raw = false;
    bool visible = false;
};
inline ScreenPacket screen_packet(const CanvasDrawList& list,bool gpu_backdrop=false) {
    ScreenPacket packet;
    for (const auto& item:list.items) {
        const auto c=crop(list,item);
        if (!c.width || !c.height) continue;
        if (!item.program) throw std::invalid_argument("missing canvas draw program");
        packet.visible=true;
        packet.raw |= item.program->blend!=CanvasBlend::Mix;
        if (!item.program->reads_screen()) continue;
        const auto& samplers=item.program->code->canvas_screen_samplers;
        if (samplers.size()>max_screen_samplers) throw std::invalid_argument("too many canvas screen samplers");
        packet.reads=true;
        for (const auto& sampler:samplers)
            packet.mips |= sampler.filter==SpatialSamplerFilter::NearestMipmap ||
                           sampler.filter==SpatialSamplerFilter::LinearMipmap;
    }
    if ((packet.reads||list.attachment_rgba) && !list.backdrop && !gpu_backdrop)
        throw std::invalid_argument("canvas screen readers and destination blending require the primary frame as backdrop");
    if (list.backdrop) {
        const auto& b=*list.backdrop;
        if (b.width!=list.width || b.height!=list.height || list.region.x || list.region.y ||
            list.region.width!=list.width || list.region.height!=list.height)
            throw std::invalid_argument("canvas screen backdrop must match the whole viewport");
        validate_texture(b);
    }
    return packet;
}

struct LightPacket {
    std::array<const CanvasLight*,max_canvas_lights> lights{};
    unsigned count = 0;
};
inline LightPacket select_lights(const CanvasItemDraw& item) {
    LightPacket packet;
    if (item.program && item.program->receives_lights && item.lights && item.light_mask) {
        if (item.lights->size()>max_canvas_lights) throw std::invalid_argument("too many canvas draw lights");
        for (const auto& light:*item.lights) if (light.mask&item.light_mask) packet.lights[packet.count++]=&light;
    }
    return packet;
}
inline Uniforms uniforms(const CanvasDrawList& list,const CanvasItemDraw& item,const LightPacket& packet) {
    if (!(item.size[0]>0&&item.size[1]>0) || !std::isfinite(item.size[0]) || !std::isfinite(item.size[1]))
        throw std::invalid_argument("invalid canvas quad dimensions");
    const auto r=list.region;
    const auto& a=item.transform;
    Uniforms out{item.values,{a[0],a[1],a[2],a[3]},{a[4],a[5],item.size[0],item.size[1]},item.color,
        {1.f/list.width,1.f/list.height,float(r.x),float(r.y)},
        {item.frame?1.f/item.frame->width:item.texture?1.f/item.texture->width:1.f,
         item.frame?1.f/item.frame->height:item.texture?1.f/item.texture->height:1.f,list.time,0},
        {1.f/r.width,1.f/r.height,float(packet.count),0},{}};
    const auto& projection=item.projection;
    out.projection={-projection.origin[0]*projection.zoom,-projection.origin[1]*projection.zoom,projection.zoom,
        item.contours?float(item.contours->count):0.f};
    if (item.contours) {
        out.contour_ranges=item.contours->ranges;
        out.contour_edges=item.contours->edges;
    }
    out.material_inputs={item.normal_texture?1.f:0.f,item.specular_texture?1.f:0.f,0,0};
    out.specular_shininess=item.specular_shininess;
    for (unsigned i=0;i<packet.count;++i) {
        const auto& src=*packet.lights[i];
        out.lights[i]={src.color,{src.location[0],src.location[1],src.height,float(src.blend+(src.directional?0:3))},
            {src.size[0],src.size[1],0,0}};
        out.lights[i].color_energy[3]*=src.energy;
        out.lights[i].cookie_size[2]=float(src.shadow_mask);
        out.shadow_colors[i]=src.shadow_color;
    }
    return out;
}

struct Backend {
    virtual ~Backend() = default;
    virtual Frame draw(const CanvasDrawList&) = 0;
};
#ifdef DOMIRO_RENDER_OPENGL
std::unique_ptr<Backend> make_opengl(const RenderOptions&);
#endif
#ifdef DOMIRO_RENDER_VULKAN
std::unique_ptr<Backend> make_vulkan(const RenderOptions&);
#endif
} // namespace domiro::canvas_gpu
