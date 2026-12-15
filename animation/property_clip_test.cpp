// SPDX-License-Identifier: MIT
#include "property_clip.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace domiro::animation;
constexpr std::string_view source = R"json([
  {"id":"entry","duration":4,"tracks":[
    {"target":{"kind":"model.rotation","id":"door","triangleOffset":2,"triangleCount":5,"pivot":[1,2,3],"basis":[0,-1,0,1,0,0,0,0,1],"parentBasis":[1,0,0,0,1,0,0,0,1]},
     "keys":[{"time":0,"value":[0,0,0,1]},{"time":2,"value":[0,0,-0.7071067811865476,-0.7071067811865476]}]},
    {"target":{"kind":"material.opacity","id":"materials/glass.json","slot":1},"interpolation":"step",
     "keys":[{"time":0,"value":1},{"time":1.5,"value":0.25},{"time":4,"value":0}]},
    {"target":{"kind":"panel.position","id":"info"},"interpolation":"linear",
     "keys":[{"time":0,"value":[20,-4]},{"time":2,"value":[0,4]}]},
    {"target":{"kind":"panel.scale","id":"info"},
     "keys":[{"time":0,"value":[1,2]},{"time":2,"value":[3,1]}]},
    {"target":{"kind":"panel.rotation","id":"info","node":"caption"},
     "keys":[{"time":0,"value":0},{"time":2,"value":720}]},
    {"target":{"kind":"panel.position","id":"bubble","space":"travel"},
     "keys":[{"time":0,"value":[0,1]},{"time":2,"value":[1,0]}]},
    {"target":{"kind":"material.uniform","id":"materials/glass.json","slot":1,"name":"amount","components":1},
     "keys":[{"time":0,"value":-2},{"time":2,"value":2}]},
    {"target":{"kind":"material.uniform","id":"materials/glass.json","slot":1,"name":"amount","components":1,"instance":"first"},
     "keys":[{"time":0,"value":0.25}]},
    {"target":{"kind":"material.uniform","id":"materials/glass.json","slot":1,"name":"palette","components":4},
     "keys":[{"time":0,"value":[0,1,0,0.5]},{"time":2,"value":[1,0,1,0]}]}
  ]}
])json";

void expect(bool valid, const char* reason) {
    if (!valid) throw std::runtime_error(reason);
}

void near(double actual, double expected, const char* reason) {
    expect(std::abs(actual-expected) < 1e-10,reason);
}

template<class F> void rejects(F operation) {
    try { operation(); }
    catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("invalid property clip accepted");
}

void samples() {
    const auto clips = parsePropertyClips(std::string(source));
    const auto& clip = clips.at(0);
    const auto& target = std::get<PropertyModelTarget>(clip.targets().at(0).metadata);
    expect(target.triangleOffset == 2 && target.triangleCount == 5 && target.basis[1] == -1,
           "model target did not preserve rotation basis and exact range");
    std::vector<PropertyValue> left,right;
    clip.sample(1,Playback::Clamp,left);
    const auto midpoint = std::get<Quaternion>(left.at(0));
    const auto p = Mat4::fromTRS({{},midpoint}).transformPoint({1,0,0});
    near(p.x,std::sqrt(0.5),"door lost shortest-arc rotation midpoint x");
    near(p.y,std::sqrt(0.5),"door lost shortest-arc rotation midpoint y");
    near(std::get<double>(left.at(1)),1,"step ramp interpolated prematurely");
    const auto offset = std::get<std::array<double,2>>(left.at(2));
    near(offset[0],10,"panel x did not interpolate");
    near(offset[1],0,"panel y did not interpolate");
    near(std::get<std::array<double,2>>(left.at(3))[1],1.5,"panel scale lost anisotropic interpolation");
    near(std::get<double>(left.at(4)),360,"panel lost authored full rotations");
    near(std::get<std::array<double,2>>(left.at(5))[0],.5,"panel travel lost normalized interpolation");
    near(std::get<PropertyUniformValue>(left.at(6)).data[0],0,"shared scalar lost linear interpolation");
    near(std::get<PropertyUniformValue>(left.at(7)).data[0],.25,"occurrence scalar lost its independent sample");
    const auto palette=std::get<PropertyUniformValue>(left.at(8)).data;
    expect(palette==std::array<double,16>{.5,.5,.5,.25},"vec4 uniform was not interpolated componentwise");
    clip.sample(1.5,Playback::Clamp,right);
    near(std::get<double>(right.at(1)),0.25,"step missed its exact boundary");
    near(std::get<double>(left.at(1)),1,"sampling another playback changed first output");
    clip.sample(5,Playback::Clamp,left);
    near(std::get<double>(left.at(1)),0,"clamp missed the final key");
    near(std::get<std::array<double,2>>(left.at(2))[1],4,"last panel key did not hold after its time");
    clip.sample(4,Playback::Loop,right);
    near(std::get<double>(right.at(1)),1,"loop seam did not reset to first key");
    clip.sample(6,Playback::Loop,left);
    near(std::get<double>(left.at(1)),0.25,"loop did not wrap elapsed time");
    clip.sample(-1,Playback::Clamp,left);
    near(std::get<std::array<double,2>>(left.at(2))[1],-4,"negative clamp did not start at zero");
    rejects([&] { clip.sample(std::numeric_limits<double>::infinity(),Playback::Clamp,left); });
    near(std::get<double>(left.at(1)),1,"invalid clock mutated last sample");
    std::cout << "property clips: door midpoint=(" << p.x << ',' << p.y << "), stepped opacity and DIP interpolation\n";
}

