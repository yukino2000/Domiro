// SPDX-License-Identifier: MIT
#include "presentation.hpp"
#include "live.hpp"
#include "overlay_admission.hpp"
#include "web_damage.hpp"
#include "gtk_web_input.hpp"
#include <glib.h>
#include "linux_window_backend.hpp"
#include <cstdlib>
#include <mutex>
#include <thread>

namespace domiro::player {

namespace {

// Native regions use logical cells. A mixed DPI cell passes through rather than
// widening input into a transparent or ungranted device pixel.
std::vector<desktop::Rect> overlay_input(std::span<const std::uint8_t> mask, int pixel_width,
                                         int pixel_height, int scale) {
    if(mask.empty())return {};
    constexpr std::size_t max_rectangles = 4096;
    std::vector<desktop::Rect> region, row;
    const int width = pixel_width / scale, height = pixel_height / scale;
    std::size_t previous_row = 0;
    for (int y = 0; y < height; ++y) {
        const auto hit = [&](int x) {
            for (int dy = 0; dy < scale; ++dy) {
                const auto* cell = mask.data() +
                                   std::size_t(y * scale + dy) * pixel_width + x * scale;
                for (int dx = 0; dx < scale; ++dx)
                    if (!cell[dx]) return false;
            }
            return true;
        };
        row.clear();
        for (int x = 0; x < width;) {
            if (!hit(x)) { ++x; continue; }
            const int start = x++;
            while (x < width && hit(x)) ++x;
            row.push_back({start, y, x - start, 1});
        }
        if (row.size() == region.size() - previous_row &&
            std::equal(row.begin(), row.end(), region.begin() + previous_row, [](auto a, auto b) {
                return a.x == b.x && a.width == b.width && a.y == b.y + b.height;
            })) {
            for (std::size_t i = previous_row; i < region.size(); ++i) ++region[i].height;
        } else {
            if (region.size() + row.size() > max_rectangles) return {}; // fail open to apps underneath
            previous_row = region.size();
            region.insert(region.end(), row.begin(), row.end());
        }
    }
    return region;
}

bool same_region(const std::vector<desktop::Rect>& a, const std::vector<desktop::Rect>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](auto x, auto y) {
        return x.x == y.x && x.y == y.y && x.width == y.width && x.height == y.height;
    });
}

} // namespace

