// SPDX-License-Identifier: MIT
// Diagnostic, not the public renderer: run the packaging Player's Live draw
// path without an HWND, advancing the original authored clip on a fixed clock.
#include "live.hpp"
#include <chrono>
#include <fstream>
#include <iostream>

using namespace domiro;
using namespace domiro::player;

int wmain(int argc, wchar_t** argv) try {
    check(argc == 3, "usage: probe app.manifest.json output-dir");
    const auto manifest = std::filesystem::canonical(argv[1]);
    const std::filesystem::path out = argv[2];
    std::ifstream input(manifest, std::ios::binary);
    const auto m = Json::parse(input);
    check(m.at("projectId") == "fixture.paper-lantern", "expected Paper Lantern fixture");
    const auto cfg = config(m);
    Live live(manifest.parent_path(), m, cfg);
    const auto draw = [&] { return live.draw(cfg.width, cfg.height, true); };
    const auto begin = Clock::now();
    live.scene.play("lantern", "sway", false, begin);
    Json poses = Json::array();
    for (int i = 0; i <= 96; ++i) {
        const auto dt = std::chrono::duration<double>(i / 60.0);
        live.scene.update(begin + std::chrono::duration_cast<Clock::duration>(dt));
        const auto frame = draw();
        const auto settled = !live.temporalPending(cfg);
        if (i == 0 || i == 8 || i == 9 || i == 36 || i == 64 || i == 88 || i == 96) {
            write_tga(out / ("sway-" + std::to_string(i) + ".tga"), frame);
            poses.push_back({{"index", i}, {"seconds", dt.count()}, {"settled", settled}});
        }
    }
    const auto device = live.gpuSession->device();
    std::ofstream report(out / "sequence.json");
    report << Json{{"device", {render_backend_name(device.backend), device.vendor, device.renderer, device.version}},
                   {"fallbackReason", device.fallback_reason}, {"poses", poses}}.dump(2);
    report.close();
    check(bool(report), "failed to write sequence report");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
