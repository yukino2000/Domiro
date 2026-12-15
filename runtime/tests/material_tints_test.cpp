// SPDX-License-Identifier: MIT
#include "gpu_gl.hpp"
#include "../../player/material_tints.hpp"

#include <cmath>
#include <iostream>
#include <limits>

namespace {
using namespace domiro;
using domiro::player::MaterialTints;
using Rgb = std::array<float, 3>;

void require(bool valid, const char* message) { if (!valid) throw std::runtime_error(message); }

template<class Function> void reject(Function&& run) {
    try { run(); }
    catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("invalid material tint request accepted");
}

SceneTriangle patch(std::size_t material, float x, float y) {
    return {{{{{x-.75f, y-.5f, 0}, {0,0,1}, {.5f,.5f}, {.5f,.5f}},
              {{x+.75f, y-.5f, 0}, {0,0,1}, {.5f,.5f}, {.5f,.5f}},
              {{x, y+.5f, 0}, {0,0,1}, {.5f,.5f}, {.5f,.5f}}}}, material};
}

Pixel sample(const Frame& frame, int x, int y) { return frame.pixels.at(y * frame.width + x); }
bool equal(Pixel a, Pixel b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
void pixel(Pixel p, int r, int g, int b, const char* phase) {
    std::cout << phase << '=' << int(p.r) << ',' << int(p.g) << ',' << int(p.b) << ',' << int(p.a) << '\n';
    require(std::abs(p.r-r) <= 4 && std::abs(p.g-g) <= 4 && std::abs(p.b-b) <= 4 && std::abs(p.a-64) <= 1,
            "material tint pixel oracle failed (expected alpha = base factor .5 × sampled texture 128/255)");
}

void cap_contract() {
    RenderScene capped;
    capped.materials.resize(max_scene_materials - 1);
    capped.triangles = {patch(1,0,0), patch(1,1,0)};
    MaterialTints tints;
    tints.prepare(capped,"first",1,0,1);
    tints.prepare(capped,"first",1,0,1); // no-op even at capacity
    reject([&] { tints.prepare(capped,"other",1,1,1); });
    require(capped.triangles[0].material == max_scene_materials - 1 && capped.triangles[1].material == 1,
            "material cap rejection redirected geometry");
}
} // namespace

int main(int argc, char** argv) {
    try {
        cap_contract();
        RenderScene scene;
        scene.textures = {{1, 1, {{255,255,255,128}}}, {1, 1, {{128,128,128,255}}}};
        SceneMaterial shared{{.25f,.5f,0,.5f}, 0, 1, true, {{-1,{.5f,.5f,.5f}}},
            {{FragmentOp::base_color}, {FragmentOp::direct_light}, {FragmentOp::baked_light},
             {FragmentOp::mul, {0,1}}, {FragmentOp::mul, {3,2}}}};
        scene.materials = {{}, shared, shared};
        scene.materials[2].base_color = {0,0,1,.5f};
        scene.light = {{0,0,1}, {1,1,1}, 1};
        scene.triangles = {patch(1,-1.25f,0), patch(2,-1.25f,-1.25f), patch(1,1.25f,0)};
        MaterialTints tints;
        reject([&] { tints.prepare(scene,"left",1,0,0); });
        reject([&] { tints.prepare(scene,"left",1,1,std::numeric_limits<std::size_t>::max()); });
        reject([&] { tints.prepare(scene,"left",3,0,2); });
        reject([&] { tints.prepare(scene,"left",0,0,2); }); // default exists, but never used here
        tints.prepare(scene,"left",1,0,2);
        tints.prepare(scene,"left",1,0,2);
        reject([&] { tints.prepare(scene,"left",2,1,1); });
        reject([&] { tints.prepare(scene,"alias",2,0,2); });
        reject([&] { tints.prepare(scene,"alias",1,1,2); });
        reject([&] { tints.prepare(scene,"alias",1,0,3); });
        reject([&] { tints.prepare(scene,"left",3,0,2); }); // private slot matches a redirected triangle
        tints.prepare(scene,"left",2,0,2);
        tints.prepare(scene,"right",1,2,1);
        reject([&] { tints.apply(scene,"alias",1,Rgb{1,0,0}); });
        reject([&] { tints.apply(scene,"left",3,Rgb{1,0,0}); });
        reject([&] { tints.apply(scene,"left",1,Rgb{1,0,std::numeric_limits<float>::quiet_NaN()}); });
        require(!tints.apply(scene,"left",1,std::nullopt), "clear on compiled RGB marked dirty");

        RenderOptions options;
        options.allow_software = argc == 2 && std::string_view(argv[1]) == "ON";
        GlRenderSession session(scene, options);
        const auto initial_links = session.stats().program_links;
        const auto& device = session.device();
        std::cout << device.driver_interface << ' ' << device.renderer << ' ' << device.version << '\n';
        Camera camera;
        camera.ortho_height = 4;
        const auto render = [&] { return session.render(64,48,camera); };
        const auto first = render();
        const auto left = [](const Frame& f) { return sample(f,17,24); };
        const auto second = [](const Frame& f) { return sample(f,17,39); };
        const auto right = [](const Frame& f) { return sample(f,47,24); };
        pixel(left(first),71,99,0,"left compiled");
        pixel(second(first),0,0,137,"left second slot compiled");
        require(equal(right(first),left(first)) && sample(first,32,24).a == 0, "shared source or clear pixel incorrect");

        require(tints.apply(scene,"left",1,Rgb{1,0,0}), "new tint did not mark dirty");
        require(!tints.apply(scene,"left",1,Rgb{1,0,0}), "identical tint marked dirty");
        const auto red = render();
        pixel(left(red),137,0,0,"left tinted");
        require(equal(right(red),right(first)) && equal(second(red),second(first)), "left tint leaked into another selector");
        require(scene.materials[1].base_color == shared.base_color, "source material was edited by tint");

        require(tints.apply(scene,"left",2,Rgb{0,1,0}) && tints.apply(scene,"right",1,Rgb{0,0,1}), "additional selectors not writable");
        const auto multiple = render();
        pixel(second(multiple),0,137,0,"left second slot tinted");
        pixel(right(multiple),0,0,137,"right tinted");
        require(equal(left(multiple),left(red)), "other selectors modified first tint");
        require(tints.apply(scene,"left",1,std::nullopt) && tints.apply(scene,"left",2,std::nullopt) &&
                tints.apply(scene,"right",1,std::nullopt), "clear did not mark modified RGB dirty");
        const auto cleared = render();
        require(std::equal(first.pixels.begin(),first.pixels.end(),cleared.pixels.begin(),equal),
                "clearing tints did not restore compiled frame exactly");
        const auto& stats = session.stats();
        require(stats.context_creations == 1 && stats.program_links == initial_links && stats.framebuffer_reallocations == 1 &&
                stats.texture_uploads == 2 && stats.vertex_buffer_reallocations == 1 && stats.frames_rendered == 4,
                "instance tint changes recreated render resources or duplicated textures");

        // Prepare real private MASK slots rather than changing only the RGB row:
        // their copied cutoff and factor alpha determine coverage and depth.
        scene.triangles = {patch(1,-1.25f,0), patch(1,1.25f,0), patch(0,-1.25f,0)};
        for (auto& corner : scene.triangles[2].vertices) corner.position.z = -.4f;
        scene.materials[0].base_color = {0,1,0,1};
        scene.materials[1].blend = false;
        scene.materials[1].alpha_cutoff = .25f;
        MaterialTints masked;
        masked.prepare(scene,"masked-left",1,0,1);
        require(masked.apply(scene,"masked-left",1,Rgb{1,0,0}), "MASK tint was not applied");
        const auto kept = render();
        require(left(kept).r > 130 && left(kept).g == 0 && left(kept).a == 255 &&
                right(kept).g > right(kept).r && right(kept).a == 255, "MASK tint changed alpha or leaked");
        scene.materials[scene.triangles[0].material].alpha_cutoff = .26f;
        const auto rejected = render();
        require(equal(left(rejected),Pixel{0,255,0,255}) && equal(right(rejected),right(kept)),
                "MASK rejected fragments wrote depth or sibling cutoff changed");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
