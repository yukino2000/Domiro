    using EventKey=domiro::behavior::FrameworkEventKey;
    static constexpr std::size_t frameworkEventQueueLimit=256;
    std::map<EventKey,std::vector<std::string>> frameworkEventModels;
    std::set<std::string,std::less<>> inputSurfaces, rawPointerSurfaces;
    std::deque<Delivery> pendingConnectionEvents; // latest snapshot, bound to the then-current occurrences
    bool hasConnectionListener=false;
    EventDelivery<NativeMotion::Occurrence> nativeEvents;
    std::map<std::string,NativeMotion::Occurrence,std::less<>> nativeEventOccurrences;

    void validateLocalBehaviorRoute(const std::string& p,const std::string& n,const std::string& t){
        const auto found=panels.find(p);
        check(isLocalBehaviorType(t)&&found!=panels.end(),"unknown local UI event panel or type");
        const auto kind=t=="button.press"?panel::Kind::Button:panel::Kind::TextInput;
        const auto& nodes=found->second->nodes;
        check(std::any_of(nodes.begin(),nodes.end(),[&](const auto& node){
            return node.id==n&&(t=="pointer"?node.local_pointer:node.kind==kind);
        }),"unknown or incompatible local UI event target");
    }
    void refreshNativeEventOccurrence(const std::string& id){
        const auto token=nativeMotion->occurrence(id);
        if(nativeMotion->isCurrent(token)){
            std::lock_guard lock(eventMutex);
            nativeEventOccurrences.insert_or_assign(id,token);
        }
    }
    bool offerNativeEvents(const EventDelivery<NativeMotion::Occurrence>::Targets& ids,std::string_view type,const Json& data){
        return nativeEvents.offer(ids,type,data,[this](const auto& id)->std::optional<NativeMotion::Occurrence>{
            const auto it=nativeEventOccurrences.find(id);
            return it==nativeEventOccurrences.end()?std::nullopt:std::optional{it->second};
        });
    }
    void mountNativeEvents(const Json& manifest){
        for(const auto& module:manifest.at("nativeFrame").at("modules")){
            const auto id=module.at("model").get<std::string>();
            refreshNativeEventOccurrence(id);
            const auto caps=module.find("capabilities");
            if(caps==module.end())continue;
            if(auto rows=caps->find("events");rows!=caps->end())
                for(const auto& type:*rows)nativeEvents.publicRoutes[type.get<std::string>()].push_back(id);
            if(auto rows=caps->find("localEvents");rows!=caps->end())
                for(const auto& row:*rows){
                    const auto p=row.at("panel").get<std::string>(),n=row.at("node").get<std::string>(),t=row.at("type").get<std::string>();
                    validateLocalBehaviorRoute(p,n,t);
                    nativeEvents.localRoutes[{p,n,t}].push_back(id);
                }
            addFrameworkRoutes(id,*caps,nativeEvents.frameworkRoutes);
        }
        nativeMotion->setInputPump([this](NativeMotion& owner){
            std::lock_guard lock(eventMutex);
            nativeEvents.pump(owner,DOMIRO_JS_MESSAGE_LIMIT);
        });
        nativeMotion->setPublishValidator([this](std::string_view id,std::string_view type,const Json& data){
            return host&&host->can_publish_native_frame(id,type,data);
        });
    }
    template<class Routes>
    void addFrameworkRoutes(const std::string& program,const Json& caps,Routes& routes){
        const auto rows=caps.find("frameworkEvents");
        if(rows==caps.end())return;
        for(const auto& selector:*rows){
            const auto& type=selector.at("type").get_ref<const std::string&>();
            const auto key=domiro::behavior::frameworkEventKey(type,selector);
            check(bool(key),"unknown application event type");
            const auto group=domiro::behavior::frameworkEvent(type);
            if(group==domiro::behavior::FrameworkEvent::animation)
                check(scene.commonClipDuration(std::get<1>(*key),std::get<2>(*key)).has_value(),"unknown or inconsistent animation event subject");
            if(group==domiro::behavior::FrameworkEvent::inputPointer||group==domiro::behavior::FrameworkEvent::inputKey){
                const auto& surface=std::get<1>(*key);
                inputSurfaces.insert(surface);
                if(group==domiro::behavior::FrameworkEvent::inputPointer&&std::get<2>(*key).empty())
                    rawPointerSurfaces.insert(surface);
            }
            if(type=="connection.changed")hasConnectionListener=true;
            routes[*key].push_back(program);
        }
    }
    static bool validEventPayload(const Json& payload){
        if(!payload.is_object()||payload.size()>DOMIRO_JS_CAP_LIMIT)return false;
        for(const auto& [key,value]:payload.items()){
            if(!(value.is_null()||value.is_boolean()||value.is_number()||value.is_string()))return false;
            if(key.empty()||key.size()>DOMIRO_JS_NAME_LIMIT||key.find('\0')!=key.npos)return false;
            if(auto s=value.get_ptr<const std::string*>();s&&(s->size()>DOMIRO_JS_TEXT_LIMIT||s->find('\0')!=s->npos))return false;
            if(value.is_number_float()&&!std::isfinite(value.get<double>()))return false;
        }
        return true;
    }
    template<class Routes>
    static const typename Routes::mapped_type* frameworkTargets(
        const Routes& routes,const EventKey& exact,const std::optional<EventKey>& any,
        typename Routes::mapped_type& merged){
        const auto primary=routes.find(exact);
        if(!any){
            return primary==routes.end()?nullptr:&primary->second;
        }
        const auto fallback=routes.find(*any);
        if(primary==routes.end())return fallback==routes.end()?nullptr:&fallback->second;
        if(fallback==routes.end())return &primary->second;
        merged=primary->second;
        for(const auto& id:fallback->second)
            if(std::find(merged.begin(),merged.end(),id)==merged.end())merged.push_back(id);
        return &merged;
    }
    bool dispatchFrameworkBehaviorEvent(std::string_view type,const Json& data) noexcept{
        if(type=="web.message")return false; // Not an event that Host or general framework callers can originate.
        return queueFrameworkBehaviorEvent(type,data);
    }
