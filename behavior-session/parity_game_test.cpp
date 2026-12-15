// SPDX-License-Identifier: MIT
#include "scene_behavior.hpp"
#include "behavior_digest.hpp"
#include "fixture_component.hpp"
#include "domiro_native_scene.hpp"
#include "parity_game_inputs.hpp"
#include <iostream>

namespace {
using namespace domiro;
using Json = nlohmann::json;
using Module = native_frame::Module;
constexpr int total_ticks = 96, per_second = 65536, tick_units = per_second / 64;
constexpr double dt = 1.0 / 64;
enum Slot { red, blue, ball, score };
constexpr const char* ids[] = {"red", "blue", "ball", "score"};
using Vec = std::array<int, 3>;
using Positions = std::array<Vec, 4>;
using Audit = std::array<int, 8>; // tick, red/blue score, ball x/owner/delay, pre-step pet x values

void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
Vec vec(double x, double y, double z) {
    const auto field = [](double v) {
        require(std::isfinite(v) && v >= -128 && v <= 128 && std::trunc(v) == v, "non-fixture coordinate");
        return static_cast<int>(v);
    };
    return {field(x), field(y), field(z)};
}
Positions initial(int seed) { return {{{-2,0,1}, {2,0,2}, {0,0,0}, {0,0,seed}}}; }
std::vector<int> chunks(int hz) {
    std::vector<int> result{0, tick_units/3, 0}; // presentation-only and sub-step callbacks
    const int target = total_ticks * tick_units;
    int elapsed = tick_units/3;
    if (!hz) {
        const int pattern[] = {0, 311, 714, 3*tick_units+7, 202, 1};
        for (int i = 0; elapsed < target; ++i) {
            const int chunk = (std::min)(target-elapsed, pattern[i%6]);
            result.push_back(chunk); elapsed += chunk;
        }
    } else {
        int frame = 1, last = 0;
        while (elapsed < target) {
            const int phase = frame++ * per_second / hz;
            const int chunk = (std::min)(phase-last, target-elapsed);
            result.push_back(chunk); elapsed += chunk; last = phase;
        }
    }
    return result;
}

struct Trace { std::vector<Audit> audits; std::vector<Positions> states; int idle_ticks = 0; };

class NativeGame {
public:
    NativeGame(const Module& module, int seed, bool reverse) {
        const auto begin = initial(seed);
        for (int i=0;i<4;++i) handles_[i]=scene_.add_model({double(begin[i][0]),double(begin[i][1]),double(begin[i][2])});
        const auto pet = [&](Slot slot) {scene_.attach(module,handles_[slot],{{"ball",handles_[ball],false},{"score",handles_[score],false}});};
        const auto referee = [&] {scene_.attach(module,handles_[ball],{{"red",handles_[red],false},{"blue",handles_[blue],false},{"score",handles_[score],true}});};
        if (reverse) {referee(); pet(blue); pet(red);} else {pet(red); pet(blue); referee();}
        trace.states.push_back(positions());
    }
    void advance(int units) {
        carry_ += units;
        while (carry_ >= tick_units) {
            carry_ -= tick_units;
            const auto previous = positions();
            const auto result = scene_.fixed_step();
            const auto next = positions();
            require(result.callbacks == 3 && result.rejected == 0 && result.tick == trace.states.size(), "native frame dispatch failed");
            if (previous[score][0]+previous[score][1] == 4) {
                require(next == previous && result.writes_committed == 0, "idle native callbacks wrote state");
                ++trace.idle_ticks;
            } else {
                trace.audits.push_back({int(result.tick),next[score][0],next[score][1],next[ball][0],next[ball][1],next[ball][2],previous[red][0],previous[blue][0]});
            }
            trace.states.push_back(next);
        }
    }
    Trace trace;
private:
    Positions positions() const {
        Positions result{};
        for (int i=0;i<4;++i) {
            auto p=scene_.position(handles_[i]).value();
            result[i]=vec(p.x,p.y,p.z);
        }
        return result;
    }
    native_frame::Scene scene_{dt};
    std::array<DomiroFrameHandle,4> handles_{};
    int carry_ = 0;
};

std::string request(int seed, bool reverse) {
    Json models = Json::array(), scripts = Json::array();
    const auto begin = initial(seed);
    for (int i=0;i<4;++i) {
        const int s = reverse ? 3-i : i;
        models.push_back({{"id",ids[s]},{"position",begin[s]}});
        if (s == score) continue;
        auto row = Json{{"model",ids[s]},{"label","parity_game.js"},{"source",parity_fixture::source},
            {"refs",s == ball ? Json{"red","blue","score"} : Json{"ball","score"}}};
        if (s == ball) row["capabilities"] = {{"events",Json::array()},{"actions",{"match.audit"}}};
        scripts.push_back(std::move(row));
    }
    return Json{{"format","domiro.behavior.input/1"},{"releaseId","b02-two-pet-local-fixture"},
        {"scene",{{"models",std::move(models)}}},{"behaviors",std::move(scripts)},
        {"fixedStep",{{"dt",dt},{"steps",0}}}}.dump();
}

class JsGame {
public:
    JsGame(int seed, bool reverse, const package_verification::BehaviorComponent& component)
        : scene_(request(seed, reverse), {}, false, nullptr, nullptr, nullptr, {}, &component) {}
    void advance(int units, const Trace& native) {
        scene_.advance(double(units) / per_second);
        const auto now=scene_.ticks();
        require(now+1==native.states.size(), "native and script clocks disagree on completed ticks");
        Positions actual{};
        for (const auto& row : scene_.positions()) {
            const auto index=std::find_if(ids,ids+4,[&](const char* id){return row.id==id;});
            require(index!=ids+4, "unexpected script model");
            actual[index-ids]=vec(row.position.x,row.position.y,row.position.z);
        }
        require(actual == native.states[now], "post-chunk position snapshot differs");
        const auto commands=scene_.takeEffects();
        require(audits_+commands.size()==native.audits.size(), "unexpected or missing script audit on fixed tick");
        for (const auto& effect : commands) {
            require(effect.model=="ball" && effect.action=="match.audit", "unexpected script audit origin");
            const auto& a=effect.args;
            const Audit row{a.at("tick"),a.at("red"),a.at("blue"),a.at("x"),a.at("owner"),a.at("delay"),a.at("ax"),a.at("bx")};
            require(row==native.audits[audits_++], "per-tick ball ownership/score trajectory differs");
        }
    }
    std::uint64_t ticks() const {return scene_.ticks();}
private:
    SceneBehavior scene_;
    std::size_t audits_ = 0;
};

Module load(const std::filesystem::path& executable, const char* leaf, const char* digest) {
    const auto file=executable.parent_path()/leaf;
    require(std::filesystem::is_regular_file(std::filesystem::symlink_status(file)), "fixture module is not a regular sibling");
    return native_frame::load_module(file,[&](const auto& path,const auto* bytes,std::size_t size){
        return path==file && behavior::sha256(bytes,size)==digest;
    });
}

Json witness(const Trace& trace, int seed) {
    require(trace.states.size()==total_ticks+1 && trace.idle_ticks>8, "match did not reach idle");
    std::vector<int> holders, goal_ticks, scoring_teams;
    int previous_owner=0, red_score=0, blue_score=0;
    for (const auto& row : trace.audits) {
        const auto [tick,a,b,x,owner,delay,ax,bx]=row;
        if (owner && owner != previous_owner) holders.push_back(owner);
        if (a != red_score || b != blue_score) {
            require((a-red_score)+(b-blue_score)==1 && owner==0 && x==0 && delay==2, "goal was not followed by reset");
            goal_ticks.push_back(tick); scoring_teams.push_back(a!=red_score ? 1 : 2);
        }
        previous_owner=owner; red_score=a; blue_score=b;
    }
    const int first = seed%2 ? 2 : 1;
    const std::vector<int> expected{first,3-first,first,3-first};
    const std::vector<int> expected_goals{9,20,31,42};
    require(trace.audits.size()>=2 && trace.audits[0][4]==0 && trace.audits[1][4]==first && goal_ticks==expected_goals &&
        holders==expected && scoring_teams==expected && red_score==2 && blue_score==2,
        "kickoff/possession/goal oracle mismatch");
    return {{"seed",seed},{"holders",holders},{"goalsAtTicks",goal_ticks},
        {"scoringTeams",scoring_teams},{"finalScore",{red_score,blue_score}},{"idleTicks",trace.idle_ticks},
        {"trajectory",trace.audits}};
}
}

