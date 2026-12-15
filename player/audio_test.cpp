// SPDX-License-Identifier: MIT
#include "host.hpp"
#include "action_audio.hpp"
using namespace domiro;
int main(){
    player::SpatialAudio a;
    Camera camera;
    camera.eye={0,0,0}; camera.target={0,0,-1};
    auto mix=[&](){return a.mix(CameraView(camera,{100,100}).projection_rows());};
    auto power=[&](){auto out=mix();return out[0]*out[0]+out[1]*out[1];};
    if(std::abs(power()-1)>1e-6)return 1;
    a.position={2,0,0};if(mix()[0]!=0 || mix()[1]!=.5f)return 2;
    camera.target.z=1;if(mix()[0]!=.5f || mix()[1]!=0)return 3;
    a.strength=0;if(std::abs(power()-.25)>1e-6 || mix()[0]!=mix()[1])return 4;
    a.unitSize=2;a.maxDistance=4;if(std::abs(power()-.25)>1e-6)return 5;
    a.position={0,0,4};if(power()!=0)return 6;
    a.position={0,0,5};if(power()!=0)return 7;
}
