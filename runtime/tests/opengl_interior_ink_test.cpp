// SPDX-License-Identifier: MIT
#include "gpu_gl.hpp"
#include "scene.hpp"
#include "../../player/material_tints.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <string_view>

namespace {
using namespace domiro;
void require(bool valid, const char* message) { if (!valid) throw std::runtime_error(message); }
Pixel sample(const Frame& frame, int x, int y) { return frame.pixels.at(y * frame.width + x); }
bool equal(Pixel a, Pixel b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
bool ink(Pixel p) { return p.r >= 250 && p.g < 4 && std::abs(int(p.b) - 137) <= 3 && p.a == 255; }
bool blue(Pixel p) { return p.r == 0 && p.g == 0 && p.b == 255 && p.a == 255; }
bool green(Pixel p) { return p.r == 0 && p.g == 255 && p.b == 0 && p.a == 255; }
std::size_t count_ink(const Frame& frame) { return std::count_if(frame.pixels.begin(), frame.pixels.end(), ink); }
bool same(const Frame& a, const Frame& b) { return std::equal(a.pixels.begin(), a.pixels.end(), b.pixels.begin(), equal); }

void quad(RenderScene& scene, std::size_t material, float x0, float x1, float y0, float y1, float z0, float z1) {
    const SceneVertex a{{x0,y0,z0}, {0,0,1}}, b{{x1,y0,z1}, {0,0,1}},
                      c{{x0,y1,z0}, {0,0,1}}, d{{x1,y1,z1}, {0,0,1}};
    scene.triangles.push_back({{a,b,c}, material});
    scene.triangles.push_back({{b,d,c}, material});
}
void check_width(const Frame& frame, int seam) {
    const int y = frame.height / 2;
    require(ink(sample(frame, seam-1, y)) && ink(sample(frame, seam-3, y)), "expected four-pixel one-sided ink band");
    require(blue(sample(frame, seam-5, y)) && green(sample(frame, seam+1, y)), "ink width changed or crossed the owning face");
}

void verify(int samples, bool allow_software) {
    RenderScene scene;
    scene.materials.resize(3);
    scene.materials[0].base_color = {0,0,1,1};
    scene.materials[0].fragment = {{FragmentOp::base_color}};
    scene.materials[1].fragment = {{FragmentOp::constant, {}, {0,1,0}}};
    scene.materials[2] = scene.materials[1];
    quad(scene, 0, -.8f, 0, -.65f, .65f, 0, 0);
    quad(scene, 1, 0, .8f, -.65f, .65f, 0, 0);
    // Distinct author normals/UVs at coincident edge positions must not break the weld.
    for (std::size_t t = 2; t < 4; ++t) for (auto& v : scene.triangles[t].vertices) {
        v.normal = {1,0,0}; v.uv = {.25f,.5f};
    }
    Camera camera;
    RenderOptions options;
    options.allow_software = allow_software;
    options.msaa_samples = samples;
    GlRenderSession session(scene, options);
    const auto& device = session.device();
    std::cout << samples << "x: " << device.driver_interface << ' ' << device.renderer << ' ' << device.version << '\n';
    const auto render = [&] { return session.render(160, 96, camera); };
    const auto plain = render();
    require(count_ink(plain) == 0, "ink is on by default");
    scene.materials[0].toon_interior_ink = ToonInteriorInk{4, {1,0,.25f}, 20, true};
    const auto band = render();
    check_width(band, 80);
    for (int y = 0; y < band.height; ++y) for (int x = 0; x < band.width; ++x) {
        const Pixel p = sample(band, x, y), base = sample(plain, x, y);
        if (x < 76 || x >= 80 || base.a == 0) require(equal(p, base), "ink changed triangulation, silhouette, or unstylized side");
        require(p.a == base.a, "ink changed scene coverage");
    }
    check_width(session.render(193, 144, camera), 96);
    scene.materials[0].toon_interior_ink->width_px = 1;
    const auto thin = render();
    require(ink(sample(thin, 79, 48)) && blue(sample(thin, 77, 48)), "author width control not applied");
    scene.materials[0].toon_interior_ink->width_px = 4;

    // Opted-in stroke remains unlit and untinted, while the base surface changes.
    player::MaterialTints tints;
    tints.prepare(scene, "surface", 0, 0, 2);
    tints.apply(scene, "surface", 0, std::array<float, 3>{1,1,0});
    const auto tinted = render();
    require(ink(sample(tinted, 79, 48)) && sample(tinted, 65, 48).g == 255, "instance tint leaked into ink or failed to tint base");
    tints.apply(scene, "surface", 0, std::nullopt);
    require(same(render(), band), "clearing tint did not preserve ink and base");

    // Previous test had a real boundary. Differently tinted private slots on the
    // same plane/same authored material must not produce their own boundary.
    scene.triangles[2].material = scene.triangles[3].material = 0;
    require(count_ink(render()) == 0, "tint clone produced a false material boundary");
    scene.materials[0].toon_interior_ink->material_boundary = false;
    scene.materials[3].toon_interior_ink->material_boundary = false;
    require(count_ink(render()) == 0, "a flat tessellated plane produced crease ink");
    for (std::size_t t = 2; t < 4; ++t) for (auto& v : scene.triangles[t].vertices) {
        if (v.position.x > 0) v.position.z = .8f;
    }
    const auto crease = render();
    require(ink(sample(crease, 78, 48)) && ink(sample(crease, 81, 48)), "posed 45 degree crease missing across both styled sides");
    scene.materials[0].toon_interior_ink->crease_degrees = scene.materials[3].toon_interior_ink->crease_degrees = 62;
    require(count_ink(render()) == 0, "crease threshold failed to suppress an acute fold");
    scene.materials[0].toon_interior_ink->crease_degrees = scene.materials[3].toon_interior_ink->crease_degrees = 20;
    for (auto& t : scene.triangles) for (auto& v : t.vertices) v.position.x += .25f;
    const auto posed = render();
    require(ink(sample(posed, 91, 48)) && blue(sample(posed, 78, 48)), "ink did not move with live posed positions");
    camera.projection = ProjectionKind::perspective;
    camera.fov_y_degrees = 22.62;
    const auto perspective = render();
    require(ink(sample(perspective, 91, 48)) && ink(sample(perspective, 93, 48)), "perspective projection lost ink");
    camera.projection = ProjectionKind::orthographic;

    quad(scene, 2, .1f, .42f, -.16f, .16f, -.5f, -.5f);
    require(ink(sample(render(), 91, 48)), "far occluder incorrectly hid ink");
    for (std::size_t t = 4; t < 6; ++t) for (auto& v : scene.triangles[t].vertices) v.position.z = 1;
    const auto occluded = render();
    require(green(sample(occluded, 91, 48)) && ink(sample(occluded, 91, 24)), "foreground depth did not hide only the covered segment");
    scene.materials[2].alpha_cutoff = .5f;
    scene.materials[2].base_color[3] = .25f;
    require(ink(sample(render(), 91, 48)), "a foreground MASK hole hid the stroke");
    scene.materials[2].base_color[3] = .75f;
    require(green(sample(render(), 91, 48)), "covered foreground MASK did not occlude the stroke");
    scene.triangles.resize(4);
    scene.materials[0].toon_interior_ink.reset();
    scene.materials[3].toon_interior_ink.reset();
    require(count_ink(render()) == 0, "clearing ink left persistent GPU style state");
}

void verify_combined(bool allow_software) {
    RenderScene scene;
    scene.materials.resize(2);
    scene.materials[0].fragment = {{FragmentOp::constant, {}, {0,0,1}}};
    scene.materials[1].fragment = {{FragmentOp::constant, {}, {0,1,0}}};
    quad(scene, 0, -.8f, 0, -.65f, .65f, 0, 0);
    quad(scene, 1, 0, .8f, -.65f, .65f, 0, 0);
    RenderOptions options;
    options.allow_software = allow_software;
    options.temporal_aa = true;
    options.directional_shadows = true;
    options.agx = true;
    GlRenderSession session(scene, options);
    const auto settle = [&] {
        auto frame = session.render(160, 96, Camera{});
        for (unsigned i = 0; i < 11; ++i) frame = session.render(160, 96, Camera{});
        return frame;
    };
    const auto base = settle();
    scene.materials[0].toon_interior_ink = ToonInteriorInk{4, {1,0,.25f}, 0, true};
    const auto styled = settle();
    const auto plain = sample(base, 78, 48), stroke = sample(styled, 78, 48);
    require(plain.b > plain.r + 30 && stroke.r > stroke.b + 30 && stroke.a == 255 &&
            equal(sample(base, 70, 48), sample(styled, 70, 48)), "ink failed to coexist with TAA, shadows, and AgX");
    std::cout << "TAA + shadows + AgX: ink RGB " << int(stroke.r) << ' ' << int(stroke.g) << ' ' << int(stroke.b) << '\n';
}

void wire() {
    const std::filesystem::path path("opengl-interior-ink-wire.draw");
    const auto parse = [&](int version, std::string_view material) {
        std::ofstream(path) << "DOMIRO_SCENE " << version << '\n' << material << '\n';
        return read_scene(path);
    };
    const std::string_view valid = "material opaque 1 1 1 1 -1 -1 outline 0.03 0 0 0 INK 4 1 0 0.25 20 1";
    const auto loaded = parse(6, valid);
    const auto& mat = loaded.scene.materials.at(0);
    require(mat.toon_outline && mat.toon_interior_ink && mat.toon_interior_ink->width_px == 4 &&
            mat.toon_interior_ink->color.z == .25f && mat.toon_interior_ink->material_boundary &&
            mat.toon_interior_ink->crease_degrees == 20, "v6 INK fields not read with legacy shell");
    const auto rejected = [&](int version, std::string_view material) {
        try { (void)parse(version, material); }
        catch (const std::runtime_error&) { return; }
        throw std::runtime_error("invalid INK material admitted");
    };
    rejected(5, valid);
    rejected(6, "material opaque 1 1 1 1 -1 -1 INK 4 1 0 0.25 20 2");
    rejected(6, "material opaque 1 1 1 1 -1 -1 INK 4 1 0 0.25 0 0");
    rejected(6, "material opaque 1 1 1 1 -1 -1 INK 0 1 0 0.25 20 1");
    rejected(6, "material opaque 1 1 1 1 -1 -1 INK 4 1 0 0.25 20 1 INK 4 1 0 0.25 20 1");
    rejected(6, "material mask 1 1 1 1 -1 -1 MASK .5 INK 4 1 0 0.25 20 1");
    rejected(6, "material blend 1 1 1 1 -1 -1 INK 4 1 0 0.25 20 1");
    std::filesystem::remove(path);
}
} // namespace

int main(int argc, char** argv) {
    try {
        wire();
        const bool allow_software = argc == 2 && std::string_view(argv[1]) == "ON";
        verify(1, allow_software);
        verify(4, allow_software);
        verify_combined(allow_software);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