private:
    // Called only by pollWeb(), with the authenticated WebPages sender separate from authored fields.
    bool dispatchWebMessage(std::string_view page,Json&& fields) noexcept{
        try{
            if(!domiro::behavior::validWebPageId(page)||!fields.is_object()||
               fields.size()>=DOMIRO_JS_CAP_LIMIT||fields.contains("page"))return false;
            fields["page"]=std::string(page);
            return queueFrameworkBehaviorEvent("web.message",fields);
        }catch(...){return false;}
    }
    bool queueFrameworkBehaviorEvent(std::string_view type,const Json& data) noexcept{
        bool nativeAccepted=false;
        try{
            if(!validEventPayload(data))return false;
            const auto key=domiro::behavior::frameworkEventKey(type,data);
            if(!key)return false;
            const auto group=domiro::behavior::frameworkEvent(type);
            const auto any=domiro::behavior::frameworkInputAnyKey(*key);
            if(group==domiro::behavior::FrameworkEvent::inputKey&&!any)return false; // selector-only literal or unknown code
            std::vector<std::string> mergedJs,mergedNative;
            const auto* targets=frameworkTargets(frameworkEventModels,*key,any,mergedJs);
            const auto* native=frameworkTargets(nativeEvents.frameworkRoutes,*key,any,mergedNative);
            if(!targets&&!native)return false;
            std::lock_guard lock(eventMutex);
            nativeAccepted=native&&offerNativeEvents(*native,type,data);
            if(!targets)return nativeAccepted;
            if(type=="connection.changed"){
                std::deque<Delivery> latest;
                for(const auto& id:*targets)if(auto it=eventOccurrences.find(id);it!=eventOccurrences.end())
                    latest.push_back({it->second,std::get<0>(*key),data});
                pendingConnectionEvents.swap(latest);
                return nativeAccepted||!pendingConnectionEvents.empty();
            }
            const auto needed=std::count_if(targets->begin(),targets->end(),[&](const auto& id){return eventOccurrences.count(id)!=0;});
            const bool inbound=group==domiro::behavior::FrameworkEvent::message||
                               group==domiro::behavior::FrameworkEvent::webMessage;
            const auto limit=inbound?DOMIRO_JS_MESSAGE_LIMIT:frameworkEventQueueLimit;
            compactSurfaceInputQueue(events,type,data,static_cast<std::size_t>(needed),limit);
            const auto prior=events.size();
            if(!needed||prior+static_cast<std::size_t>(needed)>limit)return nativeAccepted;
            try{
                for(const auto& id:*targets)if(auto it=eventOccurrences.find(id);it!=eventOccurrences.end())
                    events.push_back({it->second,std::get<0>(*key),data});
            }catch(...){while(events.size()>prior)events.pop_back();throw;}
            return true;
        }catch(...){return nativeAccepted;}
    }
public:
    void pumpBehaviorInput(SceneBehavior& owner){ // Only before a real fixed step, even in mixed scheduling.
        std::lock_guard lock(eventMutex);
        std::size_t delivered=0;
        const auto drain=[&](auto& queue,std::size_t until){
            while(!queue.empty()&&delivered<until){
                const auto& row=queue.front();
                delivered+=owner.enqueue(row.occurrence,row.type,row.data);
                queue.pop_front();
            }
        };
        // A busy FIFO cannot starve the coalesced attachment snapshot.
        drain(events,pendingConnectionEvents.empty()?DOMIRO_JS_MESSAGE_LIMIT:DOMIRO_JS_MESSAGE_LIMIT-1);
        drain(pendingConnectionEvents,DOMIRO_JS_MESSAGE_LIMIT);
    }
    void showBehaviorPanel(const std::string& name,bool shown){
        const auto set=[&](panel::Popup& widget){
            const bool before=widget.visible();
            if(shown)widget.show();else widget.hide();
            if(widget.visible()!=before)dispatchFrameworkBehaviorEvent(shown?"panel.shown":"panel.hidden",Json{{"panel",name}});
        };
        if(shown)set(popup(name));
        else if(const auto it=popups.find(name);it!=popups.end())set(*it->second);
    }
