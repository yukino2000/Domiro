#include "effects_test_backend.hpp"
#include "scene.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace domiro;

namespace {
constexpr int tiles = 16, tile_size = 8, size = tiles * tile_size;
constexpr float light_intensity = 1024.f;
using Rgb = std::array<float, 3>;
struct Witness { Rgb linear, back; float alpha, back_alpha; bool authored; };
constexpr Witness witnesses[] = {
    {{0, 0, 0}}, {{.0003f, .0003f, .0003f}}, {{.002f, .001f, .0005f}},
    {{.18f, .18f, .18f}}, {{1, 1, 1}}, {{.8f, .01f, .01f}},
    {{4, 0, 0}}, {{32, 0, 0}}, {{256, 0, 0}}, {{0, 16, 0}}, {{0, 0, 64}},
    {{4, .125f, 1.5f}}, {{32, 0, 0}, {}, .45f}, {{4, .125f, 1.5f}, {}, .01f},
    {{32, 0, 0}, {}, .001f}, {{2, 6, 0}, {4, 0, 2}, .5f, .5f},
    {{4, .125f, 1.5f}, {}, 0.f, 0.f, true},
};
constexpr std::array<int, 3> reference_rgb[] = {
    {0, 0, 0}, {0, 0, 0}, {2, 1, 0}, {118, 118, 118}, {197, 197, 197}, {207, 52, 31},
    {255, 148, 135}, {255, 224, 219}, {255, 255, 255}, {226, 255, 217}, {233, 241, 255},
    {246, 178, 207}, {255, 224, 219}, {246, 178, 207}, {0, 0, 0}, {224, 232, 199}, {246, 178, 207},
};
static_assert(std::size(witnesses) == std::size(reference_rgb));

SceneVertex vertex(float x, float y, float z) { return {{x, y, z}, {0, 0, 1}, {}, {}}; }
void add(RenderScene& scene, int tile, float z, Rgb rgb, float alpha, bool authored, bool slash = false) {
    SceneMaterial m;
    m.base_color = {rgb[0] / light_intensity, rgb[1] / light_intensity, rgb[2] / light_intensity, alpha};
    m.blend = alpha < 1;
    if (authored) m.fragment = {{FragmentOp::base_color}, {FragmentOp::direct_light}, {FragmentOp::mul, {0, 1}}};
    const auto index = scene.materials.size();
    scene.materials.push_back(m);
    const auto x = float(tile % tiles - tiles / 2), y = float(tile / tiles - tiles / 2);
    const auto a = vertex(x + .14f, y + .15f, z), b = vertex(x + .87f, y + .14f, z);
    const auto c = vertex(x + .85f, y + .87f, z), d = vertex(x + .14f, y + .86f, z);
    if (slash) scene.triangles.push_back({{a, b, vertex(x + .57f, y + .87f, z)}, index});
    else {
        scene.triangles.push_back({{a, b, c}, index});
        scene.triangles.push_back({{a, c, d}, index});
    }
}

int srgb(float x) {
    x = std::clamp(x, 0.f, 1.f);
    return int(std::lround((x <= .0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.f / 2.4f) - .055f) * 255));
}
std::array<int, 3> channels(Pixel p) { return {p.r, p.g, p.b}; }
Pixel pixel(const Frame& frame, int x, int y) { return frame.pixels.at(y * frame.width + x); }

