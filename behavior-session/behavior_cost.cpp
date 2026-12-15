// SPDX-License-Identifier: MIT
#include "scene_behavior.hpp"
#include "native_motion.hpp"
#include "domiro_native_scene.hpp"
#include "behavior_digest.hpp"
#include "package_verification.hpp"
#include "fixture_component.hpp"
#include "cost_fixture.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace {
using namespace domiro;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using U64 = std::uint64_t;
constexpr double dt = 1.0 / 60.0;
constexpr unsigned warm = 128, measured = 2000, cold = 12, idleMs = 300;
using Positions = std::array<std::array<double, 3>, 2>;
constexpr Positions initial{{{3,4,0}, {3,4,0}}};

void need(bool condition, const char* why) { if (!condition) throw std::runtime_error(why); }
U64 ns(Clock::duration d) { return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count(); }
Json distribution(std::vector<U64> data) {
    std::sort(data.begin(), data.end());
    return {{"samples", data.size()}, {"p50Ns", data[(50 * data.size() + 99) / 100 - 1]},
            {"p99Ns", data[(99 * data.size() + 99) / 100 - 1]}};
}
#ifdef _WIN32
U64 units(FILETIME f) { return (U64(f.dwHighDateTime) << 32) | f.dwLowDateTime; }
#endif
std::optional<U64> resident() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS p{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &p, sizeof(p))) return p.WorkingSetSize;
#else
    std::ifstream f("/proc/self/statm"); U64 pages = 0, rss = 0;
    const auto page = sysconf(_SC_PAGESIZE);
    if (f >> pages >> rss && page > 0) return rss * page;
#endif
    return {};
}
std::optional<U64> processCpuNs() {
#ifdef _WIN32
    FILETIME a{}, b{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &a, &b, &kernel, &user)) return (units(kernel) + units(user)) * 100;
#else
    timespec ts{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0) return U64(ts.tv_sec) * 1000000000 + ts.tv_nsec;
#endif
    return {};
}
struct SystemCpu { U64 total, idle; };
std::optional<SystemCpu> systemCpu() {
#ifdef _WIN32
    FILETIME idle{}, kernel{}, user{};
    if (GetSystemTimes(&idle, &kernel, &user)) return SystemCpu{units(kernel)+units(user), units(idle)};
#else
    std::ifstream f("/proc/stat"); std::string cpu;
    U64 user, nice, kernel, idle, wait, irq, sirq, steal;
    if (f >> cpu >> user >> nice >> kernel >> idle >> wait >> irq >> sirq >> steal && cpu == "cpu")
        return SystemCpu{user+nice+kernel+idle+wait+irq+sirq+steal, idle+wait};
#endif
    return {};
}
Json optional(std::optional<U64> v) { return v ? Json(*v) : Json(nullptr); }
std::optional<U64> elapsed(std::optional<U64> a, std::optional<U64> b) {
    return a && b && *b >= *a ? std::optional<U64>(*b-*a) : std::nullopt;
}
Json idle() {
    const auto systemStart = systemCpu(); const auto cpuStart = processCpuNs(); const auto start = Clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(idleMs));
    const auto wall = ns(Clock::now()-start); const auto cpu = elapsed(cpuStart, processCpuNs()); const auto end = systemCpu();
    Json busy = nullptr;
    if (systemStart && end && end->total > systemStart->total && end->idle >= systemStart->idle &&
        end->idle-systemStart->idle <= end->total-systemStart->total)
        busy = 100.0 * (1.0 - double(end->idle-systemStart->idle)/double(end->total-systemStart->total));
    return {{"wallNs",wall}, {"processCpuNs",optional(cpu)},
            {"processPercentOfOneCore",cpu && wall ? Json(100.0*double(*cpu)/wall) : Json(nullptr)}, {"systemBusyPercent",busy}};
}

