// SPDX-License-Identifier: MIT
#include "live.hpp"
#include <iostream>

using namespace domiro;
using namespace domiro::player;

int main(int argc,char** argv) try {
    check(argc==2,"usage: domiro-joint-projection-smoke app.manifest.json");
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    std::ifstream stream(manifest,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(stream),{}};
    const auto doc=Json::parse(bytes);
    const auto cfg=config(doc);
    Live live(manifest.parent_path(),doc,cfg);
    // Static release verification checks the exact authored source/component closure.
    package_verification::BehaviorComponent component;
    const auto source=package_verification::read(manifest,bytes,&component);
    check(source.has_value(),"missing packed behavior source");
    live.mountBehavior(*source,{},false,&component);
    const auto step=[&](double x,double y,double otherX,double otherY,double chainY){
        live.behavior->fixedStep();
        const auto effects=live.behavior->takeEffects();
        check(effects.size()==1 && effects.front().action=="observe","projection callbacks did not publish exactly one observation");
        const auto& got=effects.front().args;
        const auto expect=[&](const char* key,double n){
            if(std::abs(got.at(key).get<double>()-n)>=1e-5)
                throw std::runtime_error(std::string("wrong viewport DIP: ")+key);
        };
        expect("x",x); expect("y",y); expect("otherX",otherX); expect("otherY",otherY);
        expect("chainY",chainY);
    };
    step(100,50,125,50,50);
    const auto t=Clock::now();
    live.scene.play("animated","swing",false,t);
    live.scene.update(t+std::chrono::seconds(1));
    for(int i=1;i<=18;++i) live.scene.update(t+std::chrono::seconds(1)+std::chrono::milliseconds(i*17));
    const auto chain=live.scene.worldAnchor("ungranted","jp-witness.mesh.json","tip",{});
    check(chain.y<-.05f,"passive chain did not move from its sampled pose");
    live.views.activate("main","pan");
    step(75,25,100,50,50-25*double(chain.y));
    live.views.setExtent("main",{600,300},2);
    step(112.5,37.5,150,75,75-37.5*double(chain.y));
    live.views.setExtent("main",{0,0},1);
    live.behavior->fixedStep();
    check(live.behavior->takeEffects().empty(),"projection did not respect unavailable viewport metrics");
    std::cout<<"public scene.project: authorized script, exact sibling/mesh, sampled and composed poses, active camera and viewport DPI\n";
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
