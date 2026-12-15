// SPDX-License-Identifier: MIT
#include "gpu_gl.hpp"
#include "scene.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <string_view>

namespace {
using namespace domiro;

void require(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}

Pixel sample(const Frame& f, int x, int y) { return f.pixels.at(y * f.width + x); }
bool equal(Pixel a, Pixel b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
bool shell(Pixel p) { return p.r == 255 && p.g == 0 && std::abs(int(p.b) - 137) <= 2 && p.a == 255; }

constexpr std::size_t faces_per_octahedron = 8;
void add_octahedron(RenderScene& scene, std::size_t material, float center_x) {
    constexpr float r = .64f;
    const Vec3 radial[] = {{1,0,0}, {0,1,0}, {-1,0,0}, {0,-1,0}, {0,0,1}, {0,0,-1}};
    const auto corner = [&](int i) -> SceneVertex {
        const auto n = radial[i];
        return {{center_x + r*n.x, r*n.y, r*n.z}, n};
    };
    for (int i = 0; i < 4; ++i) {
        const int j = (i+1)%4;
        scene.triangles.push_back({{corner(i), corner(j), corner(4)}, material});
        scene.triangles.push_back({{corner(j), corner(i), corner(5)}, material});
    }
}

void add_cover(RenderScene& scene, std::size_t material, float z) {
    const SceneVertex a{{.02f,-.22f,z}}, b{{.14f,-.22f,z}}, c{{.02f,.22f,z}}, d{{.14f,.22f,z}};
    // Deliberately clockwise: neither the opaque nor the blended pass culls.
    scene.triangles.push_back({{a,c,b}, material});
    scene.triangles.push_back({{b,c,d}, material});
}

void verify(int samples, bool allow_software) {
    RenderScene scene;
    scene.materials.resize(4);
    scene.light.intensity = 0;
    scene.materials[0].fragment = {{FragmentOp::constant, {}, {0,0,1}}};
    scene.materials[1] = scene.materials[0];
    scene.materials[2].fragment = {{FragmentOp::constant, {}, {0,1,0}}};
    scene.materials[3] = scene.materials[2];
    scene.materials[3].blend = true;
    scene.materials[3].base_color[3] = .5f;
    add_octahedron(scene, 0, -1);
    add_octahedron(scene, 1, 1);

    RenderOptions options;
    options.allow_software = allow_software;
    options.msaa_samples = samples;
    GlRenderSession session(scene, options);
    const auto& device = session.device();
    std::cout << samples << "x: " << device.driver_interface << ' ' << device.renderer << ' ' << device.version << '\n';
    Camera camera;
    camera.ortho_height = 4;
    const auto render = [&] { return session.render(128, 96, camera); };
    const auto plain = render();
    require(sample(plain, 59, 48).a == 0 && sample(plain, 69, 48).a == 0, "fixture does not have separated silhouettes");

    scene.materials[0].toon_outline = ToonOutline{.1f, {1,0,.25f}};
    const auto thin = render();
    require(sample(thin, 59, 48).a == 0, "thin outline unexpectedly covers a thick-only pixel");
    scene.materials[0].toon_outline->thickness = .5f;
    const auto thick = render();
    require(shell(sample(thick, 59, 48)), "outline ignored width, unlit linear color, or coverage");
    require(equal(sample(thick, 40, 48), sample(plain, 40, 48)), "outline changed the interior's custom fragment");
    for (int y = 0; y < thick.height; ++y) for (int x = 68; x < thick.width; ++x) {
        require(equal(sample(thick, x, y), sample(plain, x, y)), "opted-out surface or its exterior changed");
    }
    scene.materials[0].toon_outline.reset();
    const auto reverted = render();
    require(std::equal(plain.pixels.begin(), plain.pixels.end(), reverted.pixels.begin(), equal), "disabling outline did not restore the original frame");

    scene.materials[0].toon_outline = ToonOutline{.25f, {1,0,.25f}};
    for (std::size_t t = 0; t < faces_per_octahedron; ++t) {
        for (auto& v : scene.triangles[t].vertices) v.normal = {};
    }
    require(shell(sample(render(), 53, 43)), "flat fallback did not grow in the outward winding direction");
    scene.triangles.clear();
    add_octahedron(scene, 0, -1.25f);
    add_octahedron(scene, 1, 1);
    scene.materials[0].toon_outline->thickness = .5f;
    const auto before_pose = render();
    // Move the finalized viewport triangle span, the same boundary used by pose
    // publication. The renderer must not cache a separate undeformed shell.
    for (std::size_t t = 0; t < faces_per_octahedron; ++t) {
        for (auto& v : scene.triangles[t].vertices) v.position.x += .25f;
    }
    const auto posed = render();
    require(sample(before_pose, 62, 48).a == 0 && shell(sample(posed, 62, 48)), "outline did not follow live triangle positions");
    require(scene.triangles.size() == 2*faces_per_octahedron && scene.triangles[0].vertices[0].position.x == -1 + .64f,
            "render changed the derived source triangles");

    add_cover(scene, 2, -1.5f);
    require(shell(sample(render(), 65, 48)), "far opaque geometry incorrectly occluded the shell");
    for (std::size_t i = 0; i < 2; ++i) for (auto& v : scene.triangles[2*faces_per_octahedron + i].vertices) v.position.z = .9f;
    const Pixel green = sample(render(), 65, 48);
    require(green.r == 0 && green.g == 255 && green.b == 0 && green.a == 255, "shell incorrectly occluded near opaque geometry");
    scene.triangles.resize(2*faces_per_octahedron);
    add_cover(scene, 3, .9f);
    const Pixel mixed = sample(render(), 65, 48);
    require(mixed.r >= 185 && mixed.r <= 189 && mixed.g >= 185 && mixed.g <= 189 && mixed.a == 255,
            "shell leaked front culling or unlit color into the blend pass");

    scene.triangles.resize(2*faces_per_octahedron);
    camera.projection = ProjectionKind::perspective;
    camera.fov_y_degrees = 43.6; // About the same framing at the center depth.
    const auto perspective = render();
    require(std::any_of(perspective.pixels.begin(), perspective.pixels.end(), shell), "perspective shell is absent");
}
} // namespace

int main(int argc, char** argv) {
    try {
        const bool allow_software = argc == 2 && std::string_view(argv[1]) == "ON";
        verify(1, allow_software);
        verify(4, allow_software);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