struct Frame {
    Positions positions = initial;
    U64 ticks = 0, committed = 0;
    virtual ~Frame() = default;
    virtual void step() = 0;
    virtual Json probe() { return nullptr; }
};
struct Direct final : Frame {
    void step() override { positions[0][0] += 60*dt; positions[1][1] += 120*dt; ++ticks; committed += 2; }
};
struct NativeKernel final : Frame {
    native_frame::Scene scene{dt};
    const DomiroFrameHandle self = scene.add_model({3,4,0}), target = scene.add_model({3,4,0});
    NativeKernel(const std::filesystem::path& bin, bool cpp) {
        auto image = bin / (cpp ? cost_fixture::cpp_name : cost_fixture::c_name);
        need(std::filesystem::is_regular_file(std::filesystem::symlink_status(image)),"expected local fixture image");
        const auto canonical = std::filesystem::canonical(image);
        need(canonical.parent_path() == bin,"fixture image escaped build directory");
        const char* digest = cpp ? cost_fixture::cpp_sha : cost_fixture::c_sha;
        auto local = native_frame::load_module(canonical, [&](const auto& path, const auto* bytes, auto size) {
            return path == canonical && behavior::sha256(bytes,size) == digest;
        });
        scene.attach(local,self,{{"w",target,true}});
    }
    void step() override {
        const auto result = scene.fixed_step();
        need(result.callbacks == 1 && !result.rejected && result.writes_committed == 2,"native callbacks or writes mismatch");
        const auto a=scene.position(self).value(), b=scene.position(target).value();
        positions={{{a.x,a.y,a.z},{b.x,b.y,b.z}}}; ticks=result.tick; committed += result.writes_committed;
    }
};
Positions snapshot(const std::vector<BehaviorPosition>& rows) {
    need(rows.size() == 2 && rows[0].id == "self" && rows[1].id == "target","scene models mismatch");
    const auto a=rows[0].position, b=rows[1].position;
    return {{{a.x,a.y,a.z},{b.x,b.y,b.z}}};
}
struct NativeRelease final : Frame {
    NativeMotion state;
    NativeRelease(const std::filesystem::path& path, std::string_view manifest) : state(path,manifest) {
        need(state.active() && state.stepSeconds() == dt && snapshot(state.positions()) == initial,"release does not match fixture");
    }
    void step() override {
        need(state.advance(dt) && state.ticks()==ticks+1,"NativeMotion failed fixed step");
        const auto next=snapshot(state.positions());
        committed += unsigned(next[0]!=positions[0])+unsigned(next[1]!=positions[1]);
        positions=next; ticks=state.ticks();
    }
};
struct Js final : Frame {
    SceneBehavior state;
    Js(std::string_view source, const std::vector<DomiroBehaviorTrustedBytecode>& pair,
       const package_verification::BehaviorComponent& component)
        : state(source,pair,false,nullptr,nullptr,nullptr,{},&component) {
        need(state.stepSeconds() == dt && snapshot(state.positions())==initial,"JS release does not match fixture");
    }
    void step() override {
        need(state.advance(dt) && state.ticks()==ticks+1,"script session failed fixed step");
        const auto next=snapshot(state.positions());
        committed += unsigned(next[0]!=positions[0])+unsigned(next[1]!=positions[1]);
        positions=next; ticks=state.ticks();
    }
    Json probe() override {
        need(state.takeEffects().empty(),"spurious timed effects");
        need(state.enqueue("self","probe",{{"tag","parity"}}),"probe event rejected");
        const auto old=positions;
        step();
        auto effects=state.takeEffects();
        const Json args={{"tag","parity"},{"x",old[0][0]},{"y",old[1][1]}};
        need(effects.size()==1 && effects[0].model=="self" && effects[0].action=="observed" && effects[0].args==args,
            "script probe effect mismatch");
        return {{"model",effects[0].model},{"action",effects[0].action},{"args",effects[0].args}};
    }
};