void validation() {
    const auto rejectsEdit = [](std::string_view old, std::string_view replacement) {
        std::string input(source);
        input.replace(input.find(old),old.size(),replacement);
        rejects([&] { parsePropertyClips(input); });
    };
    rejects([] { parsePropertyClips("[]"); });
    rejectsEdit("\"duration\":4","\"duration\":0");
    rejectsEdit("\"duration\":4","\"duration\":3601");
    rejectsEdit("\"time\":0","\"time\":0.1");
    rejectsEdit("\"time\":2","\"time\":0");
    rejectsEdit("\"time\":2","\"time\":5");
    rejectsEdit("[0,0,0,1]","[0,0,0,2]");
    rejectsEdit("\"value\":0.25","\"value\":1.5");
    rejectsEdit("[20,-4]","[20,-16385]");
    rejectsEdit("[1,2]","[0,2]");
    rejectsEdit("\"value\":720","\"value\":360001");
    rejectsEdit("\"value\":[0,1]","\"value\":[0,1.1]");
    rejectsEdit("\"node\":\"caption\"","\"node\":\"caption\",\"space\":\"travel\"");
    rejectsEdit("\"space\":\"travel\"","\"space\":\"relative\"");
    rejectsEdit("\"panel.position\"","\"panel.offset\"");
    rejectsEdit("\"slot\":1","\"slot\":0");
    rejectsEdit("[0,-1,0,1,0,0,0,0,1]","[0,-1,0,1,0,0,0,0,-1]");
    rejectsEdit("\"step\"","\"spline\"");
    rejectsEdit("\"material.opacity\"","\"reflected.property\"");
    rejectsEdit("\"slot\":1","\"slot\":1,\"mesh\":\"wrong\"");
    auto second = std::string(source.substr(source.find('{'),source.rfind('}')-source.find('{')+1));
    second.replace(second.find("entry"),5,"exit");
    std::string repeated(source.substr(0,source.rfind(']')));
    repeated += ',' + second + ']';
    const auto clips=parsePropertyClips(repeated);
    expect(clips.size()==2&&clips[1].targets()[2].id==clips[0].targets()[2].id,
           "sequential clips could not reuse the same actual target");
    rejectsEdit("\"kind\":\"panel.position\",\"id\":\"bubble\",\"space\":\"travel\"",
                "\"kind\":\"panel.position\",\"id\":\"info\",\"space\":\"travel\"");
    rejectsEdit("\"name\":\"palette\",\"components\":4","\"name\":\"palette\",\"components\":5");
    rejectsEdit("[0,1,0,0.5]","[0,1,0]");
    rejectsEdit("\"value\":-2","\"value\":[-2]");
    rejectsEdit("\"value\":-2","\"value\":1e-100");
    rejectsEdit(",\"instance\":\"first\"","");

    const auto& targets=clips.front().targets();
    const double offset[]{20,-4};
    expect(std::get<std::array<double,2>>(parsePropertyValue(targets[2],offset,2))==std::array<double,2>{20,-4},
           "script input changed the authored DIP unit");
    rejects([&]{parsePropertyValue(targets[5],offset,2);}); // Same values invalid in travel space.
    rejects([&]{parsePropertyValue(targets[2],offset,1);});
    const double negativeScale[]{1,-1};
    rejects([&]{parsePropertyValue(targets[3],negativeScale,2);});
    const double tiny[]{1e-100};
    rejects([&]{parsePropertyValue(targets[6],tiny,1);});
    const double nan[]{std::numeric_limits<double>::quiet_NaN()};
    rejects([&]{parsePropertyValue(targets[1],nan,1);});
    const auto integer=parsePropertyTarget(R"({"kind":"shader.uniform","host":"shaderGlobal","id":"project","name":"code","components":1,"scalar":"int"})");
    const auto flag=parsePropertyTarget(R"({"kind":"shader.uniform","host":"shaderGlobal","id":"project","name":"enabled","components":1,"scalar":"bool"})");
    const double large[]{16777217}, minimum[]{-2147483648.0}, overflow[]{2147483648.0}, fraction[]{0.5};
    const auto exact=[&](const double* x){
        return std::get<PropertyUniformValue::Ints>(std::get<PropertyUniformValue>(parsePropertyValue(integer,x,1)).discrete)[0];
    };
    expect(exact(large)==16777217&&exact(minimum)==INT32_MIN,"script lost signed int32 precision");
    const bool disabled[]{false};
    expect(!std::get<PropertyUniformValue::Bools>(std::get<PropertyUniformValue>(parsePropertyValue(flag,disabled,1)).discrete)[0],
           "script boolean was not preserved as a primitive");
    rejects([&]{parsePropertyValue(integer,overflow,1);});
    rejects([&]{parsePropertyValue(integer,fraction,1);});
    rejects([&]{parsePropertyValue(integer,disabled,1);});
    rejects([&]{parsePropertyValue(flag,large,1);});
    auto vector = integer, mask = flag;
    std::get<PropertyUniformTarget>(vector.metadata).components=3;
    std::get<PropertyUniformTarget>(mask.metadata).components=3;
    const double mixed[]{16777216,16777217,-2147483648.0};
    const bool enabled[]{true,false,true};
    expect(std::get<PropertyUniformValue::Ints>(std::get<PropertyUniformValue>(parsePropertyValue(vector,mixed,3)).discrete)
        == PropertyUniformValue::Ints{16777216,16777217,INT32_MIN,0},"script ivec lanes lost precision or order");
    expect(std::get<PropertyUniformValue::Bools>(std::get<PropertyUniformValue>(parsePropertyValue(mask,enabled,3)).discrete)
        == PropertyUniformValue::Bools{true,false,true,false},"script bvec lanes lost order");
    rejects([&]{parsePropertyValue(vector,mixed,2);});
    rejects([&]{parsePropertyValue(mask,mixed,3);});
    const auto uvec=parsePropertyTarget(R"({"kind":"shader.uniform","host":"shaderGlobal","id":"project","name":"words","components":4,"scalar":"uint"})");
    const double words[]{4294967295.0,2147483648.0,16777217,0};
    const auto exactWords=PropertyUniformValue::UInts{0xffffffffu,0x80000000u,16777217,0};
    expect(std::get<PropertyUniformValue::UInts>(std::get<PropertyUniformValue>(parsePropertyValue(uvec,words,4)).discrete)
        == exactWords,"script uvec lanes lost precision or order");
    const auto& u=std::get<PropertyUniformTarget>(uvec.metadata);
    expect(std::get<PropertyUniformValue::UInts>(parseUniformValue(u,"[4294967295,2147483648,16777217,0]").discrete)
        == exactWords,"packed uvec lanes lost precision or order");
    rejects([&]{parseUniformValue(u,"[4294967296,0,0,0]");});
    rejects([&]{parseUniformValue(u,"[0,-1,0,0]");});
    rejects([&]{parseUniformValue(u,"[0,0,0.5,0]");});
    rejects([&]{parsePropertyValue(uvec,words,3);});
    const auto matrix=parsePropertyTarget(R"({"kind":"shader.uniform","host":"shaderGlobal","id":"project","name":"basis","components":3,"columns":3})");
    const double columns[]{1,-.25,0,.75,1,0,0,0,1};
    const auto sample=std::get<PropertyUniformValue>(parsePropertyValue(matrix,columns,9));
    expect(sample.data[1]==-.25&&sample.data[3]==.75,"matrix binding transposed off-diagonal entries");
    rejects([&]{parsePropertyValue(matrix,columns,3);});
    rejects([&]{parsePropertyTarget(R"({"kind":"material.uniform","id":"swatch","slot":1,"name":"basis","instance":"left","components":3,"columns":3})");});
    rejects([&]{parsePropertyTarget(R"({"kind":"shader.uniform","host":"shaderGlobal","id":"project","name":"basis","components":4,"columns":3})");});
}

