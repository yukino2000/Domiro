// SPDX-License-Identifier: MIT
#include "model_motion.hpp"
#include <iostream>

int main(){try{
    using namespace domiro;using namespace domiro::player;
    Json rows=Json::array(),ranges=Json::array();std::vector<Triangle> geometry(3);
    auto add=[&](std::string name,Json parent,int index,double origin){
        rows.push_back({{"id",name},{"parent",parent},{"triangleOffset",index},{"triangleCount",1}});
        ranges.push_back({{"id",name},{"translation",{origin,0,0}},{"triangleOffset",index},{"triangleCount",1}});
        for(auto& corner:geometry[index])corner.x=float(origin);
    };
    add("child","parent",0,3);add("other",nullptr,1,-3);add("parent",nullptr,2,2);
    Json m={{"hierarchy",rows},{"behaviorModels",ranges},{"behavior",Json::object()}};
    ModelMotion motion(m,3);std::vector<BehaviorPosition> js={{"child",{3.25,0,0}},{"other",{-3,0,0}},{"parent",{2,0,0}}};
    const std::vector<BehaviorPosition> native={{"parent",{2.5,0,0}}};
    motion.compose(geometry,&js,&native);motion.compose(geometry,&js,&native);
    const auto& draw=motion.geometry(geometry);check(draw[0][0].x==3.75&&draw[1][0].x==-3&&draw[2][0].x==2.5,"additive world delta or occurrence isolation failed");
    check(motion.addMotion({3,0,0},"child").x==3.75&&geometry[0][0].x==3,"socket diverged or bind geometry changed");
    RenderScene shaderScene;
    shaderScene.models = {{{1,0,0,3, 0,1,0,0, 0,0,1,0},0}, {{1,0,0,2, 0,1,0,0, 0,0,1,0},2}};
    motion.composeShaderFrames(shaderScene);
    check(shaderScene.models[0].world_from_model[3]==3.75 && shaderScene.models[1].world_from_model[3]==2.5,
          "shader model affine did not receive inherited behavior displacement");
    check(motion.hierarchy.matchesRange("child",0,1)&&!motion.hierarchy.matchesRange("child",1,1)&&!motion.hierarchy.matchesRange("missing",0,1),"another leaf could claim this occurrence's geometry");
    js[1].position=motion.observeGrab("other",1.25,0,0);
    check(js[1].position.x==-1.75,"grab position lost authored origin");
    for(auto& corner:geometry[1])corner.x=-1.75f;
    motion.compose(geometry,&js,&native);
    check(motion.geometry(geometry)[1][0].x==-1.75f&&motion.geometry(geometry)[0][0].x==3.75f,
          "reader reapplied grab translation or disturbed unrelated writers");
    js[0].position.x=3;
    motion.compose(geometry,&js,nullptr);
    check(motion.geometry(geometry)[0][0].x==3 && motion.geometry(geometry)[1][0].x==-1.75f,
          "return to the authored origin retained a stale inherited delta or lost a grabbed pose");
    bool rejected=false;m["hierarchy"][2]["parent"]="child";try{ModelMotion invalid(m,3);}catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"cyclic hierarchy accepted");std::cout<<"child=3.75 peer=-3 parent=2.5; bind, socket, replay and cycle passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