void verify(const Frame& state, U64 tick) {
    const Positions expected{{{3.0+tick,4,0},{3,4.0+2*tick,0}}};
    need(state.ticks==tick && state.positions==expected && state.committed==tick*2,"tick, position or effect parity failure");
}

#if defined(__linux__)
extern "C" void domiro_cost_allocation_phase(unsigned) __attribute__((weak));
extern "C" U64 domiro_cost_allocation_total(unsigned, int) __attribute__((weak));
static void allocation_phase(unsigned phase) {
    if (domiro_cost_allocation_phase) domiro_cost_allocation_phase(phase);
}
// Only this opt-in test fixture needs named stack frames for DHAT attribution.
// These boundaries contain the same mount/step/verify operations as the normal benchmark.
#if defined(__GNUC__) && !defined(__clang__)
#define DOMIRO_COST_PHASE __attribute__((noipa))
#else
#define DOMIRO_COST_PHASE __attribute__((noinline))
#endif
template<class Mount>
DOMIRO_COST_PHASE std::unique_ptr<Frame> cost_alloc_mount(const Mount& mount) {
    auto state = mount();
    verify(*state, 0);
    return state;
}
DOMIRO_COST_PHASE void cost_alloc_warmup(Frame& state) {
    for (unsigned i = 0; i < warm; ++i) {
        state.step();
        verify(state, i + 1);
    }
}
DOMIRO_COST_PHASE void cost_alloc_steady(Frame& state, unsigned steps) {
    for (unsigned i = 0; i < steps; ++i) {
        state.step();
        verify(state, warm + i + 1);
    }
}
#undef DOMIRO_COST_PHASE
#endif
std::string readManifest(const std::filesystem::path& path) {
    need(std::filesystem::is_regular_file(std::filesystem::symlink_status(path)) &&
         std::filesystem::file_size(path) <= 1024*1024,"invalid benchmark release manifest");
    std::ifstream in(path,std::ios::binary);
    if (!in) throw std::runtime_error("cannot read benchmark manifest");
    return {std::istreambuf_iterator<char>(in),{}};
}
std::filesystem::path executable() {
#ifdef _WIN32
    std::wstring buf(32768,L'\0');
    const auto len=GetModuleFileNameW(nullptr,buf.data(),static_cast<DWORD>(buf.size()));
    need(len && len<buf.size(),"cannot locate benchmark executable"); buf.resize(len);
    return std::filesystem::canonical(buf);
#else
    return std::filesystem::canonical("/proc/self/exe");
#endif
}