int main(int argc,char** argv) {
    try {
        require(argc==1,"this executable only runs the bound local fixture");
        auto executable=std::filesystem::canonical(argv[0]);
        const auto component=fixture::component(executable.parent_path());
        const auto c=load(executable,parity_fixture::c_name,parity_fixture::c_sha);
        const auto cpp=load(executable,parity_fixture::cpp_name,parity_fixture::cpp_sha);
        std::array<Trace,2> baseline;
        for (int hz : {60,144,0}) {
            const bool reverse = hz==144;
            for (const auto& module : {c,cpp}) {
                NativeGame nativeA(module,2,reverse), nativeB(module,3,!reverse);
                JsGame jsA(2,reverse,component), jsB(3,!reverse,component);
                for (int units : chunks(hz)) {
                    const auto ticks=jsB.ticks();
                    nativeA.advance(units); jsA.advance(units,nativeA.trace);
                    require(jsB.ticks()==ticks,"another Run advanced without elapsed input");
                    nativeB.advance(units); jsB.advance(units,nativeB.trace);
                }
                for (int i=0; i<2; ++i) {
                    const auto& next=i ? nativeB.trace : nativeA.trace;
                    if (baseline[i].states.empty()) baseline[i]=next;
                    require(next.states==baseline[i].states && next.audits==baseline[i].audits,"scheduling or language changed reference trajectory");
                }
            }
        }
        const Json output={{"format","domiro.behavior.game-parity/1"},{"tickSeconds",dt},{"ticks",total_ticks},
            {"deliverySchedules",{"60 Hz equivalent","144 Hz equivalent","bursts and zero"}},
            {"paths",{"native frame SDK C","native frame SDK C++","QuickJS SceneBehavior"}},
            {"runs",Json::array({witness(baseline[0],2),witness(baseline[1],3)})},
            {"scope","headless fixture of shared fixed-step simulation, no desktop, IPC, CLI lifetime or authorization measurement"}};
        std::cout<<output.dump()<<'\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<"B02 parity: "<<e.what()<<'\n';
        return 1;
    }
}
