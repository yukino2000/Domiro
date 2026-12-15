    std::optional<ScriptProperties::Value> readScriptProperty(const ScriptProperties::Grant& grant){
        if(grant.component)return inputComponents.at(*grant.component).rect;
        if(grant.binding){
            if(auto value=properties.readProperty(*grant.binding,rich?&*rich:nullptr))return *value;
            const auto& target=grant.binding->target;
            if(target.kind==animation::PropertyKind::PanelPosition){
                const auto& p=std::get<animation::PropertyPanelTarget>(target.metadata);
                if(!p.travel&&p.node.empty()){
                    const auto found=popups.find(target.id);
                    if(found!=popups.end())if(auto pos=found->second->relative_panel_position())
                        return animation::PropertyValue(*pos);
                }
            }
            return std::nullopt;
        }
        if(auto text=readLocalBehaviorText(grant.panel,grant.node))return std::move(*text);
        return std::nullopt;
    }
    std::optional<ScriptProperties::Value> validateScriptProperty(const ScriptProperties::Grant& grant,const DomiroJsPropertyValue& raw){
        if(grant.component){
            auto value=ScriptProperties::parse(grant,raw);
            if(!value)return std::nullopt;
            const auto& component=inputComponents.at(*grant.component);
            const auto& rect=std::get<ScriptProperties::ComponentRect>(*value);
            if(!component.canvasItem.empty()&&
               !(rect[2]==component.initial[2]&&rect[3]==component.initial[3])&&
               !(rect[2]==0&&rect[3]==0))return std::nullopt;
            return value;
        }
        if(grant.binding?!properties.canWrite(*grant.binding):!popups.count(grant.panel))return std::nullopt;
        auto value=ScriptProperties::parse(grant,raw);
        if(value&&grant.binding)properties.validateProperty(*grant.binding,std::get<animation::PropertyValue>(*value));
        if(value&&!grant.binding&&!popups.at(grant.panel)->can_write_node_text(grant.node,std::get<std::string>(*value)))
            return std::nullopt;
        return value;
    }
    void applyScriptProperty(const ScriptProperties::Grant& grant,const ScriptProperties::Value& value){
        if(grant.component){
            auto& component=inputComponents.at(*grant.component);
            const auto& rect=std::get<ScriptProperties::ComponentRect>(value);
            if(component.rect!=rect){
                component.rect=rect;
                if(!component.canvasItem.empty()){
                    if(web&&(!rect[2]||!rect[3])){
                        web->visibility(component.canvasIndex,false);
                        rich->canvas.quads[component.canvasIndex].frame.reset();
                    }
                    pendingPresentationFrame=true;
                }
            }
        }else if(grant.binding)properties.writeProperty(*grant.binding,std::get<animation::PropertyValue>(value),rich?&*rich:nullptr);
        else check(writeLocalBehaviorText(grant.panel,grant.node,std::get<std::string>(value)),
                   "script text destination changed after validation");
    }
    using ScriptTextScope=std::pair<std::string,std::string>;
    using TextGrants=std::map<std::string,std::set<ScriptTextScope>,std::less<>>;
    TextGrants scriptTextScopes,nativeTextScopes;
    struct RetainedScriptMatch {
        std::uint32_t token;
        std::uint64_t generation;
        ScriptTextScope scope;
        panel::TextMatch value;
    };
    using TextMatches=std::map<std::string,std::deque<RetainedScriptMatch>,std::less<>>;
    TextMatches scriptTextMatches,nativeTextMatches;
    std::uint32_t scriptTextToken=0;
    void loadScriptTextScopes(const Json& bindings,TextGrants& grants){
        for(const auto& binding:bindings){
            const auto caps=binding.find("capabilities");
            if(caps==binding.end()||!caps->contains("uiText"))continue;
            auto& scopes=grants[id(binding.at("model"))];
            const auto& rows=caps->at("uiText");
            check(rows.is_array()&&!rows.empty()&&rows.size()<=16,"expected 1 to 16 UI text grants");
            for(const auto& row:rows){
                keys(row,{"panel","node"});
                const auto p=id(row.at("panel")), n=id(row.at("node"));
                check(panels.count(p)!=0,"unknown UI text scope panel");
                const auto& nodes=panels.at(p)->nodes;
                check(std::any_of(nodes.begin(),nodes.end(),[&](const auto& node){return node.id==n;}),
                      "unknown UI text scope node");
                check(scopes.emplace(p,n).second,"duplicate UI text scope");
            }
        }
    }
    bool scriptUiText(std::string_view program,std::uint32_t generation,unsigned op,const DomiroJsData& scope,
                      const char* query,std::uint32_t token,bool reverse,std::uint32_t& result){
        if(scope.count!=2)return false;
        ScriptTextScope key;
        for(std::size_t i=0;i<scope.count;++i){
            const auto& field=scope.fields[i];
            if(field.kind!=DOMIRO_JS_TEXT)return false;
            const std::string_view fieldName(field.key);
            if(fieldName=="panel")key.first=field.value.text;
            else if(fieldName=="node")key.second=field.value.text;
            else return false;
        }
        return queryText(scriptTextScopes,scriptTextMatches,program,generation,op,std::move(key),
                         query?std::string_view(query):std::string_view{},token,reverse,result);
    }
    bool queryText(const TextGrants& grants,TextMatches& retained,std::string_view program,
                   std::uint64_t generation,unsigned op,ScriptTextScope key,std::string_view query,
                   std::uint32_t token,bool reverse,std::uint32_t& result){
        const auto allowed=grants.find(program);
        if(allowed==grants.end()||!allowed->second.count(key))return false;
        auto& matches=retained[allowed->first];
        std::optional<panel::TextMatch> prior;
        if(token){
            const auto found=std::find_if(matches.begin(),matches.end(),[&](const auto& row){
                return row.token==token&&row.generation==generation&&row.scope==key;
            });
            if(found==matches.end())return false;
            prior=found->value;
        }
        if(op==1)return prior&&selectLocalBehaviorText(key.first,key.second,*prior);
        if(op==2)return scrollLocalBehaviorToNode(key.first,key.second,prior?&*prior:nullptr);
        if(op==3)return prior&&clearLocalBehaviorTextSelection(key.first,key.second,*prior);
        if(op!=0||scriptTextToken==UINT32_MAX)return false;
        auto match=findLocalBehaviorText(key.first,key.second,query,std::move(prior),reverse);
        if(!match)return false;
        if(matches.size()==32)matches.pop_front();
        result=++scriptTextToken;
        matches.push_back({result,generation,std::move(key),std::move(*match)});
        return true;
    }
    void finishScriptProperties(bool success) noexcept {
        if(success)for(auto& entry:pendingScriptProperties){
            try{applyScriptProperty(*entry.grant,entry.value);}catch(...){scriptCommitFailed=true;break;}
        }
        pendingScriptProperties.clear();
    }
    static void isolateScriptFault(void* context,const char* program,const DomiroJsError* error) noexcept {
        auto& live=*static_cast<Live*>(context);
        auto& pending=live.pendingScriptProperties;
        pending.erase(std::remove_if(pending.begin(),pending.end(),[&](const auto& write){return write.program==program;}),pending.end());
        const auto text=live.scriptTextMatches.find(program);
        if(text!=live.scriptTextMatches.end())live.scriptTextMatches.erase(text);
        {
            std::lock_guard lock(live.eventMutex);
            const auto occurrence=std::find_if(live.eventOccurrences.begin(),live.eventOccurrences.end(),
                [&](const auto& row){return row.first==program;});
            if(occurrence!=live.eventOccurrences.end())live.eventOccurrences.erase(occurrence);
        }
        // Guest exception strings may contain authorized but private user data.
        std::fprintf(stderr,"domiro-player: behavior binding '%s' disabled (%s)\n",program,error->phase);
    }
    DomiroJsSceneApi scriptSceneApi(){
        return {this,
            [](void* context,const char* program,const DomiroJsData* target,DomiroJsPropertyValue* result) noexcept{
                try{
                    auto& live=*static_cast<Live*>(context);
                    if(target->count&&std::string_view(target->fields[0].key)=="projection.viewport")
                        return live.readProjection(program,*target,*result);
                    const auto* g=live.scriptProperties.grant(program,*target,false);
                    if(!g)return false;
                    const auto value=live.readScriptProperty(*g);
                    if(!value)return false;
                    ScriptProperties::encode(*g,*value,*result);
                    return true;
                }catch(...){return false;}
            },
            [](void* context,const char* program,const DomiroJsData* target,const DomiroJsPropertyValue* raw) noexcept{
                try{
                    auto& live=*static_cast<Live*>(context);
                    const auto* g=live.scriptProperties.grant(program,*target,true);
                    if(!g)return false;
                    auto value=live.validateScriptProperty(*g,*raw);
                    if(!value)return false;
                    for(auto& write:live.pendingScriptProperties)if(write.grant==g){
                        write.value=std::move(*value);
                        return true;
                    }
                    live.pendingScriptProperties.push_back({g,std::move(*value),program});
                    return true;
                }catch(...){return false;}
            },
            nullptr, // SceneBehavior installs the staged publication gateway when declared.
            [](void* context,bool success) noexcept{
                auto& live=*static_cast<Live*>(context);
                if(!success||!live.mixed)live.finishScriptProperties(success);
            },
            [](void* context,const char* program,std::uint32_t generation,unsigned op,const DomiroJsData* scope,
               const char* query,std::uint32_t token,bool reverse,std::uint32_t* result) noexcept {
                try{
                    return static_cast<Live*>(context)->scriptUiText(program,generation,op,*scope,query,token,reverse,*result);
                }catch(...){return false;}
            }
        };
    }
    void loadNativeQueryScopes(const Json& modules){
        loadProjectionScopes(modules,nativeProjectionScopes);
        loadScriptTextScopes(modules,nativeTextScopes);
    }
    void bindNativeQueries(){
        // Scopes and retained match tokens never cross runtimes, even if the
        // same model also has a read-only script binding.
        nativeMotion->setQueryApi({
            [this](std::string_view program,std::string_view viewport,std::string_view instance,
                   std::string_view mesh,std::string_view joint,DomiroFrameVec3 point,DomiroFrameProjection& out){
                const auto limit=std::numeric_limits<float>::max();
                if(!(std::abs(point.x)<=limit&&std::abs(point.y)<=limit&&std::abs(point.z)<=limit))return false;
                const auto pos=projectGranted(nativeProjectionScopes,program,viewport,instance,mesh,joint,
                                              {float(point.x),float(point.y),float(point.z)});
                if(!pos)return false;
                out={pos->x,pos->y,pos->depth,pos->inside?1u:0u};
                return true;
            },
            [this](std::string_view program,std::uint64_t mount,std::uint32_t op,
                   std::string_view panelId,std::string_view node,std::string_view query,
                   std::uint32_t prior,bool reverse,std::uint32_t& result){
                return queryText(nativeTextScopes,nativeTextMatches,program,mount,op,
                                 {std::string(panelId),std::string(node)},query,prior,reverse,result);
            }
        });
    }
    void bindNativeProperties(){
        nativeMotion->setPropertyApi({
            [this](std::string_view program,std::uint32_t ordinal,DomiroFramePropertyValue& result){
                const auto* g=scriptProperties.nativeGrant(program,ordinal,false);
                const auto value=g?readScriptProperty(*g):std::nullopt;
                if(!value)return false;
                DomiroJsPropertyValue raw{};
                ScriptProperties::encode(*g,*value,raw);
                result={};
                result.kind=raw.components?raw.components:std::uint32_t(DOMIRO_FRAME_PROPERTY_TEXT);
                if(!raw.components){
                    result.value.text.size=static_cast<std::uint32_t>(std::strlen(raw.text));
                    std::memcpy(result.value.text.data,raw.text,result.value.text.size);
                }else if(raw.components==DOMIRO_JS_PROPERTY_BOOL){
                    result.kind=DOMIRO_FRAME_PROPERTY_BOOL;result.value.boolean=raw.numbers[0]!=0;
                }else if(raw.components==DOMIRO_JS_PROPERTY_INT){
                    result.kind=DOMIRO_FRAME_PROPERTY_INT;result.value.integer=static_cast<std::int32_t>(raw.numbers[0]);
                }else if(const auto width=domiro_js_property_bool_width(raw.components)){
                    result.kind=DOMIRO_FRAME_PROPERTY_BVEC2+width-2;
                    for(std::size_t i=0;i<width;++i) result.value.boolean_vector[i]=raw.numbers[i]!=0;
                }else if(const auto width=domiro_js_property_int_width(raw.components)){
                    result.kind=DOMIRO_FRAME_PROPERTY_IVEC2+width-2;
                    for(std::size_t i=0;i<width;++i) result.value.integer_vector[i]=static_cast<std::int32_t>(raw.numbers[i]);
                }else if(raw.components==DOMIRO_JS_PROPERTY_UINT){
                    result.kind=DOMIRO_FRAME_PROPERTY_UINT;
                    result.value.unsigned_integer=static_cast<std::uint32_t>(raw.numbers[0]);
                }else if(const auto width=domiro_js_property_uint_width(raw.components)){
                    result.kind=DOMIRO_FRAME_PROPERTY_UINT+width-1;
                    for(std::size_t i=0;i<width;++i) result.value.unsigned_vector[i]=static_cast<std::uint32_t>(raw.numbers[i]);
                }else if(const auto dim=domiro_js_property_matrix_dimension(raw.components)){
                    result.kind=DOMIRO_FRAME_PROPERTY_MAT2+dim-2;
                    for(std::size_t i=0;i<dim*dim;++i)result.value.matrix[i]=raw.matrix[i];
                }else if(raw.components==1)result.value.scalar=raw.numbers[0];
                else std::copy_n(raw.numbers,raw.components,result.value.vector);
                return true;
            },
            [this](std::string_view program,std::uint32_t ordinal,const DomiroFramePropertyValue& value){
                const auto* g=scriptProperties.nativeGrant(program,ordinal,true);
                if(!g)return false;
                try{
                    const auto raw=nativePropertyValue(value);
                    if(g->binding)if(const auto* t=std::get_if<animation::PropertyUniformTarget>(&g->binding->target.metadata)){
                        if(t->scalar==ShaderScalar::Int&&!domiro_js_property_int_width(raw.components))return false;
                        if(t->scalar==ShaderScalar::UInt&&!domiro_js_property_uint_width(raw.components))return false;
                        if(t->columns>1&&domiro_js_property_matrix_dimension(raw.components)!=t->columns)return false;
                    }
                    return bool(validateScriptProperty(*g,raw));
                }
                catch(...){return false;}
            },
            [this](std::string_view program,std::uint32_t ordinal,const DomiroFramePropertyValue& value) noexcept{
                try{
                    const auto* g=scriptProperties.nativeGrant(program,ordinal,true);
                    if(g)if(const auto pending=ScriptProperties::parse(*g,nativePropertyValue(value))){
                        applyScriptProperty(*g,*pending);
                        return;
                    }
                }catch(...){}
                scriptCommitFailed=true;
            }
        });
    }
    static DomiroJsPropertyValue nativePropertyValue(const DomiroFramePropertyValue& value){
        DomiroJsPropertyValue raw{};
        if(value.kind==DOMIRO_FRAME_PROPERTY_TEXT){
            const auto size=value.value.text.size;
            check(size<=DOMIRO_JS_TEXT_LIMIT&&!std::memchr(value.value.text.data,0,size),"invalid native property text");
            std::memcpy(raw.text,value.value.text.data,size);
        }else if(value.kind==DOMIRO_FRAME_PROPERTY_BOOL){
            raw.components=DOMIRO_JS_PROPERTY_BOOL;raw.numbers[0]=value.value.boolean;
        }else if(value.kind==DOMIRO_FRAME_PROPERTY_INT){
            raw.components=DOMIRO_JS_PROPERTY_INT;raw.numbers[0]=value.value.integer;
        }else if(value.kind>=DOMIRO_FRAME_PROPERTY_BVEC2&&value.kind<=DOMIRO_FRAME_PROPERTY_BVEC4){
            const auto lanes=value.kind-DOMIRO_FRAME_PROPERTY_BVEC2;
            raw.components=DOMIRO_JS_PROPERTY_BVEC2+lanes;
            std::copy_n(value.value.boolean_vector,lanes+2,raw.numbers);
        }else if(value.kind>=DOMIRO_FRAME_PROPERTY_IVEC2&&value.kind<=DOMIRO_FRAME_PROPERTY_IVEC4){
            const auto lanes=value.kind-DOMIRO_FRAME_PROPERTY_IVEC2;
            raw.components=DOMIRO_JS_PROPERTY_IVEC2+lanes;
            std::copy_n(value.value.integer_vector,lanes+2,raw.numbers);
        }else if(value.kind==DOMIRO_FRAME_PROPERTY_UINT){
            raw.components=DOMIRO_JS_PROPERTY_UINT;raw.numbers[0]=value.value.unsigned_integer;
        }else if(value.kind>=DOMIRO_FRAME_PROPERTY_UVEC2&&value.kind<=DOMIRO_FRAME_PROPERTY_UVEC4){
            const auto lanes=value.kind-DOMIRO_FRAME_PROPERTY_UINT;
            raw.components=DOMIRO_JS_PROPERTY_UINT+lanes;
            std::copy_n(value.value.unsigned_vector,lanes+1,raw.numbers);
        }else if(value.kind>=DOMIRO_FRAME_PROPERTY_MAT2&&value.kind<=DOMIRO_FRAME_PROPERTY_MAT4){
            const auto dim=value.kind-DOMIRO_FRAME_PROPERTY_MAT2+2;
            raw.components=DOMIRO_JS_PROPERTY_MAT2+dim-2;
            for(std::size_t i=0;i<dim*dim;++i)raw.matrix[i]=value.value.matrix[i];
        }else{
            check(value.kind>=DOMIRO_FRAME_PROPERTY_SCALAR&&value.kind<=DOMIRO_FRAME_PROPERTY_VEC4,"invalid native property value");
            raw.components=value.kind;
            if(raw.components==1)raw.numbers[0]=value.value.scalar;
            else std::copy_n(value.value.vector,raw.components,raw.numbers);
        }
        return raw;
    }
