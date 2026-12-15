// SPDX-License-Identifier: MIT
#pragma once
#include "playback.hpp"
#include "popup.hpp"
#include "anchor.hpp"
#include "panel_updates.hpp"
#include "property_playback.hpp"
#include "script_properties.hpp"
#include "material_tints.hpp"
#include "native_motion.hpp"
#include "../behavior-session/mixed_step.hpp"
#include "../behavior-session/event_delivery.hpp"
#include <mutex>
#include <deque>
#include <tuple>
#include "views.hpp"
#include "run_registration.hpp"
#include "gpu.hpp"
#include "scene.hpp"
#include "scene_shader_geometry.hpp"
#include "scene_stencil.hpp"
#include "../js-host/framework_event_types.hpp"
#include "particle_playback.hpp"
#include "model_motion.hpp"
#include "particle_source_motion.hpp"
#include "package_verification.hpp"
#include "web_pages.hpp"
#ifdef _WIN32
#include "win32.hpp"
#endif
namespace domiro::player {
// Camera inventory and selection are scoped to this Run.
struct Live {
    struct InputComponent {
        std::string id,surface,canvasItem;
        std::array<int,4> rect,initial;
        std::size_t canvasIndex=SIZE_MAX;
        bool spatial=false;
    };
    std::vector<InputComponent> inputComponents; // Manifest order; only rect mutates after construction.
    const Surface& primary;
    std::string_view manifestSnapshot; // main owns the buffer until present() returns.
    PlaybackScene scene;
    Views views;
    std::map<std::string,std::shared_ptr<const panel::Definition>> panels;
    std::map<std::string,std::pair<int,int>> panelSizes;
    std::map<std::string,panel::AnchorRect> embeddedPanels;
    std::map<std::string,panel::AnchorRect> regularPanels;
    panel::AnchorHost anchorHost{};
    std::function<std::unique_ptr<panel::Popup>(const std::string&,panel::AnchorRect,
        std::shared_ptr<const panel::Definition>,panel::Emit)> mountEmbedded;
    std::set<std::string> borderlessPanels;
    std::map<std::pair<std::string,std::string>,PanelUpdate> bindings;
    std::map<std::pair<std::string,std::string>,PoseControlBinding> poseBindings;
    struct ClipStart {
        std::uint64_t ticket;
        std::string instance,clip,marker;
        std::atomic_bool cancelled{false};
        ClipStart(std::uint64_t t,const std::string& i,const std::string& c,const std::string& m):ticket(t),instance(i),clip(c),marker(m){}
    };
    using ClipRequest=std::shared_ptr<ClipStart>;
    struct ClipWait { ClipRequest request; animation::ClipMarkerCursor cursor; std::optional<double> sampleTime; double duration; };
    bool pendingPresentationFrame=false;
    bool pendingWebFrame=false,webOnlyFrame=false;
    std::map<std::string,ClipWait> clipWaits; // UI thread; one playback per occurrence ID.
    std::map<std::uint64_t,ClipRequest> clipRequests; // Under inboxMutex; cancellation never needs queue capacity.
    struct PlaybackRun {std::string clip;std::uint64_t ticket;};
    std::map<std::string,PlaybackRun> animationRuns;
    std::map<std::string,std::uint64_t,std::less<>> propertyRuns;
    struct PlaybackCommand {const Binding* binding;std::uint64_t ticket;};
    std::map<std::pair<std::string,std::string>,const Binding*> playbackMarkers;
    bool lifecycleModels=false;
    using PanelCommand=std::pair<std::string,PanelPatch>;
    struct PoseCommand {std::string execution;PoseControlCommand value;};
    struct MarkerCommand {const Binding* binding;};
    using Projected=std::variant<PanelCommand,PoseCommand,ClipRequest,MarkerCommand,PlaybackCommand>;
    struct Queued {Projected item;std::string execution;Queued(Projected p,std::string e={}):item(std::move(p)),execution(std::move(e)){}};
    std::deque<Queued> inbox;
    std::mutex inboxMutex;
    Host* host=nullptr; // Borrowed on UI thread until the owner stops dispatching input.
    RunRegistration* registration=nullptr;
    std::optional<SceneAsset> rich;
    RenderOptions renderOptions{};
    WebTextureFrames webFrames;
    ViewportLayers viewportLayers;
    std::map<const Camera*,std::size_t> postByCamera;
    std::set<std::size_t> reservedPost;
    std::vector<std::size_t> spatialSlots;
    struct WebLocality { std::string name; std::array<float,4> value; };
    std::map<std::size_t,WebLocality> webLocality;
    int targetFps=60;
    std::unique_ptr<RenderSession> gpuSession;
    std::map<std::string,std::unique_ptr<RenderSession>> temporalPeers;
    struct FlatViewSession {
        const std::vector<Triangle>* source=nullptr;
        std::unique_ptr<RenderSession> session;
    };
    FlatViewSession fittedFlat, cameraFlat;
    std::optional<Camera> restCamera;
    std::vector<dynamics::TriangleRange> overlayPickRanges; // Immutable after scene validation.
    ModelMotion motion;
    PropertyPlayback properties;
    ScriptProperties scriptProperties;
    std::vector<ScriptProperties::Pending> pendingScriptProperties;
    bool scriptPublish=false, scriptCommitFailed=false;
    MaterialTints materialTints;
    std::unique_ptr<WebPages> web;
    std::unique_ptr<SceneBehavior> behavior;
    std::unique_ptr<NativeMotion> nativeMotion;
    std::unique_ptr<MixedStep> mixed; // Borrows both runtimes; destroyed before either.
    bool hasMotion()const{return behavior||nativeMotion;}
    void compose(){motion.compose(scene.triangles(),behavior?&behavior->positions():nullptr,nativeMotion?&nativeMotion->positions():nullptr);}
    void startMotionClock(){
        compose();
        lastBehavior=Clock::now();
        if(particleSources.enabled())particleSources.sample(rich->scene,scene,lastBehavior,&motion,true);
    }
    std::function<void(const Binding&)> applyMarker;
    std::function<void()> releaseSceneCapture;
    bool gripEvents=false;
    std::optional<std::string_view> announcedGrip; // Instance IDs borrow the scene's frozen inventory.
    std::map<std::pair<std::string,std::string>,const Binding*> markers;
    bool hasLifecycle()const noexcept{return lifecycleModels;}
    // Frozen before the host starts. Only committed, opted-in public events
    // cross threads; behavior realms stay on the scene thread.
    std::map<std::string,std::vector<std::string>> eventModels;
    std::map<std::tuple<std::string,std::string,std::string>,std::vector<std::string>,std::less<>> localEventModels;
    std::mutex eventMutex;
    std::map<std::string,BehaviorOccurrence> eventOccurrences; // Guarded by eventMutex, no cross-thread VM operations.
    struct Delivery {BehaviorOccurrence occurrence;std::string type;Json data;};
    std::deque<Delivery> events;
    std::string behaviorRunId;
    std::map<std::string,std::unique_ptr<panel::Popup>> popups;
    Clock::time_point lastBehavior{};
    std::atomic_bool behaviorReady{false};
    const Clock::time_point shaderEpoch=Clock::now();
    bool shaderTimeActive=false;
    bool cameraOnlyFrame=false;
    bool textureResidency=false;
    ParticlePlayback particlePlayback;
    ParticleSourceMotion particleSources;
    void loadInputComponents(const Json& manifest){
        const auto rows=manifest.find("inputComponents");
        if(rows==manifest.end())return;
        check(rows->is_array()&&!rows->empty()&&rows->size()<=64,"expected 1 to 64 input components");
        std::set<std::string> names;
        std::set<std::size_t> linked;
        inputComponents.reserve(rows->size());
        for(const auto& row:*rows){
            keys(row,{"id","surface","rect","canvasItem","webSurface"});
            auto name=id(row.at("id")), surface=id(row.at("surface"));
            check(names.insert(name).second,"duplicate input component ID");
            check(primary.id==surface||std::any_of(primary.secondary.begin(),primary.secondary.end(),
                [&](const Surface& target){return target.id==surface;}),"unknown input component surface");
            const auto& rect=row.at("rect");
            check(rect.is_array()&&rect.size()==4,"expected four input component rectangle coordinates");
            std::array<double,4> lanes;
            for(std::size_t i=0;i<lanes.size();++i){
                check(rect[i].is_number_integer(),"input component rectangle requires integer coordinates");
                lanes[i]=rect[i].get<double>();
            }
            const auto validated=ScriptProperties::parseComponentRect(lanes.data());
            check(validated.has_value(),"input component rectangle is out of bounds");
            InputComponent component{std::move(name),std::move(surface),{},*validated,*validated};
            if(const auto item=row.find("canvasItem");item!=row.end()){
                component.canvasItem=id(*item);
                check(component.surface==primary.id&&rich.has_value(),"input component canvas item requires the primary surface");
                const auto& quads=rich->canvas.quads;
                const auto found=std::find_if(quads.begin(),quads.end(),[&](const auto& q){return q.id==component.canvasItem;});
                check(found!=quads.end(),"unknown input component canvas item");
                const auto& draw=found->draw;
                check(draw.size[0]==component.rect[2]&&draw.size[1]==component.rect[3],
                      "input component rectangle size must match its canvas item");
                check(draw.transform[0]==1&&draw.transform[1]==0&&draw.transform[2]==0&&draw.transform[3]==1&&!draw.clip,
                      "input component canvas item requires identity linear transform and no clip");
                component.canvasIndex=static_cast<std::size_t>(found-quads.begin());
                check(linked.insert(component.canvasIndex).second,"canvas item has multiple input components");
                check(!reservedPost.count(component.canvasIndex),"camera post-process cannot receive input");
            } else if(const auto page=row.find("webSurface");page!=row.end()){
                check(component.surface==primary.id&&rich.has_value(),"spatial input requires primary scene");
                const auto& textures=rich->scene.textures;
                const auto name=id(*page);
                auto it=std::find_if(textures.begin(),textures.end(),[&](const auto& t){return t.web_id==name;});
                check(it!=textures.end(),"unknown spatial web surface");
                component.canvasIndex=rich->canvas.quads.size()+std::size_t(it-textures.begin());
                component.spatial=true;
                check(linked.insert(component.canvasIndex).second,"web surface has multiple input components");
            }
            check(!component.canvasItem.size()||!row.contains("webSurface"),"conflicting input component bindings");
            inputComponents.push_back(std::move(component));
        }
    }
    Live(const std::filesystem::path& dir,const Json& m,const Surface& cfg,
         const package_verification::ShaderPackage* shaders=nullptr)
        :Live(dir,m,cfg,shaders,packed::load(dir/"scene.tri")) {}
    Live(const std::filesystem::path& dir,const Json& m,const Surface& cfg,
         const package_verification::ShaderPackage* shaders,std::shared_ptr<const packed::Geometry> geometry)
        :primary(cfg),scene(dir,m,geometry),views(m,cfg),motion(m,scene.triangles().size()){
        lifecycleModels=m.contains("lifecycleModels");
        properties.onEnd([this](std::string_view clip,bool natural){
            auto it=propertyRuns.find(clip);
            if(it==propertyRuns.end())return;
            resolvePlayback(it->second,natural?Host::PlaybackEnd::completed:Host::PlaybackEnd::interrupted);
            propertyRuns.erase(it);
            dispatchFrameworkBehaviorEvent(natural?"property.completed":"property.interrupted",{{"clip",clip}});
        });
        if(auto events=m.find("events");events!=m.end())
            gripEvents=std::any_of(events->begin(),events->end(),[](const Json& e){return e.at("publisher").contains("grab");});
        if (scene.hasGrabs()) for (const auto& grab:m.at("interaction").at("grabs")) {
            if(grab.at("mode")=="static")
                check(!motion.hierarchy.isParent(grab.at("instance").get_ref<const std::string&>()),"static grip cannot translate a hierarchy parent");
            for (const auto& span:grab.at("ranges")) overlayPickRanges.push_back({
                span.at("offset").get<std::size_t>(),span.at("count").get<std::size_t>()});
        }
        if(m.contains("renderScene")){
            check(m.at("renderScene")=="scene.render","unknown material scene format");
            const auto draw=dir/"scene.render";
            if(shaders)rich=read_scene(draw,&shaders->programs,shaders->scene,geometry);
            else{
                check(std::filesystem::is_regular_file(std::filesystem::symlink_status(draw)),"expected regular material scene");
                rich=read_scene(draw,nullptr,std::nullopt,geometry);
            }
            check(rich->scene.triangles.size()==scene.triangles().size(),"material and geometry counts differ");
            for(std::size_t i=0;i<rich->scene.textures.size();++i){
                const auto& texture=rich->scene.textures[i];
                if(texture.web_id.empty())continue;
                check(m.contains("webSurfaces")&&std::any_of(m.at("webSurfaces").begin(),m.at("webSurfaces").end(),
                    [&](const Json& page){return page.value("spatial",false)&&page.at("id")==texture.web_id;}),
                    "scene texture has no spatial web surface");
                spatialSlots.push_back(i);
                for(const auto& page:m.at("webSurfaces")){
                    if(page.at("id")!=texture.web_id||!page.contains("localDamage"))continue;
                    const auto& rule=page.at("localDamage");
                    webLocality.emplace(i,WebLocality{rule.at("shaderGlobal").get<std::string>(),
                                                      rule.at("equals").get<std::array<float,4>>()});
                }
            }
            if(!spatialSlots.empty())webFrames.resize(rich->scene.textures.size());
            textureResidency=has_camera_resident_textures(rich->scene);
            const auto observeTime=[&](const ShaderProgram& shader){
                if(shader.code){
                    const auto time=shader.code->metadata.find("uses_time");
                    shaderTimeActive|=time!=shader.code->metadata.end()&&time->second=="1";
                }
            };
            for(const auto& material:rich->scene.materials)
                if(material.shader)observeTime(*material.shader);
            visitSceneShaderHosts(rich->scene,[&](auto,const auto&,const ShaderProgram& shader){
                observeTime(shader);
            });
            if (!rich->scene.models.empty() || !rich->scene.particle_collision_models.empty())
                scene.bindShaderModels(rich->scene);
            particleSources.sample(rich->scene,scene,Clock::now());
            for (const auto span : overlayPickRanges)
                for (std::size_t i = span.offset; i < span.offset + span.count; ++i) {
                    const auto& shader = rich->scene.materials[rich->scene.triangles[i].material].shader;
                    check(!shader || !shader->code->uses_vertex || shader->code->color_passthrough,
                          "vertex-deformed faces cannot grant pointer grabs without a raster world hit");
                }
#ifndef _WIN32
            check(overlayPickRanges.empty() || rich->scene.models.empty(),
                  "vertex-deformed scenes with pointer grabs require raster ownership on this platform");
            check(overlayPickRanges.empty() || !scene_stencil::enabled(rich->scene),
                  "spatial stencil with pointer grabs requires raster ownership on this platform");
            check(overlayPickRanges.empty() || !has_fragment_depth(rich->scene),
                  "authored fragment DEPTH with pointer grabs requires raster ownership on this platform");
            check(overlayPickRanges.empty() || !scene_stencil::needs_raster_pick(rich->scene),
                  "spatial occlusion with pointer grabs requires raster ownership on this platform");
            check(overlayPickRanges.empty() || !has_spatial_sample_coverage(rich->scene),
                  "spatial alpha-to-coverage with pointer grabs requires raster ownership on this platform");
            check(overlayPickRanges.empty() || std::none_of(rich->scene.materials.begin(), rich->scene.materials.end(),
                [](const auto& m) { return m.vertex_color_as_albedo && (m.alpha_cutoff || m.blend); }),
                "vertex-color coverage with pointer grabs requires raster ownership on this platform");
#endif
        }
        if (const auto q=m.find("renderQuality"); q!=m.end()) {
            keys(*q,{"msaa","textureFilter","targetFps","temporalAA","directionalShadows","viewTransform"});
            const auto& samples=q->at("msaa");
            check(samples.is_number_integer() && (samples==1 || samples==2 || samples==4 || samples==8),
                  "renderQuality.msaa requires 1, 2, 4 or 8 samples");
            const auto& filter=q->at("textureFilter");
            check(filter=="nearest" || filter=="linear" || filter=="linear-mipmap",
                  "unknown renderQuality.textureFilter");
            renderOptions.msaa_samples=samples.get<int>();
            renderOptions.texture_filter=filter=="nearest"?TextureFilter::Nearest:
                                     filter=="linear"?TextureFilter::Linear:TextureFilter::LinearMipmap;
            if(const auto fps=q->find("targetFps");fps!=q->end()){
                check(fps->is_number_integer()&&(*fps==30||*fps==60||*fps==120),"renderQuality.targetFps requires 30, 60 or 120");
                targetFps=fps->get<int>();
            }
            for(const auto key:{"temporalAA","directionalShadows"})
                if(q->contains(key))check(q->at(key).is_boolean(),"renderQuality effect switch must be boolean");
            renderOptions.temporal_aa=q->value("temporalAA",false);
            renderOptions.directional_shadows=q->value("directionalShadows",false);
            if (rich && renderOptions.directional_shadows) validate_displaced_shadow_programs(rich->scene);
            if(const auto view=q->find("viewTransform");view!=q->end()){
                check(*view=="standard"||*view=="agx","unknown renderQuality.viewTransform");
                renderOptions.agx=*view=="agx";
            }
            check(rich || (samples==1 && filter=="nearest" && !renderOptions.temporal_aa && !renderOptions.directional_shadows && !renderOptions.agx),
                  "non-default GPU effects require scene.render");
        }
        if (rich) scene_stencil::validate_quality(scene_stencil::enabled(rich->scene),renderOptions.msaa_samples,
            renderOptions.temporal_aa,renderOptions.directional_shadows);
        if (rich) validate_fragment_depth_scene(rich->scene,renderOptions.temporal_aa);
        if (rich) scene_stencil::validate_occlusion_quality(rich->scene,renderOptions.temporal_aa);
        if(!rich&&!views.active()&&(m.contains("behavior")||m.contains("nativeFrame")||m.contains("propertyClips")||m.contains("lifecycleModels")||
                                   m.contains("jointChains")||scene.hasGrabs()||scene.hasAttachments())){
            Camera c;const auto& tris=scene.triangles();
            if(!tris.empty()){
                Vec3 lo=tris.front()[0],hi=lo;
                for(const auto& t:tris)for(const auto p:t){lo.x=std::min(lo.x,p.x);lo.y=std::min(lo.y,p.y);lo.z=std::min(lo.z,p.z);hi.x=std::max(hi.x,p.x);hi.y=std::max(hi.y,p.y);hi.z=std::max(hi.z,p.z);}
                c.target={lo.x/2+hi.x/2,lo.y/2+hi.y/2,lo.z/2+hi.z/2};c.ortho_height=std::max({0.001,(double(hi.x)-lo.x)*cfg.height/cfg.width,double(hi.y)-lo.y})/0.9;
                const double dist=std::max({5.0,c.ortho_height,double(hi.z)-lo.z,std::abs(double(hi.z))*1e-5});
                c.eye={c.target.x,c.target.y,float(hi.z+dist)};c.far_plane=4*dist;
            }restCamera=c;
        }
        if(m.contains("panels")){
            const auto& all=m.at("panels");check(all.is_array()&&all.size()<=256,"invalid panel inventory");
            for(const auto& p:all){
                keys(p,{"id","resource","size","styledContent","borderless","inSurface","transform","nodeTransforms",
                        "transformMode","nodeTransformModes","localPointer","scrollTree"});
                const auto name=id(p.at("id"));
                if(p.contains("inSurface")){
                    const auto& place=p.at("inSurface");keys(place,{"surface","rect"});
                    const bool regular=cfg.layer=="regular"&&!cfg.transparent;
                    const bool overlay=cfg.layer=="overlay"&&cfg.transparent&&embeddedPanels.empty();
                    check((regular||overlay)&&!p.contains("size")&&!p.contains("borderless")&&id(place.at("surface"))==cfg.id,
                          "inSurface requires a regular opaque primary or one transparent primary overlay");
#ifndef _WIN32
                    check(regular,"embedded overlay panels require Windows");
#endif
                    const auto& r=place.at("rect");check(r.is_array()&&r.size()==4,"expected inSurface DIP rectangle");
                    for(std::size_t i=0;i<4;++i)
                        check(r[i].is_number_integer()&&r[i]>=(i<2?0:1)&&r[i]<=(i<2?16384:4096),"invalid inSurface DIP rectangle");
                    auto& inventory=regular?regularPanels:embeddedPanels;
                    inventory.emplace(name,panel::AnchorRect{r[0].get<int>(),r[1].get<int>(),r[2].get<int>(),r[3].get<int>()});
                }
                const bool regular=regularPanels.count(name)!=0;
                if(regular){
                    if(p.contains("transform"))keys(p.at("transform"),{"position"});
                    check(!p.contains("transformMode")||p.at("transformMode")=="live",
                          "regular viewport child requires live relative position");
                }
#ifndef _WIN32
                check(!p.contains("styledContent")&&!p.contains("size")&&!p.contains("borderless")&&
                      !p.contains("nodeTransforms")&&!p.contains("nodeTransformModes")&&
                      (regular||(!p.contains("transform")&&!p.contains("transformMode"))),
                      "enhanced popup panels are not supported on this platform");
#endif
                if(p.contains("styledContent"))check(p.at("styledContent")==true,"invalid panel content requirement");
                if(p.contains("borderless")){
                    check(p.at("borderless")==true,"invalid borderless panel requirement");
                    borderlessPanels.insert(name);
                }
                if(p.contains("size")){
                    const auto& s=p.at("size");
                    check(s.is_array()&&s.size()==2&&s[0].is_number_integer()&&s[1].is_number_integer()&&
                          s[0]>=1&&s[0]<=4096&&s[1]>=1&&s[1]<=4096,"invalid panel client size");
                    panelSizes.emplace(name,std::make_pair(s[0].get<int>(),s[1].get<int>()));
                }
                auto def=std::make_shared<const panel::Definition>(panel::Definition::parse(asset_text(dir,p.at("resource").get<std::string>(),"panel-")));
                auto hasNode=[&](auto predicate){
                    const auto has=[&](const auto& recurse,const panel::Definition& definition)->bool{
                        for(const auto& node:definition.nodes){
                            if(predicate(node)) return true;
                            for(const auto& entry:node.templates) if(recurse(recurse,*entry.second)) return true;
                        }
                        return false;
                    };
                    return has(has,*def);
                };
                const bool scrollTree=hasNode([](const auto& node){return node.scroll.has_value()||node.selectable;});
                check(scrollTree?(p.contains("scrollTree")&&p.at("scrollTree")==true):!p.contains("scrollTree"),
                      "panel scrollTree differs from its resource");
                const bool nodeTransforms=hasNode([](const auto& node){return node.transform.has_value();});
                check(nodeTransforms?(p.contains("nodeTransforms")&&p.at("nodeTransforms")==true):!p.contains("nodeTransforms"),
                      "panel nodeTransforms differs from its resource");
                const bool nodeModes=hasNode([](const auto& node){return node.transform_mode.has_value();});
                check(nodeModes?(p.contains("nodeTransformModes")&&p.at("nodeTransformModes")==true):!p.contains("nodeTransformModes"),
                      "panel nodeTransformModes differs from its resource");
                const bool localPointer=hasNode([](const auto& node){return node.local_pointer;});
                check(localPointer?(p.contains("localPointer")&&p.at("localPointer")==true):!p.contains("localPointer"),
                      "panel localPointer differs from its resource");
                check(def->id==name&&panels.emplace(name,def).second,"duplicate or mismatched panel ID");
                if(p.contains("transform"))properties.setRestPanel(name,p.at("transform"));
                if(p.contains("transformMode"))properties.setPanelMode(name,p.at("transformMode"));
            }
        }
        for(const auto& tool:m.at("tools"))if(tool.contains("plan")){
            std::vector<const Json*> nodes{&tool.at("plan").at("root")};
            while(!nodes.empty()){
                const auto& n=*nodes.back();nodes.pop_back();
                if(n.at("op")=="playUntilMarker")scene.markedClip(n.at("instance"),n.at("clip"),n.at("marker"));
                check(n.at("op")!="flyPanel","flyPanel was removed; use emit and property.play");
                if(n.contains("children"))for(const auto& child:n.at("children"))nodes.push_back(&child);
            }
        }
        for(const auto& b:cfg.bindings){
            if(!b.panel.empty())check(panels.count(b.panel)==1,"unknown bound panel");
            if(!b.instance.empty()&&!b.mount&&b.transport==ClipTransport::None)check(scene.canPlay(b.instance,b.clip),"unknown bound animation");
            if(b.transport!=ClipTransport::None){
                const auto duration=scene.commonClipDuration(b.instance,b.clip);
                check(duration.has_value(),"clip transport requires matching duration on all instance meshes");
                if(b.transport==ClipTransport::Seek)check(std::isfinite(b.transportValue)&&b.transportValue>=0&&b.transportValue<=*duration,"clip seek outside duration");
                if(b.transport==ClipTransport::Rate)check(std::isfinite(b.transportValue)&&b.transportValue>=0.125&&b.transportValue<=8,"clip rate must be within [0.125,8]");
            }
            if(!b.camera.empty())check(views.contains(b.camera),"unknown bound camera");
            if(b.mount)check(scene.hasLifecycleSlot(b.instance),"unknown model lifetime binding");
            const auto key=std::pair{b.action,b.marker};
            markers.emplace(key,&b);
            if(!b.propertyClip.empty()||(!b.instance.empty()&&!b.clip.empty()&&b.transport==ClipTransport::None))
                playbackMarkers.emplace(key,&b);
        }
        for(const auto& b:cfg.bindings)if(!b.update.is_null())for(const auto& tool:m.at("tools"))if(tool.at("name")==b.action)
            bindings.emplace(std::make_pair(b.action,b.marker),parse_panel_update(b.update,tool,*panels.at(b.panel)));
        for(const auto& b:cfg.bindings)if(!b.pose.is_null())for(const auto& tool:m.at("tools"))if(tool.at("name")==b.action)
            poseBindings.emplace(std::make_pair(b.action,b.marker),parse_pose_control(b.pose,tool,scene));
        const auto originalMaterials=rich?rich->scene.materials.size():0;
#ifndef DOMIRO_RENDER_VULKAN
        if(rich){
            check(!rich->scene.sky,"sky shader requires a Vulkan Player build");
            check(!rich->scene.fog,"fog shader requires a Vulkan Player build");
            check(rich->scene.particles.empty(),"particle shader requires a Vulkan Player build");
            check(rich->scene.texture_blits.empty(),"texture_blit shader requires a Vulkan Player build");
        }
#endif
        const bool hasCanvas=rich&&!rich->canvas.empty();
        check(hasCanvas?(m.contains("canvasItems")&&m.at("canvasItems")==true):!m.contains("canvasItems"),
              "canvasItems requirement differs from the authorized scene");
#if !defined(DOMIRO_RENDER_VULKAN) && !defined(DOMIRO_RENDER_OPENGL)
        check(!hasCanvas,"canvas_item requires a GPU build");
#elif !defined(DOMIRO_RENDER_VULKAN)
        if(hasCanvas){
            check(rich->canvas.nodes.empty(),"native canvas_item UI nodes require Vulkan");
            check(rich->canvas.quads_have_gl(),"canvas_item quad package lacks OpenGL stages; rebuild it");
        }
#endif
        if(hasCanvas) {
            check(rich->canvas.quads.empty()||(!scene.hasGrabs()&&(cfg.layer!="overlay"||cfg.transparent)),
                  "canvas quads require no 3D grabs and a transparent overlay when using overlay");
            properties.onShaderGlobalsChanged([this]{
                if(!rich->canvas.quads.empty())pendingPresentationFrame=true;
                for(const auto& node:rich->canvas.nodes) invalidateCanvasPanel(node.panel);
            });
            for(auto& q:rich->canvas.quads)
                properties.registerShaderHost(animation::PropertyShaderHost::CanvasItem,q.id,q.draw.program->uniforms,
                    q.draw.values,[this]{pendingPresentationFrame=true;});
            for(auto& mount:rich->canvas.nodes) {
                const auto found=panels.find(mount.panel);
                check(found!=panels.end(),"canvas node references an undeclared panel");
                const auto& nodes=found->second->nodes;
                const auto match=std::find_if(nodes.begin(),nodes.end(),[&](const auto& n){return n.id==mount.node;});
                check(match!=nodes.end()&&match->appearance.surface&&
                      (match->kind==panel::Kind::Panel||match->kind==panel::Kind::Row||
                       match->kind==panel::Kind::Column||match->kind==panel::Kind::ScrollList),
                      "canvas node requires an existing authored container surface");
                properties.registerShaderPanelNode(mount.panel,mount.node,mount.draw.program->uniforms,
                    mount.draw.values,[this,name=mount.panel]{invalidateCanvasPanel(name);});
            }
        }
        if(m.contains("cameras"))for(const auto& camera:m.at("cameras")){
            if(!camera.contains("postProcess"))continue;
            check(hasCanvas,"camera post-process requires a canvas program");
            const auto& quads=rich->canvas.quads;
            auto name=id(camera.at("postProcess"));
            auto found=std::find_if(quads.begin(),quads.end(),[&](const auto& q){return q.id==name;});
            check(found!=quads.end(),"unknown camera post-process");
            const auto& draw=found->draw;
            check(draw.program->reads_screen()&&draw.program->blend==CanvasBlend::Disabled&&!draw.program->receives_lights&&
                  !draw.texture&&!draw.normal_texture&&!draw.specular_texture,"invalid camera post-process shader");
            if(m.contains("webSurfaces"))for(const auto& page:m.at("webSurfaces"))
                check(!page.contains("canvasItem")||page.at("canvasItem")!=name,"post-process cannot mount a web page");
            const auto slot=std::size_t(found-quads.begin());
            postByCamera.emplace(&views.animationTarget(id(camera.at("id"))),slot);
            reservedPost.insert(slot);
        }
        loadInputComponents(m);
        scene.bindChainMotion(m, rich ? &rich->scene : nullptr);
        properties.load(m,scene,rich?&*rich:nullptr,motion.hierarchy,panels,regularPanels,&views);
        scriptProperties.load(m,properties,scene,rich?&*rich:nullptr,motion.hierarchy,panels,regularPanels,inputComponents);
        if(const auto found=m.find("events");found!=m.end())
            scriptPublish=std::any_of(found->begin(),found->end(),[](const Json& e){
                const auto& publisher=e.at("publisher");
                return publisher.contains("program")&&!publisher.contains("runtime");
            });
        for(const auto& b:cfg.bindings)if(b.tint){
            const auto& t=*b.tint;
            check(t.slot>0&&t.slot<originalMaterials,"material tint requires an original material slot");
            check(rich.has_value()&&!motion.hierarchy.nodes().empty()&&motion.hierarchy.matchesRange(t.instance,t.offset,t.count),
                  "material tint requires the exact rendered occurrence range");
            check(!properties.writesOpacity(t.slot)&&!properties.writesUniform(t.slot)&&!scene.hasLifecycleSlot(t.instance),
                  "material tint conflicts with opacity, shader uniform binding, or model lifecycle");
            materialTints.prepare(rich->scene,t.instance,t.slot,t.offset,t.count);
        }
        if(m.contains("lifecycleModels"))for(const auto& row:m.at("lifecycleModels")){
            const auto name=id(row.at("id"));
            check(motion.hierarchy.matchesRange(name,grip_detail::index(row.at("triangleOffset")),grip_detail::index(row.at("triangleCount"))),"model lifetime range differs from hierarchy");
            check(!motion.hierarchy.isParent(name)&&!properties.writes(name)&&!scene.conflictsWithAttachmentWriter(name),"model lifetime conflicts with dependent scene binding");
            check(std::any_of(cfg.bindings.begin(),cfg.bindings.end(),[&](const auto& b){return b.mount&&b.instance==name;}),"model lifetime missing declaration");
        }
        for(const auto& b:cfg.bindings)if(!b.propertyClip.empty())
            check(properties.contains(b.propertyClip),"unknown bound property clip");
    }
    void mountBehavior(const std::string& verified,const std::vector<DomiroBehaviorTrustedBytecode>& paired,bool mixedRequired,
                       const package_verification::BehaviorComponent* component){
        const auto request=Json::parse(verified);
        loadScriptTextScopes(request.at("behaviors"),scriptTextScopes);
        loadProjectionScopes(request.at("behaviors"),projectionScopes);
        const auto api=scriptSceneApi();
        SceneBehavior::PublishValidator publish;
        if(scriptPublish)publish=[this](std::string_view program,std::string_view type,const Json& data){
            return host&&host->can_publish_program(program,type,data);
        };
        behavior=std::make_unique<SceneBehavior>(verified,paired,mixedRequired,&api,isolateScriptFault,
                                                 behaviorRunId.c_str(),std::move(publish),component);
        behavior->setInputPump([this](SceneBehavior& owner){pumpBehaviorInput(owner);});
        check(!hasLifecycle()||behavior->supportsLifecycle(),"behavior runtime lacks authenticated lifecycle support");
        for(const auto& binding:request.at("behaviors")){
            const auto id=binding.at("model").get<std::string>();
            auto occurrence=behavior->occurrence(id);
            if(behavior->isCurrent(occurrence))eventOccurrences.emplace(id,std::move(occurrence));
            const auto caps=binding.find("capabilities");
            if(caps==binding.end())continue;
            addFrameworkRoutes(id,*caps,frameworkEventModels);
            for(const auto& type:caps->at("events")){
                const auto& name=type.get_ref<const std::string&>();
                check(!isLocalBehaviorType(name)&&!domiro::behavior::reservedFrameworkEventType(name),
                      "internal event cannot be a public subscription");
                eventModels[name].push_back(id);
            }
            if(auto selectors=caps->find("localEvents");selectors!=caps->end())
                for(const auto& selector:*selectors){
                    const auto p=selector.at("panel").get<std::string>();
                    const auto n=selector.at("node").get<std::string>();
                    const auto t=selector.at("type").get<std::string>();
                    validateLocalBehaviorRoute(p,n,t);
                    localEventModels[{p,n,t}].push_back(id);
                }
        }
        startMotionClock();
    }
    static bool isLocalBehaviorType(std::string_view type)noexcept{
        return type=="entry.change"||type=="entry.submit"||type=="button.press"||type=="pointer";
    }
    void dispatchLocalBehaviorEvent(std::string_view p,std::string_view n,std::string_view type,const Json& data){
        const auto key=std::tie(p,n,type);
        const auto it=localEventModels.find(key);
        const auto native=nativeEvents.localRoutes.find(key);
        if(it==localEventModels.end()&&native==nativeEvents.localRoutes.end())return;
        Json projected{{"panel",p},{"node",n}};
        if(type=="entry.submit"&&data.contains("reverse"))projected["reverse"]=data.at("reverse");
        if(type=="pointer")for(auto key:{"phase","x","y","dx","dy"})projected[key]=data.at(key);
        std::lock_guard lock(eventMutex);
        if(it!=localEventModels.end())for(const auto& id:it->second){
            if(events.size()>=DOMIRO_JS_MESSAGE_LIMIT)break;
            if(auto current=eventOccurrences.find(id);current!=eventOccurrences.end())
                events.push_back({current->second,std::get<2>(it->first),projected});
        }
        if(native!=nativeEvents.localRoutes.end())offerNativeEvents(native->second,type,projected);
    }
    std::optional<std::string> readLocalBehaviorText(std::string_view p,std::string_view n){
        const auto it=popups.find(std::string(p));
        if(it==popups.end())return std::nullopt;
        auto value=it->second->read_node_text(n);
        if(value&&(value->size()>DOMIRO_JS_TEXT_LIMIT||value->find('\0')!=std::string::npos))return std::nullopt;
        return value;
    }
    bool writeLocalBehaviorText(std::string_view p,std::string_view n,std::string_view value){
        const auto it=popups.find(std::string(p));
        return it!=popups.end()&&value.size()<=DOMIRO_JS_TEXT_LIMIT&&value.find('\0')==std::string_view::npos
            &&it->second->write_node_text(n,value);
    }
    std::optional<panel::TextMatch> findLocalBehaviorText(std::string_view p,std::string_view scope,
            std::string_view query,std::optional<panel::TextMatch> anchor,bool reverse){
        const auto it=popups.find(std::string(p));
        if(it==popups.end()||query.empty()||query.size()>DOMIRO_JS_TEXT_LIMIT||query.find('\0')!=query.npos)
            return std::nullopt;
        const auto& view=*it->second;
        if(!view.contains_node(scope,scope)||(anchor&&!view.contains_node(scope,anchor->node)))return std::nullopt;
        return view.find_text(scope,query,anchor,reverse);
    }
    bool selectLocalBehaviorText(std::string_view p,std::string_view scope,const panel::TextMatch& match){
        const auto it=popups.find(std::string(p));
        return it!=popups.end()&&it->second->contains_node(scope,match.node)&&it->second->select_text(match);
    }
    bool clearLocalBehaviorTextSelection(std::string_view p,std::string_view scope,const panel::TextMatch& match){
        const auto it=popups.find(std::string(p));
        return it!=popups.end()&&it->second->contains_node(scope,match.node)&&it->second->clear_text_selection(match);
    }
    bool scrollLocalBehaviorToNode(std::string_view p,std::string_view scope,const panel::TextMatch* match){
        const auto it=popups.find(std::string(p));
        if(it==popups.end())return false;
        const auto node=match?std::string_view(match->node):scope;
        if(!it->second->contains_node(scope,node))return false;
        return match?it->second->scroll_to_text(*match):it->second->scroll_to_node(scope);
    }
#include "live_projection.inc"
#include "live_script_properties.inc"
#include "live_framework_events.inc"
    std::function<void(std::string_view,const Json&)> audioPhase;
    std::function<void(const Camera*)> audioView;
    void observeBehaviorEvents(HostOptions& opts){
        opts.expectedManifest=manifestSnapshot;
        // The desktop can draw frames before the serving thread has opened
        // its action and publication queues. Don't lose a one-shot first tick.
        if(hasMotion())opts.onReady=[this,registered=std::move(opts.onReady)]{
            if(registered)registered();
            behaviorReady.store(true,std::memory_order_release);
        };
        if(!frameworkEventModels.empty()||!nativeEvents.frameworkRoutes.empty()){
            opts.onFrameworkEvent=[this](std::string_view type,const Json& data){dispatchFrameworkBehaviorEvent(type,data);};
            opts.onClientMessage=[this](std::string_view type,const Json& data){return dispatchFrameworkBehaviorEvent("message."+std::string(type),data);};
            if(hasConnectionListener)opts.onClientConnection=[this](const Json& state){dispatchFrameworkBehaviorEvent("connection.changed",state);};
        }
        if(audioPhase)opts.onFrameworkEvent=[this,next=std::move(opts.onFrameworkEvent)](std::string_view type,const Json& data){
            if(next)next(type,data);
            if(type.substr(0,7)=="action.")audioPhase(type,data);
        };
        if(eventModels.empty()&&nativeEvents.publicRoutes.empty())return;
        opts.onPublicEvent=[this](const std::string& type,const Json& payload){
            if(!validEventPayload(payload))return;
            std::lock_guard<std::mutex> guard(eventMutex);
            if(const auto route=nativeEvents.publicRoutes.find(type);route!=nativeEvents.publicRoutes.end())
                offerNativeEvents(route->second,type,payload);
            if(const auto route=eventModels.find(type);route!=eventModels.end())for(const auto& id:route->second){
                if(events.size()>=DOMIRO_JS_MESSAGE_LIMIT)break;
                if(auto it=eventOccurrences.find(id);it!=eventOccurrences.end())events.push_back({it->second,type,payload});
            }
        };
    }
    template<class Wake> void observeClipRequests(HostOptions& opts,Wake wake){
        opts.queryPlayback=[this](std::string_view instance,std::string_view clip)->std::optional<domiro::PlaybackProgress>{
            const auto p=scene.queryClip(instance,clip);
            if(!p)return std::nullopt;
            return domiro::PlaybackProgress{p->seconds,p->duration,p->rate,p->paused,p->loop};
        };
        opts.onClipStart=[this,wake](std::uint64_t ticket,const std::string& instance,const std::string& clip,const std::string& marker){
            bool notify;
            { std::lock_guard<std::mutex> lock(inboxMutex);
              if(inbox.size()>=256||clipRequests.size()>=256)return false;
              auto req=std::make_shared<ClipStart>(ticket,instance,clip,marker);
              clipRequests.emplace(ticket,req);notify=inbox.empty();inbox.emplace_back(std::move(req)); }
            if(notify)wake();
            return true;
        };
        opts.onPlaybackStart=[this,wake](std::uint64_t ticket,const std::string& action,const std::string& marker){
            auto it=playbackMarkers.find({action,marker});
            if(it==playbackMarkers.end())return false;
            bool notify;
            {std::lock_guard<std::mutex> lock(inboxMutex);
             if(inbox.size()>=256)return false;
             notify=inbox.empty();inbox.emplace_back(PlaybackCommand{it->second,ticket});}
            if(notify)wake();
            return true;
        };
        opts.onClipCancel=[this,wake](std::uint64_t ticket){
            {std::lock_guard<std::mutex> lock(inboxMutex);
             if(auto it=clipRequests.find(ticket);it!=clipRequests.end())it->second->cancelled=true;}
            wake();
        };
    }
    bool finishClip(const ClipRequest& req,bool success){
        {std::lock_guard<std::mutex> lock(inboxMutex);clipRequests.erase(req->ticket);}
        return host&&!req->cancelled&&host->complete_clip_marker(req->ticket,success);
    }
    void resolvePlayback(std::uint64_t ticket,Host::PlaybackEnd end) {
        if(ticket&&host)host->complete_playback(ticket,end);
    }
    void closeAnimation(const std::string& id,Host::PlaybackEnd end) {
        auto it=animationRuns.find(id);
        if(it==animationRuns.end())return;
        const auto natural=end==Host::PlaybackEnd::completed;
        resolvePlayback(it->second.ticket,end);
        dispatchFrameworkBehaviorEvent(natural?"animation.completed":"animation.interrupted",
                                       {{"instance",id},{"clip",it->second.clip}});
        animationRuns.erase(it);
    }
    void beginAnimation(const std::string& id,const std::string& clip,bool loop,Clock::time_point now,std::uint64_t ticket=0) {
        scene.play(id,clip,loop,now);
        animationRuns.emplace(id,PlaybackRun{clip,ticket});
        dispatchFrameworkBehaviorEvent("animation.started",{{"instance",id},{"clip",clip}});
    }
    void replaceClip(const std::string& id){
        closeAnimation(id,Host::PlaybackEnd::interrupted);
        if(auto it=clipWaits.find(id);it!=clipWaits.end()){
            const auto req=it->second.request;
            {std::lock_guard<std::mutex> lock(inboxMutex);clipRequests.erase(req->ticket);}
            resolvePlayback(req->ticket,Host::PlaybackEnd::interrupted);
            clipWaits.erase(it);
        }
    }
    void pollWeb(){
        if(!web)return;
        pendingWebFrame|=web->consume(rich->canvas,webFrames,[this](const std::string& page,Json&& fields){
            dispatchWebMessage(page,std::move(fields));
        });
    }
    std::unique_ptr<CanvasItemRenderer> canvasRenderer;
    std::vector<CanvasItemDraw> cameraPostDraws(const Surface& surface) const {
        const auto it=postByCamera.find(currentCamera(surface));
        if(it==postByCamera.end())return {};
        auto draw=canvas_scene::snapshot(rich->canvas.quads[it->second],rich->scene.shader_globals);
        draw.transform={1,0,0,1,0,0};
        draw.clip.reset();
        draw.projection={};
        return {std::move(draw)};
    }
    std::vector<CanvasItemDraw> canvasDraws() {
        std::vector<CanvasItemDraw> out;
        if(rich) {
            const auto& quads=rich->canvas.quads;
            if(web)for(auto slot:spatialSlots){
                const auto index=quads.size()+slot;
                auto link=std::find_if(inputComponents.begin(),inputComponents.end(),
                    [index](const auto& c){return c.canvasIndex==index;});
                const bool shown=link==inputComponents.end()||(link->rect[2]&&link->rect[3]);
                web->visibility(index,shown);
                if(!shown)webFrames[slot].reset();
            }
            if(quads.empty()) return out;
            std::array<const InputComponent*,64> links{};
            check(quads.size()<=links.size(),"too many canvas items");
            std::size_t visible=quads.size();
            for(const auto& c:inputComponents) if(c.canvasIndex<quads.size()) {
                links[c.canvasIndex]=&c;
                if(!c.rect[2] || !c.rect[3]) --visible;
            }
            out.reserve(visible);
            for(std::size_t i=0;i<quads.size();++i) {
                if(reservedPost.count(i))continue;
                const auto* c=links[i];
                const bool shown=!c||(c->rect[2]&&c->rect[3]);
                if(web){
                    web->visibility(i,shown);
                    if(!shown)rich->canvas.quads[i].frame.reset();
                    if(web->linked(i)&&!quads[i].frame)continue;
                }
                if(!shown)continue;
                out.push_back(canvas_scene::snapshot(quads[i],rich->scene.shader_globals));
                if(c) {
                    auto& draw=out.back();
                    const auto& [x,y,w,h]=c->rect;
                    draw.transform[4]=float(x);
                    draw.transform[5]=float(y);
                    // Bound components clip even authored vertex displacement.
                    draw.clip=CanvasRect{x,y,w,h};
                }
            }
        }
        return out;
    }
    void invalidateCanvasPanel(const std::string& name) {
#ifdef _WIN32
        if(const auto it=popups.find(name);it!=popups.end()&&it->second->visible())
            panel::invalidate_canvas_nodes(*it->second);
#else
        (void)name;
#endif
    }
    bool canvasActive() const {
        if(!rich) return false;
        for(const auto& q:rich->canvas.quads) if(q.draw.program->uses_time) return true;
        for(const auto& n:rich->canvas.nodes) if(n.draw.program->uses_time) {
            if(const auto it=popups.find(n.panel);it!=popups.end()&&it->second->visible()) return true;
        }
        return false;
    }
    bool active()const{return pendingPresentationFrame||pendingWebFrame||properties.active()||!clipWaits.empty()||hasMotion()||scene.active()||canvasActive()||shaderTimeActive||
        (rich&&!rich->scene.particles.empty()&&particlePlayback.active(rich->scene));}
    void retirePlaybackRequests(){
        for(auto it=propertyRuns.begin();it!=propertyRuns.end();){
            const auto current=it++;
            if(current->second&&(!host||!host->presentation_ticket_current(current->second))){
                pendingPresentationFrame=true;
                properties.stop(current->first);
            }
        }
        for(auto it=animationRuns.begin();it!=animationRuns.end();){
            const auto current=it++;
            if(current->second.ticket&&(!host||!host->presentation_ticket_current(current->second.ticket))){
                scene.stopClip(current->first);
                closeAnimation(current->first,Host::PlaybackEnd::interrupted);
            }
        }
    }
    bool update(){
        const auto now=Clock::now();
        retirePlaybackRequests();
        for(auto it=clipWaits.begin();it!=clipWaits.end();){
            const auto& req=it->second.request;
            if(req->cancelled||(hasLifecycle()&&(!host||!host->presentation_ticket_current(req->ticket)))){
                scene.stopClip(it->first);closeAnimation(it->first,Host::PlaybackEnd::interrupted);
                finishClip(req,false);it=clipWaits.erase(it);
            }else{
                // Read the same clock as the pose before the final sample clears the active clip.
                it->second.sampleTime=scene.playbackTime(req->instance,req->clip,now);
                ++it;
            }
        }
        std::vector<std::string_view> failed;
        if(hasMotion())scene.observeStaticGrabs([this](const std::string& id,const auto& delta){
            const auto p=motion.observeGrab(id,delta.x,delta.y,delta.z);
            if(behavior)check(behavior->observeGrabPosition(id,p),"cannot sample grabbed position in JS");
            if(nativeMotion)check(nativeMotion->observeGrabPosition(id,p),"cannot sample grabbed position in native module");
        });
        bool dirty=scene.update(now,clipWaits.empty()&&animationRuns.empty()?nullptr:&failed);
        dirty|=std::exchange(pendingPresentationFrame,false);
        if(shaderTimeActive||canvasActive()){
            const float t=static_cast<float>(std::fmod(std::chrono::duration<double>(now-shaderEpoch).count(),3600.0));
            rich->scene.shader_time=t;
            dirty|=shaderTimeActive;
        }
        if(rich) {
            for(const auto& q:rich->canvas.quads) dirty|=q.draw.program->uses_time;
            for(const auto& n:rich->canvas.nodes) if(n.draw.program->uses_time) invalidateCanvasPanel(n.panel);
        }
        for(auto it=clipWaits.begin();it!=clipWaits.end();){
            if(!it->second.sampleTime||std::find(failed.begin(),failed.end(),it->first)!=failed.end()){
                scene.stopClip(it->first);finishClip(it->second.request,false);it=clipWaits.erase(it);continue;
            }
            auto& wait=it->second;const auto hits=wait.cursor.advance(*wait.sampleTime);
            const auto end=hits.names.begin()+hits.count;
            if(std::find(hits.names.begin(),end,wait.request->marker)!=end){
                if(!finishClip(wait.request,true)){
                    scene.stopClip(it->first);closeAnimation(it->first,Host::PlaybackEnd::interrupted);
                }
                it=clipWaits.erase(it);
            }
            else if(*wait.sampleTime>=wait.duration){
                // A silent seek may skip the awaited marker. Ending the clip must not synthesize it.
                finishClip(wait.request,false);it=clipWaits.erase(it);
            }else ++it;
        }
        for(auto it=animationRuns.begin();it!=animationRuns.end();){
            const auto current=it++;
            if(std::find(failed.begin(),failed.end(),current->first)!=failed.end()){
                scene.stopClip(current->first);
                closeAnimation(current->first,Host::PlaybackEnd::failed);
            }else if(!scene.playbackTime(current->first,current->second.clip,now)){
                closeAnimation(current->first,Host::PlaybackEnd::completed);
            }
        }
        const auto elapsed=behaviorReady.load(std::memory_order_acquire)
            ?std::chrono::duration<double>(now-lastBehavior).count():0.0;
        lastBehavior=now;
        if(behavior){
            dirty|=mixed?mixed->advance(elapsed):behavior->advance(elapsed);
            for(const auto& publication:behavior->takePublications())if(host&&behavior->isCurrent(publication))
                host->publish_program(publication.model,publication.type,publication.data);
            for(const auto& e:behavior->takeEffects())if(host&&behavior->isCurrent(e))
                host->enqueue_behavior_action(e.model,e.action,e.args,scene.hasLifecycleSlot(e.model)?host->model_generation(e.model):std::nullopt);
        }
        if(nativeMotion&&!mixed)dirty|=nativeMotion->advance(elapsed);
        if(nativeMotion){
            for(const auto& e:nativeMotion->takePublications())if(host&&nativeMotion->isCurrent(e))
                host->publish_native_frame(e.model,e.type,e.data);
            for(const auto& e:nativeMotion->takeEffects())if(host&&nativeMotion->isCurrent(e))
                host->enqueue_native_frame_action(e.model,e.action,e.args,scene.hasLifecycleSlot(e.model)?host->model_generation(e.model):std::nullopt);
        }
        check(!scriptCommitFailed,"prevalidated script property commit failed");
        const bool propertyDirty=properties.advance(now,scene,rich?&*rich:nullptr,[&](const std::string& id,const std::string& node,const panel::PanelTransform& transform,bool activity){
            const auto found=popups.find(id);
            if(found==popups.end())return;
            applyPanelTransform(node,*found->second,transform,activity);
        });
        scene.sampleChainMotion();
        if(rich&&!rich->scene.particles.empty())dirty|=particlePlayback.update(rich->scene,now);
        const bool webDirty=std::exchange(pendingWebFrame,false);
        webOnlyFrame=webDirty&&!dirty&&!propertyDirty;
        dirty|=webDirty;
        cameraOnlyFrame=!dirty&&properties.cameraOnly();
        dirty|=propertyDirty;
        if(dirty&&hasMotion())compose();
        if(particleSources.enabled())particleSources.sample(rich->scene,scene,now,hasMotion()?&motion:nullptr);
        if(audioView)audioView(currentCamera(primary));
        return dirty;
    }
    const Camera* currentCamera(const Surface& s)const{const auto* c=views.active(s.viewport);return c?c:rich?&rich->camera:restCamera?&*restCamera:nullptr;}
    bool pointerView(const Surface& s,bool press,int w,int h,double x,double y,
                     std::optional<std::size_t> rasterOwner=std::nullopt){
        if(!scene.hasGrabs()||w<=0||h<=0)return false;
        CameraView view(*currentCamera(s),{w,h});
        if(!press)return scene.pointerMove(view,x,y);
        return scene.pointerPress(view,x,y,renderGeometry(),rasterOwner,rich?&rich->scene:nullptr);
    }
    // Windows supplies the last successfully presented camera and geometry,
    // not the current simulation pose. The interactive state remains UI-owned.
    bool pointerPresented(const Camera* camera,int w,int h,double x,double y,
                          const std::vector<Triangle>* pressGeometry,
                          std::optional<std::size_t> rasterOwner=std::nullopt){
        if(!scene.hasGrabs()||!camera||w<=0||h<=0)return false;
        const CameraView view(*camera,{w,h});
        return pressGeometry?scene.pointerPress(view,x,y,*pressGeometry,rasterOwner,rich?&rich->scene:nullptr)
                            :scene.pointerMove(view,x,y);
    }
    const std::vector<Triangle>& renderGeometry()const{return hasMotion()?motion.geometry(scene.triangles()):scene.triangles();}
    void syncRichGeometry(){
        scene.syncDeformedPositions(rich->scene);
        if(hasMotion()){
            const auto& triangles=renderGeometry();
            for(std::size_t i=0;i<triangles.size();++i)for(std::size_t j=0;j<3;++j)
                rich->scene.triangles[i].vertices[j].position=triangles[i][j];
            motion.composeShaderFrames(rich->scene);
        }
    }
    void gripPressed(){
        if(!gripEvents||!host||announcedGrip)return;
        if(auto owner=scene.capturedInstance()){announcedGrip=owner;host->publish_grab(*owner,"pressed");}
    }
    void closeGripFact(bool cancelled){
        const auto owner=std::exchange(announcedGrip,std::nullopt);
        if(owner&&host)host->publish_grab(*owner,cancelled?"cancelled":"released");
    }
    bool endGrip(bool cancelled){
        const bool changed=cancelled?scene.pointerCancel():scene.pointerRelease();
        closeGripFact(cancelled);
        return changed;
    }
    // Distinct cameras need independent temporal and residency histories.
    std::unique_ptr<RenderSession>& sessionFor(const Surface& s){
        return (!renderOptions.temporal_aa&&!textureResidency)||s.id==primary.id ? gpuSession : temporalPeers[s.id];
    }
    bool temporalPending(const Surface& s)const{
        if(!renderOptions.temporal_aa&&!textureResidency)return false;
        if(s.id==primary.id)return gpuSession&&gpuSession->temporal_pending();
        const auto it=temporalPeers.find(s.id);
        return it!=temporalPeers.end()&&it->second&&it->second->temporal_pending();
    }
    Frame draw(int w,int h,bool gpu=true){return drawView(primary,w,h,gpu);}
    Frame drawView(const Surface& s,int w,int h,bool gpu=true,bool final=false,RenderDevice* actual=nullptr,
                   std::optional<RenderRect> patch={}){
        const auto* c=currentCamera(s);
        const auto& triangles=renderGeometry();
        if(rich){
            syncRichGeometry();
            viewportLayers.post=cameraPostDraws(s);
            for(auto& pass:viewportLayers.post)pass.size={float(w),float(h)};
            if(s.id==primary.id)viewportLayers.hud=canvasDraws();
            else viewportLayers.hud.clear();
            viewportLayers.time=final?0:rich->scene.shader_time;
            renderOptions.viewport_layers=&viewportLayers;
            renderOptions.web_texture_frames=&webFrames;
            auto& session=sessionFor(s);
            if(!session) session=std::make_unique<RenderSession>(rich->scene,renderOptions);
            auto frame=final?session->render_final(w,h,*c):
                       patch?session->render_patch(w,h,*c,*patch):session->render(w,h,*c);
            if(actual)*actual=session->device();
            return frame;
        }
        if(gpu){
            auto& flat=c?cameraFlat:fittedFlat;
            if(!flat.session||flat.source!=&triangles){
                flat.session=std::make_unique<RenderSession>(triangles,renderOptions,!c);
                flat.source=&triangles;
            }
            const auto camera=c?*c:Camera{};
            auto frame=final?flat.session->render_final(w,h,camera):flat.session->render(w,h,camera);
            if(actual)*actual=flat.session->device();
            return frame;
        }
        return c?render(triangles,w,h,*c):render(triangles,w,h);
    }
    // The serving thread retains no complete invocation. One wake drains the FIFO.
    bool projectUpdate(const std::string& tool,const std::string& marker,const std::string& execution,const Json& args){
        std::optional<Projected> projected;
        const auto key=std::pair{tool,marker};
        if(auto it=bindings.find(key);it!=bindings.end()){
            if(auto cmd=it->second.project(args))projected=PanelCommand{it->second.panel,std::move(*cmd)};
        }else if(auto it=poseBindings.find(key);it!=poseBindings.end()){
            if(auto cmd=it->second.project(args))projected=PoseCommand{execution,std::move(*cmd)};
        }else if(auto it=markers.find(key);it!=markers.end()){
            projected=MarkerCommand{it->second};
        }
        if(!projected)return false;
        std::lock_guard<std::mutex> guard(inboxMutex);if(inbox.size()>=256)return false;
        const bool wake=inbox.empty();inbox.emplace_back(std::move(*projected),hasLifecycle()?execution:std::string{});return wake;
    }
    bool drainUpdates(){
        decltype(inbox) work;{std::lock_guard<std::mutex> guard(inboxMutex);work.swap(inbox);}
        retirePlaybackRequests();
        bool dirty=false;
        for(auto& queued:work){
            if(!queued.execution.empty()&&(!host||!host->presentation_current(queued.execution)))continue;
            auto& cmd=queued.item;
            if(auto* row=std::get_if<PanelCommand>(&cmd))
                apply_panel_update(popups,row->first,std::move(row->second),[this](const std::string& id){return mountPopup(id);});
            else if(auto* req=std::get_if<ClipRequest>(&cmd)){
                const auto& r=**req;
                if(r.cancelled||!host||!host->presentation_ticket_current(r.ticket)||!scene.mounted(r.instance)){finishClip(*req,false);continue;}
                const auto now=Clock::now();
                animation::ClipMarkerCursor cursor(scene.markedClip(r.instance,r.clip,r.marker),r.clip);
                replaceClip(r.instance);
                clipWaits.emplace(r.instance,ClipWait{*req,std::move(cursor),std::nullopt,*scene.commonClipDuration(r.instance,r.clip)});
                beginAnimation(r.instance,r.clip,false,now);dirty=true;
            }
            else if(auto* request=std::get_if<PlaybackCommand>(&cmd)){
                if(!host||!host->presentation_ticket_current(request->ticket))continue;
                const auto& binding=*request->binding;
                if(!binding.instance.empty()&&!scene.mounted(binding.instance)){
                    resolvePlayback(request->ticket,Host::PlaybackEnd::failed);continue;
                }
                activate(binding,request->ticket);
                // Starting a property clip arms the clock. No values have been
                // sampled yet, so only the first sample can invalidate a view.
                dirty|=binding.propertyClip.empty();
            }
            else if(auto* marker=std::get_if<MarkerCommand>(&cmd)){
                const auto& binding=*marker->binding;
                if(binding.mount){dirty|=setMounted(binding.instance,*binding.mount);continue;}
                if(!binding.instance.empty()&&!scene.mounted(binding.instance))continue;
                applyMarker(binding);
            }
            else{
                // A valid argument triple may still be unreachable for this rig.
                // applyControl validates all occurrences before publishing the frame.
                const auto& pose=std::get<PoseCommand>(cmd);
                try{dirty|=scene.applyControl(pose.value);}
                catch(const std::invalid_argument&){if(host)host->reject_presentation(pose.execution,PresentationRejection::pose_rejected);}
            }
        }
        if(dirty&&hasMotion())compose();
        return dirty;
    }
    bool setMounted(const std::string& name,bool mounted){
        if(!host||scene.mounted(name)==mounted)return false;
        if(mounted){
            if(nativeMotion&&!nativeMotion->canReactivateModel(name))return false;
            if(behavior&&!behavior->reactivateModel(name))return false;
            if(nativeMotion&&!nativeMotion->reactivateModel(name)){
                if(behavior)check(behavior->deactivateModel(name),"cannot roll back script occurrence");
                return false;
            }
            check(scene.reactivate(name),"cannot restore reserved occurrence");
            check(host->set_model_mounted(name,true),"cannot restore action ownership");
            if(behavior){std::lock_guard lock(eventMutex);eventOccurrences[name]=behavior->occurrence(name);}
            if(nativeMotion)refreshNativeEventOccurrence(name);
        }else{
            check(host->set_model_mounted(name,false),"cannot retire action ownership");
            if(nativeMotion){std::lock_guard lock(eventMutex);nativeEventOccurrences.erase(name);}
            if(behavior){
                {std::lock_guard lock(eventMutex);eventOccurrences.erase(name);}
                check(behavior->deactivateModel(name),"cannot retire script occurrence");
            }
            if(nativeMotion)check(nativeMotion->deactivateModel(name),"cannot retire native occurrence");
            scriptTextMatches.erase(name);
            nativeTextMatches.erase(name);
            if(scene.capturedInstance()==std::optional<std::string_view>{name}){
                if(releaseSceneCapture)releaseSceneCapture();
                closeGripFact(true);
            }
            replaceClip(name);check(scene.deactivate(name),"cannot retire scene occurrence");
        }
        return true;
    }
    void mountEmbeddedPanels(){for(const auto& p:embeddedPanels)showBehaviorPanel(p.first,true);}
    static void applyPanelTransform(const std::string& node,panel::Popup& popup,
                                    const panel::PanelTransform& value,bool activity){
        if(node.empty())popup.apply_transform(value,activity);
        else popup.apply_node_transform(node,value,activity);
    }
    std::unique_ptr<panel::Popup> mountPopup(const std::string& name){
        panel::Emit emit=[](std::string_view){};
        const auto initial=[&](std::unique_ptr<panel::Popup> result){
            result->set_user_dismissed([this,name]{
                dispatchFrameworkBehaviorEvent("panel.hidden",Json{{"panel",name}});
            });
            result->set_local_handler([this,name](const panel::LocalControlEvent& event){
                const auto type=event.signal==panel::LocalControlSignal::Changed?"entry.change":
                    event.signal==panel::LocalControlSignal::Submitted?"entry.submit":"button.press";
                Json data=Json::object();
                if(event.signal==panel::LocalControlSignal::Submitted)data["reverse"]=event.reverse;
                dispatchLocalBehaviorEvent(name,event.target,type,data);
            });
            const auto& nodes=panels.at(name)->nodes;
            if(std::any_of(nodes.begin(),nodes.end(),[](const auto& node){return node.local_pointer;}))
                result->set_pointer_sink([this,name](const panel::LocalPointer& event){
                    const auto phase=event.phase==panel::PointerPhase::Press?"press":
                        event.phase==panel::PointerPhase::Move?"move":
                        event.phase==panel::PointerPhase::Release?"release":"cancel";
                    dispatchLocalBehaviorEvent(name,event.node,"pointer",Json{{"phase",phase},
                        {"x",event.x},{"y",event.y},{"dx",event.dx},{"dy",event.dy}});
                });
            properties.mountPanel(name,[&](const std::string& node,const panel::PanelTransform& value,bool activity){
                applyPanelTransform(node,*result,value,activity);
            });
#ifdef _WIN32
            if(rich&&std::any_of(rich->canvas.nodes.begin(),rich->canvas.nodes.end(),[&](const auto& n){return n.panel==name;})) {
                panel::set_canvas_node_painter(*result,[this,name](const panel::CanvasNodePaint& paint)->std::optional<Frame>{
                    const auto& nodes=rich->canvas.nodes;
                    const auto found=std::find_if(nodes.begin(),nodes.end(),[&](const auto& n){return n.panel==name&&n.node==paint.id;});
                    if(found==nodes.end()) return std::nullopt;
                    if(!canvasRenderer) {
                        auto canvasOptions=renderOptions;
                        canvasOptions.backend=RenderBackend::Vulkan;
                        canvasRenderer=std::make_unique<CanvasItemRenderer>(canvasOptions);
                    }
                    auto draw=canvas_scene::snapshot(found->draw,rich->scene.shader_globals);
                    if(!found->explicit_color) draw.color=paint.fill;
                    draw.size={float(paint.box.width),float(paint.box.height)};
                    draw.transform[4]=float(paint.box.x);
                    draw.transform[5]=float(paint.box.y);
                    draw.clip=paint.dirty;
                    return canvasRenderer->draw({paint.panel_width,paint.panel_height,paint.dirty,rich->scene.shader_time,{std::move(draw)}});
                });
            }
#endif
            return result;
        };
        if(auto it=embeddedPanels.find(name);it!=embeddedPanels.end()){
            check(bool(mountEmbedded),"no embedded overlay host is available");
            return initial(mountEmbedded(name,it->second,panels.at(name),std::move(emit)));
        }
        if(const auto it=regularPanels.find(name);it!=regularPanels.end())
            return initial(panel::mount_anchored(anchorHost,it->second,name,panels.at(name),std::move(emit)));
        const auto sizeIt=panelSizes.find(name);
        const auto size=sizeIt==panelSizes.end()?std::make_pair(480,220):sizeIt->second;
        return initial(panel::mount_popup(name,panels.at(name),std::move(emit),size.first,size.second,borderlessPanels.count(name)!=0));
    }
    panel::Popup& popup(const std::string& name){
        auto found=popups.find(name);if(found!=popups.end())return *found->second;
        return *popups.emplace(name,mountPopup(name)).first->second;
    }
    void activate(const Binding& b,std::uint64_t ticket=0){
        if(!b.update.is_null()||!b.pose.is_null())return;
        if(b.tint){const auto& t=*b.tint;pendingPresentationFrame|=materialTints.apply(rich->scene,t.instance,t.slot,t.rgb);return;}
        if(!b.propertyClip.empty()){
            properties.play(b.propertyClip,b.loop,Clock::now());
            propertyRuns.emplace(b.propertyClip,ticket);
            dispatchFrameworkBehaviorEvent("property.started",{{"clip",b.propertyClip}});
            return;
        }
        if(!b.camera.empty()){views.activate(b.viewport,b.camera);return;}
        if(b.transport!=ClipTransport::None){
            const auto now=Clock::now();
            if(b.transport==ClipTransport::Pause)pendingPresentationFrame|=scene.pauseClip(b.instance,b.clip,now);
            else if(b.transport==ClipTransport::Resume)scene.resumeClip(b.instance,b.clip,now);
            else if(b.transport==ClipTransport::Rate)scene.setClipRate(b.instance,b.clip,b.transportValue,now);
            else if(scene.seekClip(b.instance,b.clip,b.transportValue,now)){
                if(auto it=clipWaits.find(b.instance);it!=clipWaits.end()&&it->second.request->clip==b.clip)
                    it->second.cursor.seek(b.transportValue);
                if(auto it=animationRuns.find(b.instance);it!=animationRuns.end()&&it->second.clip==b.clip)
                    closeAnimation(b.instance,Host::PlaybackEnd::interrupted);
                pendingPresentationFrame=true;
            }
            return;
        }
        if(!b.instance.empty()){replaceClip(b.instance);beginAnimation(b.instance,b.clip,b.loop,Clock::now(),ticket);return;}
        showBehaviorPanel(b.panel,b.visible);
    }
};
}
