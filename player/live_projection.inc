    // Exact read-only grants; an empty instance is the world-point grant.
    using ProjectionScope=std::tuple<std::string,std::string,std::string,std::string>;
    using ProjectionGrants=std::map<std::string,std::set<ProjectionScope>,std::less<>>;
    ProjectionGrants projectionScopes,nativeProjectionScopes;
    void loadProjectionScopes(const Json& bindings,ProjectionGrants& scopes){
        for(const auto& binding:bindings){
            const auto caps=binding.find("capabilities");
            if(caps==binding.end()||!caps->contains("projection"))continue;
            const auto& rows=caps->at("projection");
            check(rows.is_array()&&!rows.empty()&&rows.size()<=16,"expected 1 to 16 projection grants");
            auto& grants=scopes[id(binding.at("model"))];
            for(const auto& row:rows){
                const auto viewport=id(row.at("viewport"));
                check(views.hasViewport(viewport)&&views.active(viewport),"projection requires a viewport with a declared camera");
                if(row.contains("world")){
                    keys(row,{"viewport","world"});
                    check(row.at("world")==true&&grants.emplace(viewport,"","","").second,"invalid or duplicate world projection grant");
                }else{
                    keys(row,{"viewport","instance","mesh","joint"});
                    const auto instance=id(row.at("instance")), joint=id(row.at("joint"));
                    const auto& mesh=row.at("mesh").get_ref<const std::string&>();
                    check(mesh.size()<=DOMIRO_JS_TEXT_LIMIT&&scene.hasAnchor(instance,mesh,joint),"unknown projection joint occurrence");
                    check(grants.emplace(viewport,instance,mesh,joint).second,"duplicate joint projection grant");
                }
            }
        }
    }
    std::optional<ScreenPoint> projectGranted(const ProjectionGrants& grants,std::string_view binding,
            std::string_view viewport,std::string_view instance,std::string_view mesh,std::string_view joint,Vec3 world)const{
        const auto scopes=grants.find(binding);
        if(scopes==grants.end())return {};
        const auto allowed=std::any_of(scopes->second.begin(),scopes->second.end(),[&](const auto& grant){
            return std::tuple<std::string_view,std::string_view,std::string_view,std::string_view>(grant)==
                std::tie(viewport,instance,mesh,joint);
        });
        if(!allowed)return {};
        if(!instance.empty()){
            if(!scene.mounted(instance))return {};
            world=scene.worldAnchor(instance,mesh,joint,world);
            if(hasMotion())world=motion.addMotion(world,instance);
        }
        return views.project(viewport,world);
    }
    bool readProjection(std::string_view binding,const DomiroJsData& target,DomiroJsPropertyValue& result)const{
        if(target.count!=4&&target.count!=7)return false;
        const auto& head=target.fields[0];
        if(head.kind!=DOMIRO_JS_TEXT||std::string_view(head.key)!="projection.viewport")return false;
        std::string_view instance,mesh,joint;
        for(std::size_t i=1;i+3<target.count;++i){
            const auto& field=target.fields[i];
            if(field.kind!=DOMIRO_JS_TEXT||!*field.value.text)return false;
            const std::string_view key(field.key);
            if(key=="instance"&&instance.empty())instance=field.value.text;
            else if(key=="mesh"&&mesh.empty())mesh=field.value.text;
            else if(key=="joint"&&joint.empty())joint=field.value.text;
            else return false;
        }
        float values[3];
        for(std::size_t i=0;i<3;++i){
            const auto& f=target.fields[target.count-3+i];
            if(f.kind!=DOMIRO_JS_NUMBER||f.key[0]!="xyz"[i]||f.key[1]||
                !(std::abs(f.value.number)<=std::numeric_limits<float>::max()))return false;
            values[i]=float(f.value.number);
        }
        const auto screen=projectGranted(projectionScopes,binding,head.value.text,instance,mesh,joint,
                                         {values[0],values[1],values[2]});
        if(!screen)return false;
        result.components=4;
        result.numbers[0]=screen->x; result.numbers[1]=screen->y;
        result.numbers[2]=screen->depth; result.numbers[3]=screen->inside?1:0;
        return true;
    }