int present(const std::filesystem::path& manifest,const std::filesystem::path& endpoint,std::string uuid,const Surface& cfg,Live& live){
    using namespace domiro::desktop;
    const auto* session=std::getenv("XDG_SESSION_TYPE");
    const auto* wayland=std::getenv("WAYLAND_DISPLAY");
    const auto* wayland_socket=std::getenv("WAYLAND_SOCKET");
    const std::string_view session_type=session?session:"";
    const auto backend=session_type=="wayland" ||
        (session_type!="x11" && ((wayland&&*wayland)||(wayland_socket&&*wayland_socket))) ? Backend::Wayland : Backend::X11;
    std::string error;
    const char* draw_trace=std::getenv("DOMIRO_TRACE_SURFACE_DRAWS");
    const bool trace_draws=draw_trace&&std::string_view(draw_trace)=="1";
    auto desk=Desktop::connect(backend,error);
    if(!desk)throw std::runtime_error(error);
    struct Window {
        const Surface* config;
        Frame frame{};
        std::vector<Rect> input_region;
        std::size_t sceneRects=0;
        int width=0,height=0,scale=1;
        bool dirty=true;
        bool wanted_visible=true;
        bool detached=false;
        gint64 recover_by=0;
        gint64 next_attempt=0;
        std::string lost_reason;
        std::optional<Camera> camera;
        std::shared_ptr<const std::vector<Triangle>> geometry;
        std::unique_ptr<GtkWebInput> webInput;
        std::shared_ptr<const CanvasRgbaFrame> presentedWeb;
        std::optional<RenderRect> patch;
        std::unique_ptr<desktop::Surface> native;
    };
    std::vector<Window> windows;
    windows.reserve(1+cfg.secondary.size());
    windows.emplace_back(&cfg);
    for(const auto& secondary:cfg.secondary)windows.emplace_back(&secondary);
    auto& primary=windows.front();
    WebProjection projection;
    projection.index(live);
    Window* capture=nullptr;
    bool stopping=false;
    bool started=false;
    guint timer=0;
    guint recovery_wake=0;
    std::mutex surface_mutex;
    std::vector<std::optional<SurfaceDescriptor>> attached(windows.size());
    const auto descriptor=[](const Window& w){
        return SurfaceDescriptor{w.config->id,w.config->layer=="regular"?"window":w.config->layer,w.width,w.height};
    };
    const auto publish_surface=[&](const Window& w,bool mounted){
        const std::lock_guard lock(surface_mutex);
        auto& snapshot=attached.at(&w-windows.data());
        if(mounted)snapshot=descriptor(w);
        else snapshot.reset();
    };
    const auto primary_alive=[&](){
        return (primary.native&&primary.native->open()) ||
            (started&&(primary.detached||(primary.native&&primary.native->recoverable_host_loss())));
    };
    const auto refresh=[](Window& window){
        window.dirty=true;
        window.patch.reset();
        if(window.native&&window.native->visible())window.native->request_frame();
    };
    const auto refresh_scene=[&](){for(auto& window:windows)refresh(window);};
    // Compare against the image in the CPU cache, not the last CEF notification.
    // Multiple paints can be coalesced by GTK before it asks for a draw.
    const auto refresh_web=[&](){
        auto& w=primary;
        if(windows.size()!=1 || !w.presentedWeb || (w.dirty&&!w.patch) ||
           !w.native || !w.native->visible() || !w.geometry || !w.camera ||
           w.width<=0 || w.height<=0 || !live.rich->canvas.quads.empty()){
            refresh_scene();
            return;
        }
        w.patch=projection.damage(live,live.webFrames,*w.geometry,
                                  CameraView(*w.camera,{w.width,w.height}),w.presentedWeb);
        if(!w.patch){refresh(w);return;}
        w.dirty=true;
        const auto r=*w.patch;
        const int s=w.scale,x=r.x/s,y=r.y/s;
        w.native->request_frame({x,y,(r.x+r.width+s-1)/s-x,(r.y+r.height+s-1)/s-y});
    };
    const auto refining=[&](const Window& w){
        return live.textureResidency && w.native && w.native->visible() && live.temporalPending(*w.config);
    };
    std::function<gboolean()> advance=[&]()->gboolean{
        try{
            if(live.update()){
                if(live.webOnlyFrame)refresh_web();
                else if(!live.cameraOnlyFrame)refresh_scene();
                else for(auto& w:windows)if(live.views.cameraChanged(w.config->viewport))refresh(w);
            }
            bool redraw=false;
            for(auto& window:windows)if(refining(window)){refresh(window);redraw=true;}
            if(live.active()||redraw)return G_SOURCE_CONTINUE;
        }catch(const std::exception& e){error=e.what();}
        timer=0;
        return G_SOURCE_REMOVE;
    };
    const auto schedule=[&](){
        if(!stopping&&!timer&&(live.active()||std::any_of(windows.begin(),windows.end(),refining)))
            timer=g_timeout_add(16,+[](gpointer ptr)->gboolean{
                return (*static_cast<std::function<gboolean()>*>(ptr))();
            },&advance);
    };
    // WebPages signals under its mutex. Always enqueue; never re-enter it
    // synchronously, even when visibility changed on the GTK owner thread.
    auto attachedWeb=std::make_shared<bool>(true);
    // Declared after callback storage: every teardown path closes windows while
    // their callbacks and the shared state are still alive.
    const auto shutdown=[&](void*){
        stopping=true;
        *attachedWeb=false;
        if(live.web)live.web->notify({});
        if(timer){g_source_remove(timer);timer=0;}
        if(recovery_wake){g_source_remove(recovery_wake);recovery_wake=0;}
        live.popups.clear();
        live.applyMarker={};
        live.releaseSceneCapture={};
        for(auto it=windows.rbegin();it!=windows.rend();++it)
            if(it->native)it->native->close();
    };
    const std::unique_ptr<void,decltype(shutdown)> cleanup(&windows,shutdown);
    if(live.web)live.web->notify([&,attachedWeb]{
        desk->post([&,attachedWeb]{
            if(!*attachedWeb||stopping)return;
            try{
                live.pollWeb();
                if(live.web->takeCursorChange())
                    for(auto& w:windows)if(w.webInput)w.webInput->publishCursor();
                // The adopted frame must be accounted for before GTK can
                // draw an earlier queued patch against the newer texture.
                if(live.pendingWebFrame){
                    if(live.update()){
                        if(live.webOnlyFrame)refresh_web();
                        else refresh_scene();
                    }
                }
                schedule();
            }catch(const std::exception& e){error=e.what();}
        });
    });

    const auto mount=[&](Window& window)->std::string{
        const auto& spec=*window.config;
        Config surface;
        surface.title=windows.size()==1?"Domiro":"Domiro - "+spec.id;
        surface.width=spec.width;
        surface.height=spec.height;
        surface.transparent=spec.transparent;
        surface.decorated=!spec.borderless;
        surface.resizable=spec.resizable;
        surface.mode=spec.layer=="regular"?Mode::Regular:spec.layer=="overlay"?Mode::Overlay:Mode::Wallpaper;
        surface.extent=spec.monitor?Extent::Monitor:Extent::Fixed;
        surface.hide_on_user_close=&window!=&primary;
        const bool shaped=surface.mode==Mode::Overlay&&!live.overlayPickRanges.empty();
        if(live.scene.hasGrabs()&&surface.mode!=Mode::Wallpaper){
            surface.pointer=[&,w=&window](const PointerEvent& event){
                try{
                    if(event.button!=1||!w->native)return false;
                    const bool press=event.phase==PointerPhase::Press;
                    if(press?capture!=nullptr||stopping:capture!=w)return false;
                    // A web island may receive a press outside the projected
                    // mesh. Do not grant a scene grab there on a web miss.
                    if(press&&w->webInput&&w->config->layer=="overlay"){
                        const auto end=w->input_region.begin()+std::min(w->sceneRects,w->input_region.size());
                        if(std::none_of(w->input_region.begin(),end,[&](const Rect& r){
                            return event.x>=r.x&&event.x<r.x+r.width&&event.y>=r.y&&event.y<r.y+r.height;
                        }))return false;
                    }
                    bool handled;
                    if(event.phase==PointerPhase::Cancel||event.phase==PointerPhase::Release){
                        capture=nullptr;
                        handled=live.endGrip(event.phase==PointerPhase::Cancel);
                        // Republish the input shape even if the final input did not change the pose.
                        refresh(*w);
                    }else{
                        handled=live.pointerView(*w->config,press,w->width,w->height,
                                                 event.x*w->scale,event.y*w->scale);
                        if(handled&&press)capture=w;
                    }
                    if(handled&&!stopping){refresh_scene();schedule();}
                    return handled;
                }catch(const std::exception& e){error=e.what();return false;}
            };
            surface.pointer_captured=[&](){
                try{live.gripPressed();}
                catch(const std::exception& e){error=e.what();}
            };
        }
        window.patch.reset();
        window.presentedWeb.reset();
        if(live.web){
            window.webInput=std::make_unique<GtkWebInput>(live,spec,window.camera,window.geometry);
            window.webInput->bind(surface,error);
        }
        std::string failure;
        if(const auto reason=desk->unsupported(surface);!reason.empty())return std::string(reason);
        window.native=desk->create(surface,[&,w=&window,shaped](const Canvas& canvas){
            if(stopping||!error.empty())return;
            try{
                const bool scaled=w->scale!=canvas.buffer_scale;
                w->scale=canvas.buffer_scale;
                const int width=canvas.width*w->scale,height=canvas.height*w->scale;
                live.views.setExtent(w->config->viewport,{width,height},w->scale);
                if(width<=0||height<=0)return;
                auto& frame=w->frame;
                if(w->dirty||scaled||frame.width!=width||frame.height!=height){
                    if(scaled||frame.width!=width||frame.height!=height)w->patch.reset();
                    if(live.web&&!live.spatialSlots.empty()){
                        const auto& vertices=live.renderGeometry();
                        const bool ready=projection.ready(live,[&](const auto& receiver){
                            return std::any_of(windows.begin(),windows.end(),[&](const Window& other){
                                if(!other.native||!other.native->visible())return false;
                                const auto* camera=live.currentCamera(*other.config);
                                const int x=&other==w?width:other.width,y=&other==w?height:other.height;
                                return !camera||!x||!y||projection.web_in_view(live,receiver,vertices,CameraView(*camera,{x,y}));
                            });
                        });
                        if(!ready){
                            w->dirty=true;
                            w->patch.reset();
                            if(frame.width==width&&frame.height==height){
                                const auto* b=reinterpret_cast<const unsigned char*>(frame.pixels.data());
                                paint_argb32(canvas,{{b,frame.pixels.size()*sizeof(Pixel)},width,height,4*width},
                                             {0,0,canvas.width,canvas.height});
                            }
                            return;
                        }
                    }
                    // Report the device only after its first successful frame.
                    RenderDevice device;
                    const auto patch=std::exchange(w->patch,std::nullopt);
                    auto rendered=live.drawView(*w->config,width,height,true,false,
                                                frame.pixels.empty()?&device:nullptr,patch);
                    if(patch){
                        const auto r=*patch;
                        check(rendered.width==r.width&&rendered.height==r.height,"bad web patch dimensions");
                        for(int y=0;y<r.height;++y){
                            const auto row=rendered.pixels.begin()+y*r.width;
                            std::transform(row,row+r.width,frame.pixels.begin()+(r.y+y)*width+r.x,premultiply);
                        }
                        if(trace_draws)g_printerr("domiro-web-patch %d %d %d %d\n",r.x,r.y,r.width,r.height);
                    }else{
                        frame=std::move(rendered);
                        if(w->webInput){
                            if(const auto* c=live.currentCamera(*w->config))w->camera=*c;
                            else w->camera.reset();
                            if(!live.spatialSlots.empty())
                                w->geometry=std::make_shared<const std::vector<Triangle>>(live.renderGeometry());
                        }
                    }
                    if(w->webInput){
                        if(live.spatialSlots.size()==1)w->presentedWeb=live.webFrames[live.spatialSlots.front()];
                        if(!patch)w->webInput->layout(width,height,w->scale);
                    }
                    if(device.backend!=RenderBackend::Auto)
                        g_printerr("domiro-player: %s",format_render_device(device).c_str());
                    if(trace_draws)g_printerr("domiro-scene-draw %s\n",w->config->id.c_str());
                    // Keep the press-time region until the implicit native grab ends.
                    const bool webRegion=w->webInput&&w->config->layer!="regular";
                    if((shaped||webRegion)&&capture!=w&&!patch){
                        std::vector<Rect> next;
                        if(shaped){
                            const auto* camera=live.currentCamera(*w->config);
                            check(camera!=nullptr,"overlay grants require a camera");
                            const auto mask=overlay_admission(frame,*camera,live.renderGeometry(),live.overlayPickRanges);
                            next=overlay_input(mask,width,height,w->scale);
                        }
                        w->sceneRects=next.size();
                        if(webRegion)w->webInput->appendRegion(next);
                        if(!same_region(w->input_region,next)){
                            std::string reason;
                            if(!w->native->set_input_region({.rectangles=next},reason))
                                throw std::runtime_error(reason);
                            w->input_region=std::move(next);
                        }
                    }
                    if(!patch)for(auto& pixel:frame.pixels)pixel=premultiply(pixel);
                    w->dirty=false;
                    if(live.textureResidency)schedule();
                }
                const auto* bytes=reinterpret_cast<const unsigned char*>(frame.pixels.data());
                const auto status=paint_argb32(canvas,{{bytes,frame.pixels.size()*sizeof(Pixel)},
                    width,height,4*width},{0,0,canvas.width,canvas.height});
                if(status!=CAIRO_STATUS_SUCCESS)throw std::runtime_error(cairo_status_to_string(status));
                const bool changed=w->width!=width||w->height!=height;
                w->width=width;
                w->height=height;
                if(started&&!w->detached&&changed)publish_surface(*w,true);
            }catch(const std::exception& e){error="surface '"+w->config->id+"': "+e.what();}
        },{},failure);
        if(!window.native)throw std::runtime_error("surface '"+spec.id+"': "+failure);
        return {};
    };
    for(auto& window:windows)
        if(const auto reason=mount(window);!reason.empty())
            throw std::runtime_error("surface '"+window.config->id+"': "+reason);

    constexpr gint64 recovery_span=5*G_TIME_SPAN_SECOND;
    constexpr gint64 retry_span=250*G_TIME_SPAN_MILLISECOND;
    const auto check_surfaces=[&](){
        if(!desk->connection_open())
            throw std::runtime_error(backend==Backend::Wayland?
                "Wayland display connection lost; cannot continue this Run":
                "GTK display connection lost; cannot recover native surfaces in this Run");
        const auto now=g_get_monotonic_time();
        bool need_wake=false;
        for(auto& w:windows){
            if(w.native&&!w.native->failure().empty()){
                const auto reason=std::string(w.native->failure());
                if(!started||!w.native->recoverable_host_loss())
                    throw std::runtime_error("surface '"+w.config->id+"': "+reason);
                if(!w.detached){
                    w.detached=true;
                    w.recover_by=now+recovery_span;
                    publish_surface(w,false);
                }
                w.lost_reason=reason;
                w.native.reset();
                w.width=w.height=0;
                w.dirty=true;
                w.input_region.clear();
            }
            if(!w.detached){
                if(&w!=&primary&&!w.native->open())
                    throw std::runtime_error("secondary surface '"+w.config->id+"' was destroyed");
                continue;
            }
            if(!w.wanted_visible){
                // Do not flash an intentionally hidden wallpaper to prove its role.
                w.native.reset();
                w.width=w.height=0;
                w.dirty=true;
                w.recover_by=w.next_attempt=0;
                continue;
            }
            if(!w.recover_by)w.recover_by=now+recovery_span;
            if(now>=w.recover_by)
                throw std::runtime_error("surface '"+w.config->id+"': "+
                    (w.config->layer=="wallpaper"?"wallpaper host":"alpha host")+
                    " recovery timed out: "+w.lost_reason);
            if(w.native&&w.width>0){
                w.detached=false;
                w.recover_by=w.next_attempt=0;
                publish_surface(w,true);
                continue;
            }
            if(w.native&&!w.native->open())w.native.reset();
            if(!w.native&&now>=w.next_attempt){
                w.next_attempt=now+retry_span;
                if(const auto reason=mount(w);!reason.empty())w.lost_reason=reason;
            }
            need_wake=true;
        }
        if(need_wake&&!recovery_wake)
            recovery_wake=g_timeout_add(retry_span/G_TIME_SPAN_MILLISECOND,
                                       +[](gpointer)->gboolean{return G_SOURCE_CONTINUE;},nullptr);
        if(!need_wake&&recovery_wake){g_source_remove(recovery_wake);recovery_wake=0;}
    };
    {
        guint first_frame_timeout=0;
        first_frame_timeout=g_timeout_add_seconds(10,+[](gpointer data)->gboolean{
            *static_cast<guint*>(data)=0;
            return G_SOURCE_REMOVE;
        },&first_frame_timeout);
        const auto remove_timeout=[&](void*){if(first_frame_timeout)g_source_remove(first_frame_timeout);};
        const std::unique_ptr<void,decltype(remove_timeout)> startup_cleanup(&first_frame_timeout,remove_timeout);
        for(;;){
            check_surfaces();
            if(!error.empty())throw std::runtime_error(error);
            check(primary.native->open(),"primary window closed before first frame");
            if(std::all_of(windows.begin(),windows.end(),[](const auto& w){return w.width>0;}))break;
            if(!first_frame_timeout){
                const auto missing=std::find_if(windows.begin(),windows.end(),[](const auto& w){return w.width==0;});
                throw std::runtime_error("surface '"+missing->config->id+"' did not draw its first frame");
            }
            desk->dispatch(true);
        }
    }
    if(!live.regularPanels.empty()){
        live.anchorHost={primary.native->native_panel_host(),true};
        const auto reason=panel::anchor_unsupported(live.anchorHost);
        if(!reason.empty())throw std::runtime_error(std::string(reason));
    }

    HostOptions opts;
    opts.kind="desktop";
    for(const auto& w:windows){opts.surfaces.push_back(descriptor(w));publish_surface(w,true);}
    opts.currentSurface=[&](std::size_t index){
        const std::lock_guard lock(surface_mutex);
        return attached.at(index);
    };
    if(live.registration)opts.onReady=[&live](){live.registration->publish();};
    live.releaseSceneCapture=[&](){
        if(capture&&capture->native)capture->native->cancel_pointer();
    };
    live.applyMarker=[&](const Binding& binding){
        if(binding.is_surface()){
            for(auto& w:windows)if(w.config->id==binding.surface){
                w.wanted_visible=binding.visible;
                if(w.native&&!w.detached){
                    w.native->set_visible(binding.visible);
                    if(binding.visible)refresh(w);
                }
                break;
            }
        }else{
            if(!live.gripEvents&&!binding.camera.empty()&&capture&&capture->config->viewport==binding.viewport)
                live.releaseSceneCapture();
            live.activate(binding);
            if(!binding.camera.empty())
                for(auto& w:windows)if(w.config->viewport==binding.viewport)refresh(w);
            schedule();
        }
    };
    opts.onPresentation=[&](const std::string& tool,const std::string& marker,const std::string& execution,const Json& args){
        if(live.projectUpdate(tool,marker,execution,args))desk->post([&]{
            try{if(!stopping&&primary_alive()){if(live.drainUpdates())refresh_scene();schedule();}}
            catch(const std::exception& e){error=e.what();}
        });
    };
    live.observeBehaviorEvents(opts);
    live.observeClipRequests(opts,[&]{desk->post([&]{
        try{if(!stopping&&primary_alive()){if(live.drainUpdates())refresh_scene();schedule();}}
        catch(const std::exception& e){error=e.what();}
    });});
    opts.onStopped=[&](){desk->post([&](){stopping=true;});};
    Host host(std::move(uuid),manifest,std::move(opts));
    live.host=&host;
    std::exception_ptr failure;
    schedule();
    started=true;
    std::thread worker([&](){
        try{serve(host,endpoint);}
        catch(...){failure=std::current_exception();desk->post([&](){stopping=true;});}
    });
    std::exception_ptr surface_failure;
    try{
        while(!stopping&&primary_alive()&&error.empty()){
            desk->dispatch(true);
            if(!stopping)check_surfaces();
        }
    }catch(...){surface_failure=std::current_exception();}
    stopping=true;
    live.host=nullptr;
    host.request_stop();
    worker.join();
    shutdown(&windows);
    while(g_main_context_pending(nullptr))desk->dispatch(false);
    if(failure)std::rethrow_exception(failure);
    if(surface_failure)std::rethrow_exception(surface_failure);
    if(!error.empty())throw std::runtime_error(error);
    return 0;
}
}
