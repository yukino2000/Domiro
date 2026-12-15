// SPDX-License-Identifier: MIT
#include "live.hpp"
#include "overlay_admission.hpp"
#include <chrono>
#include <fstream>
#include <iostream>

using namespace domiro;
using namespace domiro::player;
using Seconds = std::chrono::duration<double>;

int wmain(int argc, wchar_t** argv) try {
    const bool throughput = argc == 4 && std::wstring_view(argv[3]) == L"--throughput";
    check(argc == 3 || throughput, "usage: probe app.manifest.json output-dir [--throughput]");
    const auto manifest = std::filesystem::canonical(argv[1]);
    const std::filesystem::path output = argv[2];
    std::ifstream input(manifest, std::ios::binary);
    const auto m = Json::parse(input);
    const auto cfg = config(m);
    check(cfg.layer == "overlay" && cfg.width == 384 && cfg.height == 384, "expected packaged 384-DIP whale overlay");
    Live live(manifest.parent_path(), m, cfg);
    OverlayAdmission admission;
    auto render = [&] { return live.draw(cfg.width, cfg.height, true); };
    render();
    check(live.gpuSession != nullptr, "expected packaged material scene");
    const auto& device = live.gpuSession->device();
    std::cout << format_render_device(device);
    constexpr auto pickThreshold = 128;
    const auto ms = [](Time start, Time finish) {
        return std::chrono::duration<double, std::milli>(finish - start).count();
    };
    if (throughput) {
        // Identical animation times across builds; no wall-clock sleeps, window uploads
        // or disk I/O in samples. Save sparse *actual* BGRA and admission witnesses.
        check(!device.known_software, "throughput benchmark requires hardware rendering");
        constexpr int warm = 120, frames = 1200, stride = 120;
        struct Cost { double pose, draw, admission; };
        std::vector<Cost> costs;
        std::vector<std::pair<Frame, std::vector<std::uint8_t>>> witnesses;
        costs.reserve(frames);
        witnesses.reserve(frames / stride);
        const auto epoch = Clock::now();
        live.scene.play("whale", "idle", true, epoch);
        for (int i = -warm; i < frames; ++i) {
            const auto at = epoch + std::chrono::duration_cast<Clock::duration>(Seconds((i + warm) / 120.0));
            const auto a = Clock::now();
            live.scene.update(at);
            const auto b = Clock::now();
            auto frame = render();
            const auto c = Clock::now();
            const auto& mask = admission.build(frame, *live.currentCamera(cfg), live.scene.triangles(), live.overlayPickRanges);
            const auto d = Clock::now();
            if (i < 0) continue;
            costs.push_back({ms(a,b),ms(b,c),ms(c,d)});
            if (i % stride == 0) witnesses.emplace_back(std::move(frame), mask);
        }
        std::ofstream csv(output / "costs.csv");
        csv << "poseMs,drawReadbackMs,admissionMs\n";
        for (const auto& row : costs) csv << row.pose << ',' << row.draw << ',' << row.admission << '\n';
        csv.close();
        check(bool(csv), "cannot write throughput samples");
        for (std::size_t i = 0; i < witnesses.size(); ++i) {
            const auto prefix = "frame-" + std::to_string(i * stride);
            write_tga(output / (prefix + ".tga"), witnesses[i].first);
            const auto& mask = witnesses[i].second;
            check(mask.size() == witnesses[i].first.pixels.size(), "missing whale input coverage");
            std::ofstream out(output / (prefix + ".mask"), std::ios::binary);
            out.write(reinterpret_cast<const char*>(mask.data()), static_cast<std::streamsize>(mask.size()));
            out.close();
            check(bool(out), "cannot write admission witness");
        }
        const auto& counters = live.gpuSession->stats();
        std::cout << device.renderer << " (" << device.version << "), " << frames << " measured frames; "
                  << "lifetime total=" << counters.frames_rendered
                  << " gpu-projected=" << counters.scene_gpu_projection_frames
                  << " pose-uploads=" << counters.scene_pose_uploads << " UV-uploads=" << counters.scene_uv_uploads << '\n';
        return 0;
    }
    Json rows = Json::array();
    auto sample = [&](const std::string& name, unsigned count, auto pose) {
        std::vector<Frame> retained;
        retained.reserve(name == "rest" ? 1 : count);
        for (unsigned i = 0; i < count; ++i) {
            const auto start = Clock::now();
            pose(i);
            const auto posed = Clock::now();
            auto frame = render();
            const auto drawn = Clock::now();
            const auto& mask = admission.build(frame, *live.currentCamera(cfg), live.scene.triangles(), live.overlayPickRanges);
            const auto end = Clock::now();
            const auto admitted = std::count(mask.begin(), mask.end(), 1);
            check(admitted > 0 && !mask[0] && mask.size() == frame.pixels.size(), "missing scoped overlay mask or granted clear corner");
            for (std::size_t p = 0; p < mask.size(); ++p)
                check(!mask[p] || frame.pixels[p].a >= pickThreshold, "admitted low-alpha pixel");
            if (name != "rest" || i == 0)
                retained.push_back(std::move(frame));
            rows.push_back({{"phase", name}, {"poseMs", ms(start, posed)}, {"drawMs", ms(posed, drawn)},
                {"admissionMs", ms(drawn, end)}, {"totalMs", ms(start, end)}, {"admittedPixels", admitted}});
        }
        for (std::size_t i = 0; i < retained.size(); ++i)
            write_tga(output / (name + "-" + std::to_string(i) + ".tga"), retained[i]);
    };
    for (int i = 0; i < 8; ++i) {
        auto frame = render();
        admission.build(frame, *live.currentCamera(cfg), live.scene.triangles(), live.overlayPickRanges);
    }
    sample("rest", 30, [](unsigned) {});
    // A deterministic interval of the same authored idle clip that drives the
    // packaged slow turn. Both A/B use the same clip samples, pose/hair solver,
    // portrait camera, texture, resolution, and window admission geometry.
    const auto begin = Clock::now();
    live.scene.play("whale", "idle", false, begin);
    for (unsigned i = 0; i < 180; ++i)
        live.scene.update(begin + std::chrono::duration_cast<Clock::duration>(Seconds(i / 60.0)));
    sample("turn", 30, [&](unsigned i) {
        live.scene.update(begin + std::chrono::duration_cast<Clock::duration>(Seconds((180 + i) / 60.0)));
    });
    std::ofstream timings(output / "probe.json", std::ios::binary);
    timings << Json{{"device", {{"backend", device.backend}, {"vendor", device.vendor}, {"renderer", device.renderer},
                      {"version", device.version}, {"software", device.known_software}}},
                    {"turnFirstSeconds", 3.0}, {"turnStepSeconds", 1.0 / 60}, {"rows", rows}}.dump(2);
    timings.close();
    check(bool(timings), "failed to write probe measurements");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