void lightValues(){
    const auto dir=parsePropertyTarget(R"({"kind":"light.direction","id":"fill"})");
    const double components[]{0,2,0};
    expect(std::get<std::array<double,3>>(parsePropertyValue(dir,components,3))==std::array<double,3>{0,1,0},
        "direction script edits must normalize");
    const double zero[]{0,0,0};
    rejects([&]{parsePropertyValue(dir,zero,3);});
    rejects([&]{parsePropertyValue(dir,components,2);});
    const auto position=parsePropertyTarget(R"({"kind":"light.position","id":"fill"})");
    const double outside[]{0,0,1e39};
    rejects([&]{parsePropertyValue(position,outside,3);});
    const auto clips=parsePropertyClips(R"([{"id":"turn","duration":2,"tracks":[
      {"target":{"kind":"light.direction","id":"fill"},"keys":[{"time":0,"value":[2,0,0]},{"time":2,"value":[0,4,0]}]}
    ]}])");
    std::vector<PropertyValue> sampled;
    clips.front().sample(1,Playback::Clamp,sampled);
    const auto middle=std::get<std::array<double,3>>(sampled.front());
    near(middle[0],std::sqrt(.5),"direction interpolation did not normalize at midpoint");
    near(middle[1],middle[0],"equivalent angular keys must bisect even with different input lengths");
    rejects([]{parsePropertyClips(R"([{"id":"turn","duration":2,"tracks":[
      {"target":{"kind":"light.direction","id":"fill"},"keys":[{"time":0,"value":[0,0,1]},{"time":2,"value":[0,0,-1]}]}
    ]}])");});
}
void cameraOrbit(){
    const auto clips=parsePropertyClips(R"([{"id":"arc","duration":2,"tracks":[
      {"target":{"kind":"camera.view","id":"cinema","projection":"perspective"},"keys":[
        {"time":0,"value":[0,1,0,0,0,0,1,5,60]},{"time":2,"value":[2,1,0,0,1,0,0,3,40]}]}]}])");
    std::vector<PropertyValue> values;
    clips.front().sample(1,Playback::Clamp,values);
    const auto& pose=std::get<CameraPose>(values.at(0));
    near(pose.rotation.y,std::sqrt(.5),"orbit did not rotate around focus");
    near(pose.distance,4,"half-turn must not cross the focus");
    near(pose.focus[0],1,"animated focus");
    near(pose.size,50,"animated field of view");
    rejects([]{parsePropertyClips(R"([{"id":"bad","duration":1,"tracks":[
      {"target":{"kind":"camera.view","id":"cinema","projection":"perspective"},
       "keys":[{"time":0,"value":[0,0,0,0,0,0,1,2,180]}]}]}])");});
}
} // namespace

int main() {
    try { samples(); validation(); lightValues(); cameraOrbit(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
