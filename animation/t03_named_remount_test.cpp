// SPDX-License-Identifier: MIT
#include "behavior_loader.hpp"
#include "../behavior-session/fixture_component.hpp"
#include <iostream>
#include <string_view>

int main(int, char** argv) {
    using domiro::behavior::OptionalRuntime;
    DomiroJsError error{};
    const DomiroBehaviorModel models[] = {{"table", {2,0,0}}, {"observer", {0,0,0}}};
    const char* refs[] = {"table"};
    const DomiroBehaviorBinding observer{"observer", "t03-observer.js", R"JS(
        (self, [table]) => {
            let ticks = 0;
            return (scene) => {
                ++ticks;
                if (ticks === 1) {
                    scene.writePositions([[table, 3, 0, 0]]);
                } else if (ticks === 2) {
                    try { scene.writePositions([[self, -1, 0, 0], [table, -2, 0, 0]]); }
                    catch (error) {
                        if (!(error instanceof ReferenceError) || !error.message.includes('stale model handle')) throw error;
                        return;
                    }
                    throw Error('stale handle accepted');
                } else if (ticks === 3) {
                    scene.writePositions([[table, -3, 0, 0]]);
                }
            };
        }
    )JS", refs, 1, nullptr};
    const DomiroBehaviorRelease release{"t03-lifecycle", models, 2, &observer, 1};
    const auto component = domiro::fixture::component(std::filesystem::canonical(argv[0]).parent_path());
#ifdef DOMIRO_TEST_CEF
    domiro::fixture::WebScope web(component);
#endif
    OptionalRuntime runtime;
    if (!runtime.start(release, &error, &component)) { std::cerr << error.message << '\n'; return 1; }
    const auto* api = runtime.api();
    auto* run = runtime.get();
    DomiroJsPosition p{};
    const auto at = [&](const char* id, double x) { return api->position(run, id, &p) && p.x == x && p.y == 0 && p.z == 0; };
    if (!api->step(run, 0.25, &error) || !at("table", 3) || !api->unmount_model(run, "table") ||
        api->position(run, "table", &p) || api->unmount_model(run, "table")) return 2;
    const DomiroBehaviorModel replacement{"table", {100,0,0}};
    constexpr auto mover = "self => scene => { const [[x]] = scene.readPositions([self]); scene.writePositions([[self,x+10,0,0]]); }";
    const DomiroBehaviorBinding binding{"table", "t03-replacement.js", mover, nullptr, 0, nullptr};
    if (!api->mount_model(run, &replacement, &error) || !api->attach_trusted(run, &binding, &error) || !at("table", 100)) return 3;
    if (!api->step(run, 0.25, &error) || !at("observer", 0) || !at("table", 110)) return 4;
    if (api->step(run, 0.25, &error) ||
        std::string_view(error.message).find("stale model handle") == std::string_view::npos || !at("table", 110)) return 5;
    if (!api->unmount_model(run, "observer") || !api->step(run, 0.25, &error) || !at("table", 120)) return 6;
    std::cout << "T03 named BehaviorRun: table=3 -> unavailable -> table=100 -> 110; stale write rejected and 110 retained; next valid tick=120\n";
}
