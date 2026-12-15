// SPDX-License-Identifier: MIT
#include "views.hpp"

#include <cmath>
#include <iostream>

using namespace domiro;
using namespace domiro::player;

namespace {
void expect_reject(const Json& m, std::string_view reason) {
    try {
        const auto cfg=config(m);
        (void)Views(m,cfg);
    } catch(const std::invalid_argument& e) {
        if(std::string_view(e.what()).find(reason)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error("accepted invalid manifest: "+std::string(reason));
}

bool near(double a,double b){return std::abs(a-b)<1e-6;}
ScreenPoint project(const Camera* camera,const Surface& surface) {
    check(camera!=nullptr,"missing initial camera");
    return CameraView(*camera,{surface.width,surface.height}).project({1,0,0});
}
}

int main(){try{
    const auto m=Json::parse(R"JSON({
      "format":"domiro.app/1","scene":"scene.tri",
      "display":{"surfaces":[
        {"id":"main","viewport":"desktop","layer":"regular","extent":{"mode":"fixed","unit":"dip","width":640,"height":480}},
        {"id":"aux","viewport":"inspection","layer":"regular","extent":{"mode":"fixed","unit":"dip","width":480,"height":480}}
      ]},
      "cameras":[
        {"id":"wide","projection":"orthographic","orthoHeight":4},
        {"id":"inspect","projection":"perspective","fovYDegrees":90}
      ],
      "viewports":[{"id":"inspection","camera":"inspect"},{"id":"desktop","camera":"wide"}],
      "tools":[{"name":"act","plan":{"root":{"op":"sequence","children":[
        {"op":"emit","marker":"hide"},{"op":"emit","marker":"switch"}
      ]}}}],
      "presentation":{"bindings":[
        {"action":"act","marker":"hide","op":"surface.hide","surface":"aux"},
        {"action":"act","marker":"switch","op":"camera.activate","viewport":"inspection","camera":"wide"}
      ]}
    })JSON");
    const auto cfg=config(m);
    check(cfg.id=="main"&&cfg.secondary.size()==1&&cfg.secondary[0].id=="aux","incorrect primary or secondary surface");
    Views views(m,cfg);
    const auto& aux=cfg.secondary[0];
    const auto desktop_before=project(views.active(),cfg);
    const auto aux_before=project(views.active(aux.viewport),aux);
    check(desktop_before.inside&&aux_before.inside&&near(desktop_before.x,440)&&near(aux_before.x,288),"initial projections differ from expected coordinates");
    const auto& hide=cfg.bindings.at(0);
    const auto& shot=cfg.bindings.at(1);
    check(hide.is_surface()&&!hide.visible&&hide.surface==aux.id&&!shot.is_surface(),"invalid secondary marker routing");
    const auto& wide=views.animationTarget("wide");
    const auto& inspect=views.animationTarget("inspect");
    views.beginCameraChanges();
    views.markCameraChanged(wide);
    check(views.cameraChanged(cfg.viewport)&&!views.cameraChanged(aux.viewport),"unrelated camera invalidated aux");
    views.markCameraChanged(inspect);
    check(views.cameraChanged(cfg.viewport)&&views.cameraChanged(aux.viewport),"second camera lost first change");
    views.activate(shot.viewport,shot.camera);
    check(near(project(views.active(aux.viewport),aux).x,360)&&near(project(views.active(),cfg).x,440),"secondary activation changed primary or missed secondary");
    views.beginCameraChanges();
    views.markCameraChanged(inspect);
    check(!views.cameraChanged(cfg.viewport)&&!views.cameraChanged(aux.viewport),"unused shot requested rendering");
    views.markCameraChanged(wide);
    check(views.cameraChanged(cfg.viewport)&&views.cameraChanged(aux.viewport),"shared shot missed a viewer");
    views.activate("inspect");
    check(near(project(views.active(),cfg).x,368)&&near(project(views.active(aux.viewport),aux).x,360),"primary activation changed the secondary camera");

    auto invalid=m;invalid["display"]["surfaces"][1]["id"]="main";expect_reject(invalid,"duplicate surface ID");
    invalid=m;invalid["display"]["surfaces"][1]["viewport"]="desktop";expect_reject(invalid,"duplicate surface viewport ID");
    invalid=m;invalid["presentation"]["bindings"][0]["surface"]="missing";expect_reject(invalid,"unknown presentation surface");
    invalid=m;invalid["presentation"]["bindings"][1]["viewport"]="missing";expect_reject(invalid,"unknown camera viewport");
    invalid=m;invalid["presentation"]["bindings"][1]["camera"]="missing";expect_reject(invalid,"unknown bound camera");
    invalid=m;invalid["viewports"][0]["id"]="missing";expect_reject(invalid,"unknown render viewport");
    invalid=m;invalid["viewports"][0]["id"]="desktop";expect_reject(invalid,"duplicate viewport row");
    invalid=m;invalid["viewports"][0]["camera"]="missing";expect_reject(invalid,"camera not found");
    invalid=m;invalid["viewports"].erase(0);expect_reject(invalid,"expected one viewport row per surface");
    invalid=m;invalid.erase("cameras");expect_reject(invalid,"required together");
    invalid=m;invalid["display"]["surfaces"][1]["secondary"]=Json::array();expect_reject(invalid,"unknown surface or presentation field");
    invalid=m;
    auto& surfaces=invalid["display"]["surfaces"];
    for(int i=2;i<=16;++i){auto next=surfaces.at(0);next["id"]="surface-"+std::to_string(i);next["viewport"]="view-"+std::to_string(i);surfaces.push_back(std::move(next));}
    expect_reject(invalid,"expected 1 to 16 surfaces");
    for(const auto* removed:{"panel.flight","panel.toss"}){
        invalid=m;
        invalid["presentation"]["bindings"][0]={{"action","act"},{"marker","hide"},{"op",removed},{"panel","panel"}};
        expect_reject(invalid,"unsupported presentation operation");
    }

    auto fallback=m;fallback.erase("cameras");fallback.erase("viewports");fallback.erase("presentation");
    const auto fallback_cfg=config(fallback);
    const Views auto_views(fallback,fallback_cfg);
    check(!auto_views.active()&&!auto_views.active("inspection"),"no authored camera must preserve each viewport's fallback");
    std::cout<<"Two viewport projections stayed independent: desktop 440 -> 368, inspection 288 -> 360. Invalid routing rejected.\n";
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