int execute(int argc, char** argv) {
    need(argc==2 || argc==3,"usage: domiro-behavior-cost static|direct|native-c|native-cpp|js-source|js-item|js-bytecode|native-release <manifest>|js-release <manifest>");
    const std::string_view mode=argv[1];
    const auto bin=executable().parent_path();
    const bool jsMode=mode=="js-source" || mode=="js-item" || mode=="js-bytecode" || mode=="js-release";
    const bool releaseMode=mode=="native-release" || mode=="js-release";
#if defined(__linux__)
    const std::string_view phase = argc == 3 && !releaseMode ? argv[2] : "";
    const bool allocationPhases = phase == "--alloc-steady" || phase == "--alloc-control";
    need(!allocationPhases || mode != "static", "heap profiling requires a fixed-step fixture");
    need(releaseMode == (argc == 3 && !allocationPhases), "invalid benchmark options");
#else
    need(releaseMode==(argc==3),"only release modes take a manifest");
#endif
    Json doc={{"format","domiro.behavior.cost.observation/1"},{"mode",mode},{"warmupSteps",warm},
        {"sampleSteps",measured},{"fixedStepSeconds",dt}, {"logicalProcessors",std::thread::hardware_concurrency()},
#ifdef _WIN32
        {"platform","Windows"},{"residentDefinition","GetProcessMemoryInfo WorkingSetSize (bytes, shared pages included)"},
        {"systemCpuDefinition","GetSystemTimes; may cover current processor group only"},
#else
        {"platform","Linux"},{"residentDefinition","/proc/self/statm resident pages times sysconf page size"},
        {"systemCpuDefinition","/proc/stat aggregate; idle includes iowait"},
#endif
        {"profilerAttachedByHarness",false},{"renderOrIPC",false}};
    if(mode=="static") {
#ifdef _WIN32
        need(!GetModuleHandleW(L"domiro-behavior-runtime.dll"),"unexpected static VM module");
        const auto leaf=L"domiro-behavior-runtime.dll";
#else
        const auto leaf="libdomiro-behavior-runtime.so";
#endif
        need(!std::filesystem::exists(bin/leaf),"static smoke must be staged without component");
        behavior::OptionalRuntime run;
        DomiroBehaviorRelease noScript{"b03-static",nullptr,0,nullptr,0};
        NativeMotion native({},R"({"format":"domiro.app/1"})");
        need(run.start(noScript) && !run.api() && !run.get() && !native.active() && !native.advance(dt),"static path ran a behavior");
        doc.update(Json{{"optionalRuntimeLoaded",false},{"nativeActive",false},{"ticks",native.ticks()},
                        {"residentBytes",optional(resident())},{"idle",idle()}});
    } else {
        std::vector<std::uint8_t> bytes;
        std::vector<DomiroBehaviorTrustedBytecode> pair;
        std::string fingerprint, sourceSha, bytecodeSha, manifest;
        const std::string_view source=mode=="js-item" ? cost_fixture::source_item : cost_fixture::source;
        std::filesystem::path app;
        package_verification::BehaviorComponent component;
        if (jsMode && !releaseMode) component=fixture::component(bin);
        if (releaseMode) {
            app = std::filesystem::canonical(argv[2]); manifest=readManifest(app);
            if(mode=="js-release") {
                const auto verified=package_verification::read(app,manifest,&component);
                need(verified && *verified==source,"verified release must contain exact cost workload bytes");
            }
        }
        if (mode=="js-bytecode") {
            const auto doc=Json::parse(cost_fixture::paired);
            const auto& b=doc.at("bindings").at(0);
            need(doc.at("format")=="domiro.behavior.bytecode/1" && doc.at("releaseId")=="b03-two-model-position-v1" &&
                 doc.at("bindings").size()==1 && b.at("model")=="self" && b.at("label")=="b03-workload.js","wrong local artifact");
            fingerprint=doc.at("buildFingerprint").get<std::string>(); sourceSha=b.at("sourceSha256").get<std::string>();
            bytecodeSha=b.at("bytecodeSha256").get<std::string>(); const auto hex=b.at("bytecodeHex").get<std::string>();
            need(!hex.empty() && hex.size()%2==0,"invalid generated bytecode");
            for(size_t i=0;i<hex.size();i+=2)bytes.push_back(std::stoul(hex.substr(i,2),nullptr,16));
            pair.push_back({fingerprint.c_str(),sourceSha.c_str(),bytecodeSha.c_str(),bytes.data(),bytes.size()});
        }
        auto mount=[&]() -> std::unique_ptr<Frame> {
            if (jsMode) return std::make_unique<Js>(source,pair,component);
            if (mode=="native-release") return std::make_unique<NativeRelease>(app,manifest);
            if (mode=="native-c" || mode=="native-cpp") return std::make_unique<NativeKernel>(bin,mode=="native-cpp");
            need(mode=="direct","unknown benchmark mode"); return std::make_unique<Direct>();
        };
#if defined(__linux__)
        if (allocationPhases) {
            const unsigned steps = phase == "--alloc-steady" ? measured : 0;
            allocation_phase(1);
            auto state = cost_alloc_mount(mount);
            allocation_phase(2);
            cost_alloc_warmup(*state);
            allocation_phase(3);
            cost_alloc_steady(*state, steps);
            allocation_phase(0);
            std::array<std::array<U64, 2>, 4> counters{};
            if (domiro_cost_allocation_total)
                for (unsigned i=0;i<counters.size();++i)
                    counters[i] = {domiro_cost_allocation_total(i, 0), domiro_cost_allocation_total(i, 1)};
            verify(*state, warm + steps);
            const Json parity = {{"ticks",state->ticks},{"positionEffects",state->committed},
                {"positions",state->positions},{"jsActionProbe",state->probe()}};
            std::cout << Json{{"format","domiro.behavior.cost.allocation-fixture/1"},{"mode",mode},
                {"warmupSteps",warm},{"sampleSteps",steps},{"pairedBytecodeFromLocalCompiler",!pair.empty()},
                {"counterBeforeProbe",domiro_cost_allocation_total ? Json(counters) : Json(nullptr)},
                {"renderOrIPC",false},{"parity",parity}}.dump() << '\n';
            return 0;
        }
#endif
        std::vector<U64> mountTimes, samples, overhead;
        mountTimes.reserve(cold); samples.reserve(measured); overhead.reserve(measured);
        const auto before=resident(); auto from=Clock::now(); auto state=mount();
        const U64 first=ns(Clock::now()-from); const auto mounted=resident(); verify(*state,0);
        for(unsigned i=0;i<warm;++i){state->step();verify(*state,i+1);}
        const auto warmed=resident();
        for(unsigned i=0;i<measured;++i){
            from=Clock::now();state->step();samples.push_back(ns(Clock::now()-from));verify(*state,warm+i+1);
        }
        const auto parity=Json{{"ticks",state->ticks},{"positionEffects",state->committed},{"positions",state->positions},
            {"jsActionProbe",state->probe()}};
        const auto cpuStart=processCpuNs();from=Clock::now();
        for(unsigned i=0;i<measured;++i)state->step();
        const auto activeWall=ns(Clock::now()-from);
        const auto cpuEnd=elapsed(cpuStart,processCpuNs());
        verify(*state,warm+2*measured+unsigned(jsMode));
        const auto idleWindow=idle(); state.reset();
        for(unsigned i=0;i<cold;++i){from=Clock::now();auto fresh=mount();mountTimes.push_back(ns(Clock::now()-from));verify(*fresh,0);}
        for(unsigned i=0;i<measured;++i){from=Clock::now();overhead.push_back(ns(Clock::now()-from));}
        const Json delta=before && warmed ? Json(std::int64_t(*warmed)-std::int64_t(*before)) : Json(nullptr);
        doc.update(Json{{"firstProcessMountNs",first},{"repeatMount",distribution(mountTimes)},
            {"fixedStep",distribution(samples)},{"emptyClockPair",distribution(overhead)},
            {"activeUntimedPass",{{"steps",measured},{"wallNs",activeWall},{"processCpuNs",optional(cpuEnd)},
                {"processCpuNsPerStep",cpuEnd ? Json(double(*cpuEnd)/measured) : Json(nullptr)}}},
            {"memory",{{"baselineBytes",optional(before)},{"postMountBytes",optional(mounted)},
                       {"postWarmupBytes",optional(warmed)},{"warmupDeltaBytes",delta}}},
            {"idle",idleWindow},{"parity",parity},{"verifiedReleaseGrant",releaseMode},
            {"pairedBytecodeFromLocalCompiler",!pair.empty()}});
        if (jsMode) {
            const unsigned callsPerStep = mode == "js-item" ? 4 : 2;
            doc["fixtureJsSceneCalls"] = {{"perFixedStep",callsPerStep},{"perMeasuredPass",callsPerStep*measured},
                {"basis","declared readPositions/writePositions calls per verified fixture step; excludes event probe and host-side hooks"}};
        }
    }
    std::cout << doc.dump() << '\n';
    return 0;
}
}
int main(int argc,char** argv) {
    try {return execute(argc,argv);} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
