#include "effects_test_backend.hpp"
#include "scene.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace domiro;

namespace {
constexpr int extent = 64;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

float world(float p) { return p / 32.f - 1.f; }

// A pixel-space trapezoid facing the orthographic test camera.
void quad(RenderScene& scene, std::size_t material, float left, float bottom_right,
          float top_right, float z) {
    const SceneVertex a{{world(left), world(12), z}, {0, 0, 1}, {0, 1}},
                      b{{world(bottom_right), world(12), z}, {0, 0, 1}, {1, 1}},
                      c{{world(top_right), world(52), z}, {0, 0, 1}, {1, 0}},
                      d{{world(left), world(52), z}, {0, 0, 1}, {0, 0}};
    scene.triangles.push_back({{a, b, c}, material});
    scene.triangles.push_back({{a, c, d}, material});
}

Pixel at(const Frame& f, int x, int y) { return f.pixels[y * f.width + x]; }

bool same(const Frame& a, const Frame& b) {
    return a.width == b.width && a.height == b.height &&
        std::equal(a.pixels.begin(), a.pixels.end(), b.pixels.begin(), [](Pixel x, Pixel y) {
            return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
        });
}

std::size_t covered_edge(const Frame& frame) {
    return std::count_if(frame.pixels.begin(), frame.pixels.end(), [](Pixel p) {
        return p.a > 0 && p.a < 255;
    });
}

RenderOptions single(RenderOptions options) { options.temporal_aa = false; return options; }

void still_and_offline(RenderOptions options) {
    RenderScene scene;
    scene.light.direction = {0, 0, 1};
    scene.materials.resize(1);
    scene.materials[0].base_color = {1, 0, 0, 1};
    quad(scene, 0, 4, 18.2f, 43.4f, 0);
    effects_test::Session first(scene, options), other_view(scene, options), baseline(scene, single(options));
    const Camera camera{};
    const auto center = baseline.render(64, 64, camera);
    auto accumulated = first.render(64, 64, camera);
    require(same(center, accumulated) && first.temporal_pending(), "first viewport frame did not use center raster coverage");
    for (int i = 1; i < 8; ++i) accumulated = first.render(64, 64, camera);
    require(!first.temporal_pending() && covered_edge(accumulated) > 30 && covered_edge(center) == 0,
            "still viewport did not accumulate fractional edge coverage over frames");
    for (auto p : accumulated.pixels) {
        if (p.a > 0) require(p.r == 255 && p.g == 0 && p.b == 0, "partial coverage darkened straight RGB");
        else require(p.r == 0 && p.g == 0 && p.b == 0, "empty coverage retained color");
    }
    require(same(center, other_view.render(64, 64, camera)), "another viewport inherited converged history");
    const auto offline = first.render_final(64, 64, camera);
    require(same(accumulated, offline) && same(offline, effects_test::render_final(scene, 64, 64, options, camera)),
            "offline samples depend on prior interactive history");
    // A standalone R8 read preserves the resolved alpha without color readback.
#ifdef DOMIRO_VERIFY_VK_EFFECTS
    constexpr VulkanRenderRect region{17, 13, 23, 29};
    std::vector<std::uint8_t> roi;
    first.read_alpha(region, roi);
    require(roi.size() == static_cast<std::size_t>(region.width * region.height), "incorrect alpha ROI extent");
    for (int y = 0; y < region.height; ++y) for (int x = 0; x < region.width; ++x)
        require(roi[y * region.width + x] == at(offline, region.x + x, region.y + y).a,
                "R8 alpha ROI disagrees with final temporal RGBA");
#endif
    require(!first.temporal_pending() && same(center, first.render(64, 64, camera)),
            "offline rendering seeded interactive history");
    for (int i = 0; i < 4; ++i) first.render(64, 64, camera);
    Camera jump = camera;
    jump.eye.x = jump.target.x = .75f;
    require(same(first.render(64, 64, jump), baseline.render(64, 64, jump)), "camera cut reused old history");
    require(same(first.render(48, 64, jump), baseline.render(48, 64, jump)), "resize reused old history");
    first.reset_temporal_history();
    require(same(first.render(64, 64, camera), center), "explicit temporal reset retained history");
}

void moving_edge(RenderOptions options, bool mask) {
    RenderScene scene;
    scene.light.direction = {0, 0, 1};
    scene.materials.resize(2);
    scene.materials[0].base_color = {1, 0, 0, 1};
    scene.materials[1].base_color = {0, 1, 0, 1};
    if (mask) {
        scene.materials[0].alpha_cutoff = .5f;
        scene.materials[0].base_texture = 0;
        scene.textures.push_back({2, 1, {{255, 255, 255, 0}, {255, 255, 255, 255}}});
    }
    quad(scene, 0, 4, 25.16f, 25.16f, .5f);
    effects_test::Session live(scene, options), no_history(scene, single(options));
    std::vector<std::uint32_t> initial_pick, subsequent_pick;
    live.render(extent, extent, Camera{});
    live.read_mask_pick(initial_pick);
    live.render(extent, extent, Camera{});
    live.read_mask_pick(subsequent_pick);
    require(initial_pick == subsequent_pick, "pick visibility followed temporal jitter");

    // Two persistent trajectories have identical pose and jitter on even
    // frames. A resolve using only this frame's jitter/coverage cannot differ.
    RenderScene alternate = scene;
    effects_test::Session alternate_live(alternate, options);
    for (int i = 0; i < 2; ++i) alternate_live.render(extent, extent, Camera{});
    int history_dependent = 0;

    double temporal_error = 0, center_error = 0;
    int moving_fractional = 0;
    for (int i = 1; i <= 32; ++i) {
        const auto edge = 25.16f + .19f * i;
        scene.triangles.clear();
        quad(scene, 0, 4, edge, edge, .5f);
        const auto reprojection = live.render(extent, extent, Camera{});
        const auto center = no_history.render(extent, extent, Camera{});
        alternate.triangles.clear();
        const auto alternate_edge = edge + (i % 2 ? .35f : 0.f);
        quad(alternate, 0, 4, alternate_edge, alternate_edge, .5f);
        const auto alternate_frame = alternate_live.render(extent, extent, Camera{});
        moving_fractional += covered_edge(reprojection) != 0;
        for (int x = static_cast<int>(edge) - 1; x <= static_cast<int>(edge) + 1; ++x) {
            const auto expected = std::clamp(double(edge) - x, 0., 1.);
            const auto ta = at(reprojection, x, 32).a / 255.;
            const auto ca = at(center, x, 32).a / 255.;
            if (i % 2 == 0 && at(reprojection, x, 32).a != at(alternate_frame, x, 32).a)
                ++history_dependent;
            temporal_error += (ta - expected) * (ta - expected);
            center_error += (ca - expected) * (ca - expected);
        }
    }
    std::cout << (mask ? "masked" : "opaque") << " moving frames with fractional coverage=" << moving_fractional
              << " history-dependent edge samples=" << history_dependent
              << " coverage squared error temporal=" << temporal_error << " center=" << center_error << '\n';
    require(moving_fractional >= 8, "moving geometry never reused subpixel history");
    require(history_dependent > 0, "identical current pose/jitter never responded to different moving history");
    require(temporal_error < center_error, "moving edge retained more coverage error than center sampling");

    // The foreground departs over an already-visible opaque rear surface.
    quad(scene, 1, 2, 62, 62, 0);
    for (int i = 0; i < 8; ++i) live.render(extent, extent, Camera{});
    scene.triangles.clear();
    quad(scene, 0, 40, 62, 62, .5f);
    quad(scene, 1, 2, 62, 62, 0);
    const auto disoccluded = at(live.render(extent, extent, Camera{}), 28, 32);
    require(disoccluded.g == 255 && disoccluded.r == 0 && disoccluded.a == 255,
            "a revealed surface retained the departing foreground color");
    scene.materials[1].base_color = {0, 0, 1, 1};
    const auto retint = at(live.render(extent, extent, Camera{}), 28, 32);
    require(retint.b == 255 && retint.g == 0, "material mutation retained stale color");
}

void layered(RenderOptions options) {
    RenderScene scene;
    scene.light.direction = {0, 0, 1};
    scene.materials.resize(2);
    scene.materials[0].base_color = {1, 0, 0, .5f};
    scene.materials[1].base_color = {0, 1, 0, .5f};
    scene.materials[0].blend = scene.materials[1].blend = true;
    quad(scene, 1, 8, 30.2f, 43.5f, .5f); // Submit front first, then back.
    quad(scene, 0, 4, 52, 60, 0);
    effects_test::Session session(scene, options), baseline(scene, single(options));
    const auto near_equal = [](Pixel a, Pixel b) {
        return std::abs(a.r - b.r) <= 2 && std::abs(a.g - b.g) <= 2 &&
               std::abs(a.b - b.b) <= 2 && std::abs(a.a - b.a) <= 1;
    };
    const auto frame = session.render_final(extent, extent, Camera{});
    const auto mixed = at(frame, 20, 32);
    require(std::abs(mixed.a - 191) <= 1 && mixed.g > mixed.r &&
            near_equal(mixed, at(baseline.render(extent, extent, Camera{}), 20, 32)),
            "temporal resolve broke the layered source-over / straight alpha boundary");
    require(covered_edge(frame) > 150, "transparency did not retain coverage under temporal resolve");
    for (int i = 0; i < 8; ++i) session.render(extent, extent, Camera{});
    scene.triangles.clear();
    quad(scene, 1, 37, 57, 57, .5f);
    quad(scene, 0, 4, 52, 60, 0);
    const auto revealed = at(session.render(extent, extent, Camera{}), 20, 32);
    require(std::abs(revealed.a - 128) <= 1 &&
            near_equal(revealed, at(baseline.render(extent, extent, Camera{}), 20, 32)),
            "moving transparent layer ghosted the revealed rear layer");
}

void nonlocal_shadow_motion(RenderOptions options) {
    options.directional_shadows = true;
    RenderScene scene;
    scene.materials.resize(1);
    quad(scene, 0, 4, 18.2f, 43.4f, 0);
    quad(scene, 0, 78, 96, 96, .5f);
    for (std::size_t i=0;i<scene.triangles.size();++i) {
        scene.triangles[i].receives_shadow = i<2;
        scene.triangles[i].casts_shadow = i>=2;
    }
    effects_test::Session live(scene, options), reset_control(scene, options);
    Frame settled;
    for (int i = 0; i < 8; ++i) settled = live.render(extent, extent, Camera{});
    require(covered_edge(settled) > 30, "static shadowed scene did not accumulate temporal coverage");
    require(!same(settled, reset_control.render(extent, extent, Camera{})),
            "shadowed TAA history did not change center coverage");
    // Projected model bounds are wholly offscreen, but a shadow receiver
    // need not lie in those bounds. This must still reset to current coverage.
    for (std::size_t i = 2; i < scene.triangles.size(); ++i)
        for (auto& v : scene.triangles[i].vertices) v.position.x += .2f;
    // Use the same raster/resolve path with explicitly discarded history as
    // the control. A no-TAA MSAA resolve omits the history image and can round
    // differently even when the jitter is centered and no history was read.
    reset_control.reset_temporal_history();
    require(same(live.render(extent, extent, Camera{}), reset_control.render(extent, extent, Camera{})),
            "offscreen caster motion retained history on visible receivers");
}
} // namespace

int main(int argc, char** argv) {
    try {
        auto options = effects_test::options(argc == 2 && std::string_view(argv[1]) == "ON");
        options.temporal_aa = true;
        const auto device = effects_test::query(options);
        std::cout << device.driver_interface << ": " << device.vendor << " / " << device.renderer << " / " << device.version << '\n';
        still_and_offline(options);
        moving_edge(options, false);
        moving_edge(options, true);
        layered(options);
        nonlocal_shadow_motion(options);
        options.msaa_samples = 4;
        layered(options);
        options.agx = true;
        layered(options);
        nonlocal_shadow_motion(options); // Combined 4x MSAA + TAA + shadow + AgX.
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
