// SPDX-License-Identifier: MIT
#pragma once
#include "../js-host/engine/include/web_api.hpp"
#include "../runtime/canvas_scene.hpp"
#include "../runtime/scene.hpp"
#include "../package-verification/package_verification.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <future>
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace domiro::player {
struct WebInput {
    enum class Type { Pointer, Key, Ime, Focus } type;
    uint32_t kind=0,button=0,modifiers=0;
    float x=0,y=0,dx=0,dy=0;
    bool pressed=false,repeat=false;
    std::string key,code,text;
    int selectionStart=-1,selectionEnd=-1;
};

// One owner thread drives every view in this Run. No DOM objects, mutable
// pixels or user callbacks cross it. The manifest snapshot outlives Live.
class WebPages {
public:
    enum class Cursor { Arrow, Text, Hand };
private:
    using Json = nlohmann::json;
    using Package = package_verification::WebPackage;
    struct Page {
        std::size_t index;
        std::string id,entry;
        uint32_t width,height;
        uint32_t network;
        DomiroWebView* view=nullptr;    // owner thread only
        bool visible=false;             // GUI thread only, enabled at first presentation
        bool mounted=false;             // owner thread only
        unsigned generation=0,activeGeneration=0;
        std::shared_ptr<const CanvasRgbaFrame> latest;
        Cursor cursor=Cursor::Arrow;
        // Sampling is independent of mounting: an off-camera document keeps
        // running and sending messages. Its unread CEF serial is the dirty bit.
        bool sampled=true, resuming=false, checked=false; // protected by lock
        unsigned demandEpoch=0;
        std::weak_ptr<const CanvasRgbaFrame> previous; // owner only
    };
    struct Command {
        Page* page;
        WebInput input;
        unsigned generation=0;
        bool show=false;
    };
    const Package& package;
    package_verification::LoadedBehaviorComponent module;
    const DomiroWebApi* api;
    std::vector<Page> pages;
    std::mutex lock;
    std::condition_variable changed;
    bool closing=false,notified=false;
    bool cursorDirty=false;
    bool demandChanged=false;
    std::function<void()> signal;
    std::exception_ptr failure;
    std::deque<Command> commands;
    struct Message { const Page* source; unsigned generation; Json fields; };
    std::deque<Message> messages;
    std::thread worker;

    static std::size_t lookup(const CanvasScene& canvas, const RenderScene& scene, const Json& row) {
        if (row.value("spatial",false)) {
            const auto& name=row.at("id").get_ref<const std::string&>();
            for(std::size_t slot=0;slot<scene.textures.size();++slot){
                const auto& t=scene.textures[slot];
                if(t.web_id==name && t.width==row.at("width") && t.height==row.at("height"))
                    return canvas.quads.size()+slot;
            }
            throw std::runtime_error("spatial web surface requires a matching texture slot and extent");
        }
        const auto& name=row.at("canvasItem").get_ref<const std::string&>();
        const auto it=std::find_if(canvas.quads.begin(),canvas.quads.end(),[&](auto& q){return q.id==name;});
        if(it==canvas.quads.end()||it->draw.texture||it->draw.size[0]!=row.at("width").get<unsigned>()||
           it->draw.size[1]!=row.at("height").get<unsigned>())
            throw std::runtime_error("web surface requires an untextured canvas item of the declared size");
        return static_cast<std::size_t>(it-canvas.quads.begin());
    }
    void wake() {
        if(signal&&!notified){notified=true;signal();}
    }
    void open(Page& page) {
        const auto prefix=page.entry.substr(0,page.entry.rfind('/')+1);
        std::vector<DomiroWebFile> files;
        for(const auto& [name,data]:package.files) if(name.compare(0,prefix.size(),prefix)==0)
            files.push_back({name.c_str()+prefix.size(),reinterpret_cast<const uint8_t*>(data.data()),data.size()});
        const auto identity=package.manifest.value("projectId",std::string{})+" / "+page.id;
        page.view=api->create(files.data(),files.size(),page.entry.c_str()+prefix.size(),
                              page.width,page.height,1.f,page.network,identity.c_str());
        if(!page.view)throw std::runtime_error("cannot create CEF view: "+page.id);
    }
    void deliver(Command& command) {
        auto& p=*command.page;
        if(command.generation){
            // A hide followed by a show may coalesce to just the new show.
            // Do not relabel a previous document or its messages as a fresh view.
            if(p.view && p.activeGeneration!=command.generation){
                api->destroy(p.view);p.view=nullptr;
                p.previous.reset();
            }
            p.activeGeneration=command.generation;
            p.mounted=command.show;
            return;
        }
        if(!p.mounted)return;
        if(!p.view)open(p);
        const auto& e=command.input;
        int result=0;
        switch(e.type){
        case WebInput::Type::Focus: result=api->focus(p.view,e.pressed);break;
        case WebInput::Type::Pointer: result=api->pointer(p.view,e.kind,e.x,e.y,e.button,e.modifiers,e.dx,e.dy);break;
        case WebInput::Type::Key: result=api->key(p.view,e.pressed,e.key.c_str(),e.code.c_str(),e.modifiers,e.repeat);break;
        case WebInput::Type::Ime: result=api->ime(p.view,e.kind,e.text.c_str(),e.selectionStart,e.selectionEnd);break;
        }
        if(result<0)throw std::runtime_error("CEF rejected input: "+p.id);
    }
    bool pump(Page& p, std::vector<uint8_t>& buffer) {
        if(!p.view)open(p);
        bool sample;
        unsigned epoch;
        {
            std::lock_guard guard(lock);
            sample=p.sampled;
            epoch=p.demandEpoch;
        }
        const int status=api->pump(p.view);
        if(status<0)throw std::runtime_error("CEF page stopped: "+p.id);
        const int shape=api->cursor(p.view);
        const auto cursor=shape==2?Cursor::Text:shape==1?Cursor::Hand:Cursor::Arrow;
        {
            std::lock_guard guard(lock);
            if(p.generation==p.activeGeneration&&cursor!=p.cursor){
                p.cursor=cursor;cursorDirty=true;wake();
            }
        }
        bool caughtUp=status==DOMIRO_WEB_IDLE;
        if(sample&&status==DOMIRO_WEB_FRAME_READY){
            DomiroWebFrame f{};
            const int acquired=api->frame(p.view,&f);
            if(acquired<0)throw std::runtime_error("CEF frame acquisition failed: "+p.id);
            if(acquired==DOMIRO_WEB_FRAME_READY){
                caughtUp=true;
                std::shared_ptr<CanvasRgbaFrame> image;
                {
                    struct Lease {
                        const DomiroWebApi* api;
                        DomiroWebView* view;
                        ~Lease(){api->releaseFrame(view);}
                    } lease{api,p.view};
                    if(!f.pixels||f.width!=p.width||f.height!=p.height||
                       f.stride!=4u*p.width||f.len!=f.stride*p.height)
                        throw std::runtime_error("invalid CEF texture: "+p.id);
                    // A compositor invalidation need not change the image.
                    // Compare under the lease; never hash or retain borrowed bytes.
                    const auto old=p.previous.lock();
                    if(!old || old->rgba8.size()!=f.len || std::memcmp(old->rgba8.data(),f.pixels,f.len)){
                        image=std::make_shared<CanvasRgbaFrame>();
                        image->width=f.width;image->height=f.height;
                        image->rgba8.assign(f.pixels,f.pixels+f.len);
                        p.previous=image;
                    }
                }
                if(image){
                    std::lock_guard guard(lock);
                    if(p.generation==p.activeGeneration){
                        p.latest=std::move(image);
                        if(p.sampled&&!p.resuming)wake();
                    }
                }
            }
        }
        if(sample&&caughtUp){
            std::lock_guard guard(lock);
            if(p.resuming&&!p.checked&&epoch==p.demandEpoch&&p.generation==p.activeGeneration){
                p.checked=true;wake();
            }
        }
        for(int i=0;i<16;++i){
            const int count=api->message(p.view,buffer.data(),buffer.size());
            if(!count)break;
            if(count<0||static_cast<size_t>(count)>buffer.size())throw std::runtime_error("invalid CEF event length");
            auto value=Json::parse(buffer.begin(),buffer.begin()+count,nullptr,false);
            if(!value.is_object()||value.contains("page")||value.size()>15)continue;
            std::lock_guard guard(lock);
            if(p.generation==p.activeGeneration&&messages.size()<128){
                messages.push_back({&p,p.activeGeneration,std::move(value)});wake();
            }
        }
        return sample&&status==DOMIRO_WEB_FRAME_READY;
    }
    void loop(std::promise<void> ready) noexcept {
        bool started=false;
        try {
            if(!api->start())throw std::runtime_error("CEF engine initialization failed");
            started=true;ready.set_value();
            std::deque<Command> local;
            std::vector<uint8_t> buffer(DOMIRO_WEB_MESSAGE_MAX);
            using Clock=std::chrono::steady_clock;
            using namespace std::chrono_literals;
            Clock::time_point inputUntil{},activeUntil{};
            bool active=false;
            for(;;){
                {
                    std::unique_lock guard(lock);
                    auto pending=[&]{return closing||demandChanged||!commands.empty();};
                    if(!active)changed.wait(guard,pending);
                    else {
                        const auto now=Clock::now();
                        changed.wait_for(guard,now<inputUntil?4ms:now<activeUntil?12ms:80ms,pending);
                    }
                    if(closing)break;
                    demandChanged=false;
                    commands.swap(local);
                }
                bool pointer=false;
                for(auto& command:local){
                    deliver(command);
                    if(!command.generation&&command.input.type==WebInput::Type::Pointer)pointer=true;
                }
                // The helper samples input every 8 ms and paints at up to 60 Hz.
                // Poll briefly for its asynchronous response, not for idle pages.
                if(pointer)inputUntil=Clock::now()+32ms;
                active=false;
                bool frame=false;
                for(auto& p:pages)if(p.mounted){active=true;frame|=pump(p,buffer);}
                if(frame||!local.empty())activeUntil=Clock::now()+96ms;
                local.clear();
            }
        }catch(...){
            if(!started){ready.set_exception(std::current_exception());return;}
            std::unique_lock guard(lock);
            failure=std::current_exception();wake();
            changed.wait(guard,[&]{return closing;});
        }
        for(auto& p:pages)if(p.view)api->destroy(p.view);
        api->stop();
    }
public:
    static void validate(const Package& pkg,const CanvasScene& canvas,const RenderScene& scene){
        std::size_t area=0;
        for(const auto& row:pkg.manifest.at("webSurfaces")){
            lookup(canvas,scene,row);
            area+=row.at("width").get<unsigned>()*row.at("height").get<unsigned>();
        }
        if(area>16u*1024u*1024u)throw std::runtime_error("total web surface area exceeds 16 Mi pixels");
    }
    WebPages(const Package& pkg,const CanvasScene& canvas,const RenderScene& scene):package(pkg),module(pkg.component){
        const auto getter=reinterpret_cast<DomiroWebGetter>(module.symbol("domiro_web_v3"));
        if(!getter||!(api=getter()))throw std::runtime_error("missing CEF component ABI");
        for(auto& row:pkg.manifest.at("webSurfaces")){
            // Legacy manifests predate network access, even when sharing a bundle with a browser page.
            const auto network=row.find("network");
            const uint32_t mode=network!=row.end()&&*network=="browser"?DOMIRO_WEB_BROWSER:DOMIRO_WEB_OFFLINE;
            pages.push_back({lookup(canvas,scene,row),row.at("id").get<std::string>(),row.at("entry").get<std::string>(),
                row.at("width").get<unsigned>(),row.at("height").get<unsigned>(),mode});
        }
        std::promise<void> ready;
        auto result=ready.get_future();
        worker=std::thread(&WebPages::loop,this,std::move(ready));
        try{result.get();}catch(...){worker.join();throw;}
    }
    ~WebPages(){
        {std::lock_guard guard(lock);closing=true;signal={};}
        changed.notify_one();worker.join();
    }
    void notify(std::function<void()> callback){
        std::lock_guard guard(lock);signal=std::move(callback);notified=false;
        if(failure||!messages.empty()||std::any_of(pages.begin(),pages.end(),[](const auto& p){return !!p.latest;}))wake();
    }
    bool linked(std::size_t index) const {
        for(const auto& p:pages)if(p.index==index)return p.visible;
        return false;
    }
    Cursor cursor(std::size_t index) {
        std::lock_guard guard(lock);
        for(const auto& p:pages)if(p.index==index&&p.visible)return p.cursor;
        return Cursor::Arrow;
    }
    bool takeCursorChange() {
        std::lock_guard guard(lock);
        return std::exchange(cursorDirty,false);
    }
    // Called during request construction, before the next visible draw.
    // On re-entry defer that draw until the owner has checked the shared
    // serial and the GUI has adopted its newest frame. Never block the GUI.
    bool sample(std::size_t index,bool wanted){
        for(auto& p:pages)if(p.index==index){
            std::lock_guard guard(lock);
            if(p.sampled!=wanted){
                ++p.demandEpoch;
                p.sampled=wanted;
                p.checked=false;
                p.resuming=wanted&&p.visible;
                if(p.resuming){demandChanged=true;changed.notify_one();}
            }
            return !p.resuming;
        }
        return true;
    }
    void visibility(std::size_t index,bool visible){
        for(auto& p:pages)if(p.index==index&&p.visible!=visible){
            std::lock_guard guard(lock);p.visible=visible;p.latest.reset();
            p.resuming=p.checked=false;
            if(p.cursor!=Cursor::Arrow){p.cursor=Cursor::Arrow;cursorDirty=true;wake();}
            // Rapid show/hide cycles must not replay stale clicks against a new DOM.
            commands.erase(std::remove_if(commands.begin(),commands.end(),
                [&](const auto& command){return command.page==&p;}),commands.end());
            commands.push_back({&p,{},++p.generation,visible});changed.notify_one();
        }
    }
    void input(std::size_t index,WebInput e){
        for(auto& p:pages)if(p.index==index&&p.visible){
            std::unique_lock guard(lock);
            if(e.type==WebInput::Type::Pointer&&e.kind==DOMIRO_WEB_POINTER_MOVE&&!commands.empty()){
                auto& last=commands.back();
                if(last.page==&p&&!last.generation&&last.input.type==e.type&&last.input.kind==e.kind&&
                   last.input.modifiers==e.modifiers&&last.input.button==e.button){last.input=std::move(e);return;}
            }
            if(commands.size()>=512)throw std::runtime_error("web input queue full");
            const bool wakeWorker=commands.empty();
            commands.push_back({&p,std::move(e)});
            guard.unlock();
            if(wakeWorker)changed.notify_one();
            return;
        }
    }
    template<typename Dispatch> bool consume(CanvasScene& canvas,WebTextureFrames& spatial,Dispatch dispatch){
        std::deque<Message> batch;
        bool dirty=false;
        {
            std::lock_guard guard(lock);
            notified=false;
            if(failure)std::rethrow_exception(failure);
            messages.swap(batch);
            for(auto& p:pages)if(p.sampled){
                if(p.resuming){
                    if(!p.checked)continue;
                    p.resuming=p.checked=false;
                    dirty=true;
                }
                if(!p.latest)continue;
                auto& frame=p.index<canvas.quads.size()?canvas.quads[p.index].frame:spatial.at(p.index-canvas.quads.size());
                frame=std::move(p.latest);
                dirty=true;
            }
        }
        for(auto& msg:batch)if(msg.source->generation==msg.generation)
            dispatch(msg.source->id,std::move(msg.fields));
        return dirty;
    }
};
} // namespace domiro::player