bool run(RenderOptions options, bool reference_grid) {
    RenderScene scene;
    scene.light = {{0, 0, 1}, {1, 1, 1}, light_intensity};
    Camera camera;
    camera.ortho_height = tiles;
    std::array<Rgb, tiles * tiles - 1> linear{}, standard{};
    std::array<float, tiles * tiles - 1> alphas{};
    std::uint32_t seed = 0x467a5f03;
    const auto unit = [&] { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.f; };
    for (int i = 0; i < int(linear.size()); ++i) {
        if (!reference_grid && i >= int(std::size(witnesses))) break;
        Witness w{};
        if (i < int(std::size(witnesses))) w = witnesses[i];
        else {
            const auto exposure = std::exp2(unit() * 20 - 12);
            for (auto& c : w.linear) c = unit() * exposure;
            if (i % 3 == 0) w.linear[i % 9 / 3] = 0;
            if (i % 4 == 0) w.alpha = .01f + .98f * unit();
        }
        const float front = w.alpha ? w.alpha : 1;
        const float back = (1 - front) * w.back_alpha;
        alphas[i] = front + back;
        for (int k = 0; k < 3; ++k) {
            linear[i][k] = (w.linear[k] * front + w.back[k] * back) / alphas[i];
            standard[i][k] = (std::min(w.linear[k], 1.f) * front + std::min(w.back[k], 1.f) * back) / alphas[i];
        }
        add(scene, i, .25f, w.linear, front, w.authored);
        if (w.back_alpha) add(scene, i, 0, w.back, w.back_alpha, false);
    }
    add(scene, tiles * tiles - 1, 0.f, {32, 0, 0}, .5f, false, true);
    const auto render = [&]() {
        effects_test::Session session(scene, options);
        auto frame = session.render(size, size, camera);
        if (options.temporal_aa) for (int j = 0; j < 11; ++j) frame = session.render(size, size, camera);
        return frame;
    };
    bool rendered = false;
    try {
        options.agx = true;
        const auto agx = render();
        rendered = true;
        options.agx = false;
        const auto opt_out = render();
        if (pixel(agx, size - 1, 0).a != 0) throw std::runtime_error("clear background gained coverage");
        int partial = 0;
        for (int i = 0; i < size * size; ++i) {
            const auto p = agx.pixels[i], q = opt_out.pixels[i];
            if (p.a != q.a || (p.a == 0 && (p.r || p.g || p.b || q.r || q.g || q.b)))
                throw std::runtime_error("view changed alpha or left RGB under zero alpha");
        }
        for (int y = 0; y < tile_size; ++y) for (int x = size - tile_size; x < size; ++x) {
            const auto p = pixel(agx, x, y);
            if (p.a == 0) continue;
            if (p.a < 125) ++partial;
            if (std::abs(p.r - 255) > 2 || std::abs(p.g - 224) > 2 || std::abs(p.b - 219) > 2)
                throw std::runtime_error("coverage edge darkened before AgX or acquired a color fringe");
        }
        if ((options.msaa_samples > 1 || options.temporal_aa) && partial == 0)
            throw std::runtime_error("no partial coverage at " + std::to_string(options.msaa_samples) +
                                     "x, temporal=" + std::to_string(options.temporal_aa));
        int max_rgb_error = 0, max_alpha_error = 0;
        double sum_rgb_error = 0;
        for (int i = 0; i < int(linear.size()) && alphas[i] > 0; ++i) {
            const auto x = i % tiles * tile_size + tile_size / 2;
            const auto y = (tiles - 1 - i / tiles) * tile_size + tile_size / 2;
            const auto a = pixel(agx, x, y), b = pixel(opt_out, x, y);
            const auto alpha = int(std::lround(alphas[i] * 255));
            max_alpha_error = std::max(max_alpha_error, std::abs(a.a - alpha));
            if (std::abs(a.a - alpha) > 1 || (alpha == 0 && a.a != 0))
                throw std::runtime_error("incorrect straight alpha at witness " + std::to_string(i));
            for (int k = 0; k < 3; ++k) {
                if (std::abs(channels(b)[k] - (alpha ? srgb(standard[i][k]) : 0)) > 2)
                    throw std::runtime_error("Standard opt-out changed at witness " + std::to_string(i));
                if (i >= int(std::size(witnesses))) continue;
                const int error = std::abs(channels(a)[k] - reference_rgb[i][k]);
                max_rgb_error = std::max(max_rgb_error, error);
                sum_rgb_error += error;
                if (error > 2 && !reference_grid) throw std::runtime_error(
                    "AgX witness " + std::to_string(i) + " RGB channel " + std::to_string(k) +
                    ": received " + std::to_string(channels(a)[k]) +
                    ", expected " + std::to_string(reference_rgb[i][k]));
            }
            if (reference_grid) {
                std::cout << "sample," << options.msaa_samples << ',' << options.temporal_aa << ',' << i;
                for (auto c : linear[i]) std::cout << ',' << std::setprecision(9) << c;
                std::cout << ',' << alphas[i] << ',' << int(a.r) << ',' << int(a.g) << ',' << int(a.b) << ',' << int(a.a) << '\n';
            }
        }
        std::cout << options.msaa_samples << "x TAA=" << options.temporal_aa
                  << ": AgX / official OCIO error max=" << max_rgb_error
                  << " MAE=" << sum_rgb_error / (3 * std::size(witnesses))
                  << " alpha max=" << max_alpha_error << ", partial coverage pixels=" << partial << '\n';
        return true;
#ifdef DOMIRO_VERIFY_VK_EFFECTS
    } catch (const VulkanUnavailable& e) {
        if (rendered || options.msaa_samples == 1 || e.reason != VulkanUnavailableReason::Capability) throw;
        std::cout << e.what() << '\n';
        return false;
#else
    } catch (const std::runtime_error& e) {
        if (!rendered && options.msaa_samples > 1 && std::string_view(e.what()).find("unsupported") != std::string_view::npos) {
            std::cout << e.what() << '\n';
            return false;
        }
        throw;
#endif
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        auto options = effects_test::options(argc >= 2 && std::string_view(argv[1]) == "ON");
        const bool reference_grid = argc >= 3 && std::string_view(argv[2]) == "--reference-grid";
        const auto info = effects_test::query(options);
        std::cout << info.driver_interface << ' ' << info.renderer << ' ' << info.version << '\n';
        for (const bool temporal : {false, true}) {
            options.temporal_aa = temporal;
            options.msaa_samples = 1;
            run(options, reference_grid);
            bool have_msaa = false;
            for (int count : {2, 4, 8}) {
                options.msaa_samples = count;
                have_msaa |= run(options, reference_grid);
            }
            if (!have_msaa) throw std::runtime_error("no supported hardware MSAA count");
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
