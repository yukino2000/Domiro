// SPDX-License-Identifier: MIT
#pragma once
#include "camera.hpp"
#include "presentation.hpp"
#include <map>
#include <optional>

namespace domiro::player {
class Views {
    std::map<std::string,Camera,std::less<>> cameras_;
    struct ViewState {
        Viewport extent;
        const Camera* active=nullptr;
        double scale=1;
        bool sizeKnown=true;
        bool cameraChanged=false;
    };
    std::map<std::string,ViewState,std::less<>> views_;
    std::string primary_;
    static Vec3 point(const Json& value){
        check(value.is_array()&&value.size()==3,"camera point must have 3 coordinates");
        const auto v=value.get<std::array<float,3>>();return {v[0],v[1],v[2]};
    }
public:
    Views(const Json& manifest,const Surface& surface):primary_(surface.viewport){
        const auto add=[&](const Surface& s){
            check(views_.emplace(s.viewport,ViewState{{s.width,s.height},nullptr,1,!s.monitor}).second,"duplicate surface viewport ID");
        };
        add(surface);
        for(const auto& secondary:surface.secondary)add(secondary);
        const bool has_cameras=manifest.contains("cameras"),has_views=manifest.contains("viewports");
        check(has_cameras==has_views,"camera and viewport inventories are required together");
        if(!has_cameras){
            for(const auto& b:surface.bindings)check(b.camera.empty(),"unknown bound camera");
            return;
        }
        const auto& inventory=manifest.at("cameras");check(inventory.is_array()&&!inventory.empty()&&inventory.size()<=256,"invalid camera inventory");
        for(const auto& row:inventory){
            keys(row,{"id","projection","eye","target","up","orthoHeight","fovYDegrees","near","far","environment","cullMask","exposure","postProcess"});
            const auto projection=row.at("projection");check(projection=="perspective"||projection=="orthographic","unsupported projection");
            Camera c;c.projection=projection=="perspective"?ProjectionKind::perspective:ProjectionKind::orthographic;
            if(row.contains("eye"))c.eye=point(row.at("eye"));
            if(row.contains("target"))c.target=point(row.at("target"));
            if(row.contains("up"))c.up=point(row.at("up"));
            c.ortho_height=row.value("orthoHeight",c.ortho_height);c.fov_y_degrees=row.value("fovYDegrees",c.fov_y_degrees);c.near_plane=row.value("near",c.near_plane);c.far_plane=row.value("far",c.far_plane);
            if (row.contains("exposure")) {
                check(row.at("exposure").is_number(),"camera exposure must be numeric");
                c.exposure=row.at("exposure").get<float>();
            }
            if (row.contains("cullMask")) {
                const auto& mask=row.at("cullMask");
                check(mask.is_number_unsigned() && mask.get<std::uint64_t>() <= UINT32_MAX,"invalid camera cullMask");
                c.cull_mask=mask.get<std::uint32_t>();
            }
            if (row.contains("environment")) {
                const auto& envelope = row.at("environment");
                keys(envelope, {"ambient"});
                const auto& ambient = envelope.at("ambient");
                keys(ambient, {"enabled","source","color","intensity"});
                const auto source = ambient.at("source");
                check((source=="color" || source=="sky") && ambient.at("enabled").is_boolean() &&
                    ambient.at("intensity").is_number(), "invalid camera ambient environment");
                const auto& color = ambient.at("color");
                check(color.is_array() && color.size()==3 && std::all_of(color.begin(),color.end(),
                    [](const Json& value) { return value.is_number(); }), "invalid camera ambient color");
                c.ambient = AmbientEnvironment{ambient.at("enabled").get<bool>(),
                    source=="sky" ? AmbientSource::Sky : AmbientSource::Color, point(color), ambient.at("intensity").get<float>()};
                check(c.ambient->valid(), "invalid camera ambient values");
            }
            for(const auto& view:views_)(void)CameraView(c,view.second.extent);
            check(cameras_.emplace(id(row.at("id")),c).second,"duplicate camera");
        }
        const auto& rows=manifest.at("viewports");
        check(rows.is_array()&&rows.size()==views_.size(),"expected one viewport row per surface");
        for(const auto& row:rows){
            keys(row,{"id","camera"});
            const auto viewport=id(row.at("id"));
            check(!active(viewport),"duplicate viewport row");
            activate(viewport,id(row.at("camera")));
        }
        for(const auto& b:surface.bindings)if(!b.camera.empty())check(contains(b.camera),"unknown bound camera");
    }
    Views(const Views&)=delete;Views& operator=(const Views&)=delete;
    bool contains(std::string_view name)const{return cameras_.find(name)!=cameras_.end();}
    // Inventory entries are stable for the Run, even when the active camera changes.
    Camera& animationTarget(const std::string& id){
        const auto it=cameras_.find(id);
        check(it!=cameras_.end(),"unknown animated camera");
        return it->second;
    }
    // Compare stable camera identities, not names or floating-point projections.
    // Several surfaces can follow the same shot; a dormant camera has no viewers.
    void beginCameraChanges() {
        for(auto& entry:views_)entry.second.cameraChanged=false;
    }
    void markCameraChanged(const Camera& camera) {
        for(auto& entry:views_)if(entry.second.active==&camera)entry.second.cameraChanged=true;
    }
    bool cameraChanged(std::string_view viewport)const {
        const auto it=views_.find(viewport);
        return it!=views_.end()&&it->second.cameraChanged;
    }
    void activate(std::string_view viewport,std::string_view camera){
        const auto view=views_.find(viewport);
        check(view!=views_.end(),"unknown render viewport");
        const auto found=cameras_.find(camera);
        check(found!=cameras_.end(),"camera not found");
        view->second.active=&found->second;
    }
    void activate(std::string_view camera){activate(primary_,camera);}
    bool hasViewport(std::string_view viewport) const { return views_.find(viewport)!=views_.end(); }
    void setExtent(std::string_view viewport,Viewport extent,double scale) {
        auto it=views_.find(viewport);
        if(it==views_.end() || !std::isfinite(scale) || scale<=0) return;
        it->second.extent=extent;
        it->second.scale=scale;
        it->second.sizeKnown=extent.width>0&&extent.height>0;
    }
    std::optional<ScreenPoint> project(std::string_view viewport,Vec3 world) const {
        const auto it=views_.find(viewport);
        if(it==views_.end() || !it->second.active || !it->second.sizeKnown) return {};
        const CameraView view(*it->second.active,it->second.extent);
        const auto distance=view.view_depth(world);
        if(distance<view.near_distance() || distance>view.far_distance()) return {};
        auto position=view.project(world);
        position.x/=it->second.scale;
        position.y/=it->second.scale;
        if(!position.in_front || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.depth)) return {};
        return position;
    }

    const Camera* active(std::string_view viewport)const{
        const auto view=views_.find(viewport);
        check(view!=views_.end(),"unknown render viewport");
        return view->second.active;
    }
    const Camera* active()const{return active(primary_);}
};
}
