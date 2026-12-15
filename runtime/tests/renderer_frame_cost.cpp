// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "scene.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string_view>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <time.h>
#endif

namespace {
using namespace domiro;
using Wall = std::chrono::steady_clock;
using Ns = std::uint64_t;
constexpr int warmup = 60, samples = 600, passes = 2;
constexpr int width = 320, height = 240;

void require(bool valid, const char* why) { if (!valid) throw std::runtime_error(why); }

Ns thread_ns() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    require(GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user) != 0, "GetThreadTimes failed");
    const auto ticks = [](FILETIME t) { return (Ns(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    return (ticks(kernel) + ticks(user)) * 100;
#else
    timespec elapsed{};
    require(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &elapsed) == 0, "clock_gettime failed");
    return Ns(elapsed.tv_sec) * 1'000'000'000 + Ns(elapsed.tv_nsec);
#endif
}

#ifdef _WIN32
Ns thread_cycles() {
    ULONG64 result;
    require(QueryThreadCycleTime(GetCurrentThread(), &result) != 0, "QueryThreadCycleTime failed");
    return result;
}
#endif

struct Stamp {
    Wall::time_point wall;
    Ns cpu;
#ifdef _WIN32
    Ns cycles;
#endif
};
struct Sample {
    Ns wall, cpu;
#ifdef _WIN32
    Ns cycles;
#endif
};
Stamp begin() {
    const Ns cpu = thread_ns();
#ifdef _WIN32
    const Ns cycles = thread_cycles();
    return {Wall::now(), cpu, cycles};
#else
    return {Wall::now(), cpu};
#endif
}
Sample end(Stamp start) {
    const auto wall = std::chrono::duration_cast<std::chrono::nanoseconds>(Wall::now() - start.wall).count();
#ifdef _WIN32
    const Ns cycles = thread_cycles() - start.cycles;
    return {Ns(wall), thread_ns() - start.cpu, cycles};
#else
    return {Ns(wall), thread_ns() - start.cpu};
#endif
}

using Pass = std::array<Sample, samples>;
void quantiles(const Pass& pass, Ns Sample::* field, const char* label, double unit) {
    std::array<Ns, samples> values{};
    std::transform(pass.begin(), pass.end(), values.begin(), [field](const Sample& row) { return row.*field; });
    std::sort(values.begin(), values.end());
    // Nearest rank: ceil(n*p) - 1; fixed n=600 gives six observations above p99.
    const auto at = [&](int percent) { return double(values[(samples * percent + 99) / 100 - 1]) / unit; };
    std::cout << ' ' << label << "_p50=" << at(50) << ' ' << label << "_p99=" << at(99);
    if (field == &Sample::cpu) std::cout << " cpu_zero_samples=" << (std::upper_bound(values.begin(), values.end(), 0) - values.begin());
}
void report(const char* label, int pass, const Pass& data) {
    std::cout << label << " pass=" << pass << " samples=" << samples;
    quantiles(data, &Sample::wall, "wall_ms", 1e6);
    quantiles(data, &Sample::cpu, "thread_cpu_ms", 1e6);
#ifdef _WIN32
    quantiles(data, &Sample::cycles, "thread_cycles", 1);
#endif
    std::cout << '\n';
}

void resources(const char* phase, const RenderSessionStats& a, const RenderSessionStats& b, unsigned frames) {
    const RenderSessionStats d{b.context_creations - a.context_creations, b.program_links - a.program_links,
        b.framebuffer_reallocations - a.framebuffer_reallocations, b.texture_uploads - a.texture_uploads,
        b.vertex_buffer_reallocations - a.vertex_buffer_reallocations, b.frames_rendered - a.frames_rendered};
    std::cout << "resources phase=" << phase << " contexts=" << d.context_creations << " program_links=" << d.program_links
              << " target_storage=" << d.framebuffer_reallocations << " texture_uploads=" << d.texture_uploads
              << " vbo_storage=" << d.vertex_buffer_reallocations << " frames=" << d.frames_rendered << '\n';
    require(d.frames_rendered == frames, "unexpected persistent session frame counter delta");
    if (std::string_view(phase) == "steady")
        require(d.context_creations == 0 && d.program_links == 0 && d.framebuffer_reallocations == 0 &&
                d.texture_uploads == 0 && d.vertex_buffer_reallocations == 0,
                "steady renderer recreated persistent resources");
}

void oracle(const Frame& frame, int w, int h, bool log) {
    require(frame.width == w && frame.height == h && frame.pixels.size() == std::size_t(w) * h, "invalid framebuffer extent");
    // Analytic R05 reference: UV0 sRGB × (two directional toon terms +
    // independent linear UV2); right is straight alpha after GPU readback.
    // Occluded rear shares the left sample; rear-only green verifies depth.
    const struct Witness { const char* name; int x, y; std::array<int, 4> rgba, tolerance; } witnesses[] = {
        {"front", 94, 114, {165, 137, 0, 255}, {3, 3, 0, 0}},
        {"blend", 226, 114, {66, 137, 188, 128}, {4, 3, 4, 1}},
        {"rear", 94, 198, {0, 255, 0, 255}, {}},
        {"clear", 160, 24, {0, 0, 0, 0}, {}},
    };
    for (const auto& target : witnesses) {
        const int x = target.x * w / width, y = target.y * h / height;
        const auto& p = frame.pixels[std::size_t(y) * w + x];
        const std::array<int, 4> rgba{p.r, p.g, p.b, p.a};
        bool pass = true;
        for (std::size_t i = 0; i < rgba.size(); ++i) pass &= std::abs(rgba[i] - target.rgba[i]) <= target.tolerance[i];
        if (log || !pass) {
            std::cout << "oracle point=" << target.name << " xy=" << x << ',' << y << " rgba="
                      << rgba[0] << ',' << rgba[1] << ',' << rgba[2] << ',' << rgba[3] << '\n';
        }
        require(pass, "frame failed R05 pixel oracle; use the exported two-light fixture");
    }
}

int benchmark(const std::filesystem::path& path, const RenderOptions& options) {
    const auto asset = read_scene(path);
    RenderSession session(asset.scene, options);
    const auto& device = session.device();
    std::cout << std::fixed << std::setprecision(6)
              << format_render_device(device)
              << "fixture=" << path << " triangles=" << asset.scene.triangles.size() << " lights="
              << 1 + asset.scene.additional_lights.size() << " textures=" << asset.scene.textures.size() << " extent="
              << width << 'x' << height << " warmup=" << warmup << " passes=" << passes << '\n'
              << "scope=RenderSession::render, synchronous GPU readback and CPU postprocess; no fixture load, session creation,"
                 " pixel oracle, Frame destruction, pacing or window presentation in frame timings\n";
#ifdef _WIN32
    std::cout << "cpu_clock=GetThreadTimes (quantized); cycles=QueryThreadCycleTime (not converted to time)\n";
#else
    std::cout << "cpu_clock=CLOCK_THREAD_CPUTIME_ID (calling thread; excludes driver worker threads)\n";
#endif
    const auto created = session.stats();
    resources("create", {}, created, 0);
    for (int i = 0; i < warmup; ++i) oracle(session.render(width, height, asset.camera), width, height, i == 0);
    resources("warmup", created, session.stats(), warmup);

    Pass measurements{}, overhead{};
    for (int pass = 1; pass <= passes; ++pass) {
        for (auto& datum : overhead) datum = end(begin());
        const auto before = session.stats();
        const Ns pass_start = thread_ns();
        for (auto& datum : measurements) {
            const auto start = begin();
            const auto frame = session.render(width, height, asset.camera);
            datum = end(start);
            oracle(frame, width, height, false);
        }
        const auto pass_cpu = (thread_ns() - pass_start) / 1e6;
        report("instrumentation_only", pass, overhead);
        report("frame", pass, measurements);
        std::cout << "pass_thread_cpu_ms=" << pass_cpu << " amortized_ms_per_frame=" << pass_cpu / samples
                  << " (includes instrumentation, oracle and Frame destruction)\n";
        resources("steady", before, session.stats(), samples);
    }
    const auto before_resize = session.stats();
    const auto start = begin();
    const auto resized = session.render(2 * width, 2 * height, asset.camera);
    const auto resize = end(start);
    std::cout << "resize extent=" << resized.width << 'x' << resized.height << " wall_ms=" << resize.wall / 1e6
              << " thread_cpu_ms=" << resize.cpu / 1e6 << '\n';
    oracle(resized, 2 * width, 2 * height, true);
    const auto after_resize = session.stats();
    resources("resize", before_resize, after_resize, 1);
    oracle(session.render(2 * width, 2 * height, asset.camera), 2 * width, 2 * height, false);
    resources("after_resize", after_resize, session.stats(), 1);
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        RenderOptions options;
        bool backend_set = false;
        for (int i = 2; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--allow-software-gl" && !options.allow_software) options.allow_software = true;
            else if (arg == "--allow-software-vulkan" && !options.allow_software_vulkan) options.allow_software_vulkan = true;
            else if (arg == "--gpu-backend" && !backend_set && i + 1 < argc) {
                options.backend = parse_render_backend(argv[++i]);
                backend_set = true;
            } else throw std::invalid_argument("invalid benchmark option");
        }
        if (argc < 2) {
            std::cerr << "Usage: domiro-render-frame-cost <R05 two-light scene.render> [--gpu-backend auto|vulkan|opengl]\n";
            return 2;
        }
        return benchmark(argv[1], options);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
