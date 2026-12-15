// SPDX-License-Identifier: MIT
#pragma once
#include "live.hpp"
#include "spatial_web_hit.hpp"
#include "linux_window_backend.hpp"
#include <algorithm>
#include <cmath>

namespace domiro::player {
// Only the primary presents canvas and spatial web pages. The live component
// inventory is fixed; geometry and camera describe the last presented pose.
class GtkWebHit {
    using Component = Live::InputComponent;
    Live& live_;
    const bool primary_, raw_;
    const std::optional<Camera>& camera_;
    const std::shared_ptr<const std::vector<Triangle>>& geometry_;
    SpatialWebPicker picker_;
    Viewport viewport_{};
    int scale_ = 1;

    const Component* component(std::size_t index) const {
        for (const auto& c : live_.inputComponents) if (c.canvasIndex == index) return &c;
        return nullptr;
    }
public:
    struct Point { double x, y; };
    struct Target { std::size_t index = SIZE_MAX; float x = 0, y = 0; };
    GtkWebHit(Live& live, const Surface& spec, const std::optional<Camera>& camera,
              const std::shared_ptr<const std::vector<Triangle>>& geometry)
        : live_(live), primary_(spec.id == live.primary.id), raw_(primary_ && spec.layer == "regular"),
          camera_(camera), geometry_(geometry) {}
    bool enabled() const {
        return primary_ && (raw_ || std::any_of(live_.inputComponents.begin(),live_.inputComponents.end(),
            [](const auto& c) { return c.canvasIndex != SIZE_MAX; }));
    }
    void resize(int width, int height, int scale) {
        viewport_ = {width,height};
        scale_ = scale;
    }
    bool available(std::size_t index) const {
        if (index == SIZE_MAX || !live_.web || !live_.rich || !live_.web->linked(index)) return false;
        const auto& quads = live_.rich->canvas.quads;
        if (index < quads.size()) {
            if (!quads[index].frame) return false;
        } else if (index-quads.size() >= live_.webFrames.size() || !live_.webFrames[index-quads.size()]) return false;
        const auto* c = component(index);
        return !c || (c->rect[2] > 0 && c->rect[3] > 0);
    }
    // Native regions are logical cells. Admit only complete cells, subtract
    // any cells touched by a higher, non-web component. Scene grants already
    // in out are independent. Spatial gates still require a real ray hit.
    void appendRegion(std::vector<desktop::Rect>& out) const {
        if (!primary_ || raw_ || live_.inputComponents.empty()) return;
        std::unique_ptr<cairo_region_t,decltype(&cairo_region_destroy)> region(cairo_region_create(),cairo_region_destroy);
        for (const auto& c : live_.inputComponents) {
            if (c.surface != live_.primary.id) continue;
            const auto& [x,y,w,h] = c.rect;
            if (w <= 0 || h <= 0) continue;
            const bool accept = available(c.canvasIndex);
            const auto edge = [&](long long pixel, int extent, bool roundUp) {
                const auto clipped = std::clamp<long long>(pixel,0,extent);
                return int((clipped + (roundUp ? scale_-1 : 0)) / scale_);
            };
            const int left = edge(x,viewport_.width,accept), top = edge(y,viewport_.height,accept);
            const int right = edge(1LL*x+w,viewport_.width,!accept), bottom = edge(1LL*y+h,viewport_.height,!accept);
            if (right <= left || bottom <= top) continue;
            const cairo_rectangle_int_t rect{left,top,right-left,bottom-top};
            if (accept) cairo_region_union_rectangle(region.get(),&rect);
            else cairo_region_subtract_rectangle(region.get(),&rect);
        }
        const auto status = cairo_region_status(region.get());
        if (status != CAIRO_STATUS_SUCCESS) throw std::runtime_error(cairo_status_to_string(status));
        const int count = cairo_region_num_rectangles(region.get());
        for (int i=0; i<count; ++i) {
            cairo_rectangle_int_t r{};
            cairo_region_get_rectangle(region.get(),i,&r);
            out.push_back({r.x,r.y,r.width,r.height});
        }
    }
private:
    Target canvas(std::size_t index, Point p, bool hit) const {
        if (!available(index)) return {};
        const auto& draw = live_.rich->canvas.quads[index].draw;
        double x,y,w,h;
        if (const auto* c = component(index)) {
            x=p.x-c->rect[0]; y=p.y-c->rect[1]; w=c->rect[2]; h=c->rect[3];
        } else {
            const auto& [xx,xy,yx,yy,tx,ty] = draw.transform;
            const double det = double(xx)*yy-double(yx)*xy;
            if (!det || !std::isfinite(det)) return {};
            const double px=p.x-tx, py=p.y-ty;
            x=(yy*px-yx*py)/det; y=(xx*py-xy*px)/det;
            w=draw.size[0]; h=draw.size[1];
            if (hit && draw.clip) {
                const auto& r=*draw.clip;
                if (p.x<r.x || p.y<r.y || p.x>=double(r.x)+r.width || p.y>=double(r.y)+r.height) return {};
            }
        }
        if (!(w>0 && h>0) || (hit && !(x>=0 && y>=0 && x<w && y<h))) return {};
        if (!(std::abs(x)<2147483520. && std::abs(y)<2147483520.)) return {};
        return {index,float(std::floor(x)),float(std::floor(y))};
    }
    Target spatial(Point p, const Component* gate) {
        if (!camera_ || !geometry_ || live_.webFrames.empty()) return {};
        const auto count = live_.rich->canvas.quads.size();
        if (gate && !available(gate->canvasIndex)) return {};
        if (!gate && std::none_of(live_.spatialSlots.begin(), live_.spatialSlots.end(), [&](auto slot) {
            return !component(count+slot) && available(count+slot);
        })) return {};
        const auto hit = picker_.hit(live_.rich->scene,geometry_,CameraView(*camera_,viewport_),
            p.x+0.5,p.y+0.5,gate ? gate->canvasIndex-count : SIZE_MAX);
        if (!hit) return {};
        const auto index=count+hit->texture;
        if (!gate && (component(index) || !available(index))) return {};
        return {index,hit->x,hit->y};
    }
    Point pixel(Point logical) const {
        return {std::floor(logical.x*scale_),std::floor(logical.y*scale_)};
    }
public:
    Target target(Point logical) {
        const auto p=pixel(logical);
        if (!primary_ || !live_.rich || !(p.x>=0 && p.y>=0 && p.x<viewport_.width && p.y<viewport_.height)) return {};
        // An unbound component also owns its island; don't tunnel through it.
        for (auto it=live_.inputComponents.rbegin(); it!=live_.inputComponents.rend(); ++it) {
            const auto& [x,y,w,h]=it->rect;
            if (it->surface==live_.primary.id && p.x>=x && p.y>=y && p.x-x<w && p.y-y<h)
                return it->spatial ? spatial(p,&*it) : canvas(it->canvasIndex,p,true);
        }
        if (!raw_) return {};
        for (auto i=live_.rich->canvas.quads.size(); i-- != 0;)
            if (!component(i)) if (auto at=canvas(i,p,true); at.index!=SIZE_MAX) return at;
        return spatial(p,nullptr);
    }
    Target captured(std::size_t index, Point logical, Target visible) const {
        if (!available(index)) return {};
        if (visible.index==index) return visible;
        if (index<live_.rich->canvas.quads.size()) {
            const auto at=canvas(index,pixel(logical),false);
            if (at.index==index) return at;
        }
        return {index,-1,-1}; // Never release on a stale spatial UV.
    }
};
} // namespace domiro::player
