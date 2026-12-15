// SPDX-License-Identifier: MIT
#include "camera.hpp"
#include "gpu.hpp"
#include "scene.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace domiro;

void require(bool value, std::string_view label) {
    if (!value) throw std::runtime_error(std::string(label));
}

int srgb(double v) { return int(std::lround(255 * (v <= .0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - .055))); }
using Rgba = std::array<int, 4>;
Rgba rgba(Pixel p) { return {p.r, p.g, p.b, p.a}; }
bool near(Rgba actual, Rgba expected, int tolerance) {
    for (unsigned c = 0; c < actual.size(); ++c) if (std::abs(actual[c] - expected[c]) > tolerance) return false;
    return true;
}
void demand(Rgba actual, Rgba expected, int tolerance, std::string_view label) {
    if (near(actual, expected, tolerance)) return;
    const auto describe = [](Rgba row) {
        return std::to_string(row[0]) + ',' + std::to_string(row[1]) + ',' + std::to_string(row[2]) + ',' + std::to_string(row[3]);
    };
    throw std::runtime_error(std::string(label) + ": expected " + describe(expected) + ", got " + describe(actual));
}

RenderOptions backend_options(RenderOptions options, RenderBackend backend, bool software) {
    options.backend = backend;
    options.allow_software = software && backend == RenderBackend::OpenGL;
    options.allow_software_vulkan = software && backend == RenderBackend::Vulkan;
    return options;
}

struct Frames {
    Frame gl, vk;
    void check(int x, int y, Rgba expected, std::string_view label, int tolerance = 2) const {
        const auto index = static_cast<std::size_t>(y * gl.width + x);
        const auto reference = rgba(gl.pixels.at(index));
        demand(reference, expected, tolerance, std::string(label) + " (OpenGL reference)");
        const auto candidate = rgba(vk.pixels.at(index));
        demand(candidate, expected, tolerance, std::string(label) + " (Vulkan)");
        demand(candidate, reference, tolerance, std::string(label) + " (Vulkan vs OpenGL)");
    }
};
struct Pair {
    RenderSession gl, vk;
    Pair(const RenderScene& scene, RenderOptions options, bool software)
        : gl(scene, backend_options(options, RenderBackend::OpenGL, software)),
          vk(scene, backend_options(options, RenderBackend::Vulkan, software)) {
        require(gl.device().backend == RenderBackend::OpenGL && vk.device().backend == RenderBackend::Vulkan,
                "parity needs two different GPU backends, no fallback");
    }
    Frames render(int w, int h, const Camera& camera = {}) { return {gl.render(w, h, camera), vk.render(w, h, camera)}; }
    void invalidate_textures() { gl.invalidate_textures(); vk.invalidate_textures(); }
    void pick(int w, int x, int y, std::uint32_t expected) {
        std::vector<std::uint32_t> a, b;
        gl.read_mask_pick(a); vk.read_mask_pick(b);
        const std::size_t index = y * w + x;
        require(a.at(index) == expected && b.at(index) == expected, "surviving MASK owner differs from GL triangle index");
    }
};

SceneVertex vertex(float x, float y, float z, Uv uv = {}, Uv uv2 = {}) { return {{x,y,z}, {0,0,1}, uv, uv2}; }
void quad(RenderScene& scene, std::size_t slot, float x0, float x1, float y0, float y1, float z,
          Uv l = {0,1}, Uv r = {1,0}, Uv bake_l = {}, Uv bake_r = {}) {
    const auto a = vertex(x0,y0,z,l,bake_l), b = vertex(x1,y0,z,{r.u,l.v},{bake_r.u,bake_l.v});
    const auto c = vertex(x1,y1,z,r,bake_r), d = vertex(x0,y1,z,{l.u,r.v},{bake_l.u,bake_r.v});
    scene.triangles.push_back({{a,b,c}, slot});
    scene.triangles.push_back({{a,c,d}, slot});
}

void test_program_and_lights(bool software) {
    RenderScene scene;
    scene.textures = {{1,1,{{255,255,255,255}}}, {2,1,{{0,0,255,255},{128,64,32,255}}}};
    scene.materials.resize(1);
    auto& m = scene.materials[0];
    m.base_color = {.5f,.5f,.5f,1}; m.base_texture = 0; m.lightmap = 1;
    m.toon_ramp = {{-1,{.25f,.5f,.75f}}, {.7f,{.5f,1,.25f}}};
    scene.light = {{0,0,1}, {1,0,0}, .5f}; // high band supplies .25 red
    scene.additional_lights = {{{1,0,0},{0,1,0},.5f}}; // low band supplies .25 green
    scene.additional_lights.resize(7, {{0,0,1},{0,0,0},0});
    scene.additional_lights.back() = {{0,0,1},{0,0,1},.5f}; // last slot supplies .125 blue
    quad(scene, 0, -1,1,-1,1,0, {0,0},{0,0}, {.75f,.5f},{.75f,.5f});
    Pair pair(scene, {}, software);
    std::cout << format_render_device(pair.gl.device()) << '\n'
              << format_render_device(pair.vk.device()) << '\n';
    const double r = 32.0/255, g = 64.0/255, b = 128.0/255;
    pair.render(64,64).check(24,32,{srgb((.25+r)*.5),srgb((.25+g)*.5),srgb((.125+b)*.5),255},"custom toon, eight-slot light ABI and linear UV2 bake");
    using Op = FragmentOp;
    m.fragment = {{Op::base_color},{Op::direct_light},{Op::baked_light},{Op::normal},
                  {Op::constant,{}, {.5f,.25f,0}}, {Op::mul,{0,1}}, {Op::add,{2,5}},
                  {Op::mix,{4,6,3}}, {Op::clamp,{7}}};
    // With normal (0,0,1), mix takes red/green from the literal and blue
    // from the baked-light chain. Change the program endpoint to verify its
    // actual operands rather than just validating a constant shaded output.
    pair.render(64,64).check(24,32,{srgb(.5),srgb(.25),srgb(b+.0625),255},"fragment VM mix/normal/literal/clamp");
    m.fragment.resize(7);
    pair.render(64,64).check(24,32,{srgb(r+.125),srgb(g+.125),srgb(b+.0625),255},"fragment VM live add/mul/direct/baked/base");
}

void test_sampling(bool software) {
    // OpenGL's sampling fixtures use a magnified black/white pair and a
    // stripe chart with known endpoints and fractional LOD in linear light.
    for (const auto filter : {TextureFilter::Nearest, TextureFilter::Linear, TextureFilter::LinearMipmap}) {
        RenderScene scene;
        scene.materials.resize(1);
        auto& m = scene.materials[0];
        m.base_texture = 0;
        scene.textures = {{2,1,{{0,0,0,255},{255,255,255,255}}}};
        quad(scene,0,-1,1,-1,1,0);
        RenderOptions options; options.texture_filter = filter;
        Pair pair(scene, options, software);
        const int mag = filter == TextureFilter::Nearest ? 0 : srgb(.5 - 1.0/64);
        pair.render(64,64).check(31,29,{mag,mag,mag,255},"hardware sRGB-before-linear-magnification");
        scene.textures[0] = {256,1,std::vector<Pixel>(256)};
        for (int x = 0; x < 256; ++x) {
            const auto value = static_cast<std::uint8_t>((x/4) % 2 ? 255 : 0);
            scene.textures[0].pixels[x] = {value,value,value,255};
        }
        pair.invalidate_textures();
        scene.triangles.clear();
        quad(scene,0,-1,1,-1,1,0,{2.f/256,0},{1.f+2.f/256,0});
        const int min = filter == TextureFilter::LinearMipmap ? srgb(.5) : 255;
        pair.render(32,32).check(12,3,{min,min,min,255},"minification and selected mip level",4);
        const float step = std::sqrt(32.f), offset = 38.f - 5.5f*step;
        scene.triangles.clear();
        quad(scene,0,-1,1,-1,1,0,{offset/256,0},{(offset+32*step)/256,0});
        const int fractional = filter == TextureFilter::LinearMipmap ? srgb(.75) : 255;
        pair.render(32,32).check(5,9,{fractional,fractional,fractional,255},"trilinear fractional LOD",7);
        if (filter == TextureFilter::LinearMipmap) {
            constexpr auto clamp = SamplerWrap::clamp_to_edge;
            m.base_sampler = BaseSampler{clamp,clamp,SamplerMin::nearest_mipmap_nearest,SamplerMag::nearest};
            scene.triangles.clear();
            quad(scene,0,-1,1,-1,1,0,{2.f/256,0},{1.f+2.f/256,0});
            pair.render(32,32).check(12,3,{min,min,min,255},"authored nearest mip level (already cached texels)",4);
            m.base_sampler->min_filter = SamplerMin::nearest_mipmap_linear;
            const float boundary = 37.f - 5.5f*step;
            scene.triangles.clear();
            quad(scene,0,-1,1,-1,1,0,{boundary/256,0},{(boundary+32*step)/256,0});
            pair.render(32,32).check(5,9,{fractional,fractional,fractional,255},"nearest in-level filter with linear mip selection",7);
            m.base_sampler->min_filter = SamplerMin::linear_mipmap_nearest;
            const float smaller_step = std::exp2(2.25f);
            const float smaller_boundary = 37.f - 5.5f*smaller_step;
            scene.triangles.clear();
            quad(scene,0,-1,1,-1,1,0,{smaller_boundary/256,0},{(smaller_boundary+32*smaller_step)/256,0});
            pair.render(32,32).check(5,9,{fractional,fractional,fractional,255},"linear in-level filter with nearest mip selection",4);
            m.base_sampler = BaseSampler{clamp,clamp,SamplerMin::linear,SamplerMag::nearest};
            scene.triangles.clear();
            quad(scene,0,-1,1,-1,1,0,{.25f/256,0},{1.f+.25f/256,0});
            const int linear_min = srgb(.75);
            pair.render(32,32).check(5,9,{linear_min,linear_min,linear_min,255},"non-mip linear minification is independent of nearest magnification",4);
        }
    }

    RenderScene scene;
    scene.materials.resize(1);
    auto& m = scene.materials[0];
    m.base_texture = 0;
    scene.textures = {{2,2,{{0,0,255,255},{0,255,0,255},{255,0,0,255},{255,255,255,255}}}};
    quad(scene,0,-1,1,-1,1,0,{-.25f,1.25f},{-.25f,1.25f});
    Pair pair(scene, {}, software);
    constexpr auto repeat = SamplerWrap::repeat, mirror = SamplerWrap::mirrored_repeat, clamp = SamplerWrap::clamp_to_edge;
    m.base_sampler = BaseSampler{repeat,repeat,SamplerMin::nearest,SamplerMag::nearest};
    pair.render(64,64).check(32,29,{0,255,0,255},"repeat wraps outside both normalized axes");
    m.base_sampler->wrap_s = mirror;
    pair.render(64,64).check(32,29,{255,0,0,255},"mirrored repeat in S and repeat in T");
    m.base_sampler->wrap_s = repeat; m.base_sampler->wrap_t = mirror;
    pair.render(64,64).check(32,29,{255,255,255,255},"repeat in S and mirrored repeat in T");
    m.base_sampler.reset();
    pair.render(64,64).check(32,29,{0,0,255,255},"inherited clamp after explicit sampler");
    m.base_sampler = BaseSampler{clamp,clamp,SamplerMin::nearest,SamplerMag::linear};
    for (auto& t : scene.triangles) for (auto& v : t.vertices) v.uv = {.4f,.25f};
    pair.render(64,64).check(32,29,{srgb(.7),srgb(.3),0,255},"explicit linear magnification with nearest minification");
    m.base_sampler = BaseSampler{clamp,clamp,SamplerMin::linear,SamplerMag::nearest};
    pair.render(64,64).check(32,29,{255,0,0,255},"explicit nearest magnification with linear minification");
}

void test_mask_and_blend(bool software) {
    RenderScene scene;
    scene.materials.resize(3);
    scene.materials[0].base_color = {1,0,0,.5f};
    scene.materials[0].base_texture = 0;
    scene.materials[0].alpha_cutoff = .5f;
    scene.materials[1].base_color = {0,1,0,1};
    scene.materials[2].base_color = {0,0,1,.5f};
    scene.materials[2].blend = true;
    scene.textures = {{2,1,{{255,255,255,128},{255,255,255,255}}}};
    quad(scene,0,-1,1,-1,1,1);
    quad(scene,1,-1,1,-1,1,0);
    quad(scene,2,-1,1,-1,1,.5f);
    Pair pair(scene, {}, software);
    const int half = srgb(.5);
    auto frame = pair.render(64,64);
    frame.check(16,40,{0,half,half,255},"MASK rejected product exposes both deeper opaque and blend");
    frame.check(48,40,{255,0,0,255},"MASK equality survives and writes opaque reversed depth");
    pair.pick(64,16,40,6); // nearer blend, even though its display alpha is half
    pair.pick(64,48,40,1);
    scene.triangles.resize(2);
    frame = pair.render(64,64);
    frame.check(16,40,{0,0,0,0},"discarded MASK must not leave RGB or alpha");
    pair.pick(64,16,40,0);
    scene.materials[0].base_color[3] = 0;
    scene.materials[0].alpha_cutoff = 0.0f;
    pair.render(64,64).check(48,40,{255,0,0,255},"zero-alpha MASK equality must render opaque");
    pair.pick(64,48,40,1);
}

void octahedron(RenderScene& scene, std::size_t material, float cx) {
    constexpr float r = .64f;
    const Vec3 n[]{{1,0,0},{0,1,0},{-1,0,0},{0,-1,0},{0,0,1},{0,0,-1}};
    const auto corner = [&](int i) -> SceneVertex { return {{cx+r*n[i].x,r*n[i].y,r*n[i].z}, n[i]}; };
    for (int i = 0; i < 4; ++i) {
        scene.triangles.push_back({{corner(i),corner((i+1)%4),corner(4)},material});
        scene.triangles.push_back({{corner((i+1)%4),corner(i),corner(5)},material});
    }
}

void test_outline_and_ink(bool software) {
    RenderScene scene;
    scene.materials.resize(3);
    scene.materials[0].fragment = {{FragmentOp::constant,{}, {0,0,1}}};
    scene.materials[1] = scene.materials[0];
    scene.materials[2].fragment = {{FragmentOp::constant,{}, {0,1,0}}};
    octahedron(scene,0,-1); octahedron(scene,1,1);
    Camera camera; camera.ortho_height = 4;
    Pair pair(scene, {}, software);
    const Rgba shell{255,0,srgb(.25),255}, blue{0,0,255,255}, green{0,255,0,255}, clear{};
    pair.render(128,96,camera).check(59,48,clear,"outline legacy octahedron fixture before opt-in");
    scene.materials[0].toon_outline = ToonOutline{.1f,{1,0,.25f}};
    pair.render(128,96,camera).check(59,48,clear,"thin outline does not reach thick-only pixel");
    scene.materials[0].toon_outline->thickness = .5f;
    const auto outlined = pair.render(128,96,camera);
    outlined.check(59,48,shell,"reverse-Z back-shell culling and linear outline color");
    outlined.check(40,48,blue,"outline respects opaque depth");
    outlined.check(69,48,clear,"outline does not grow an opted-out neighbor");
    scene.materials[0].toon_outline->thickness = .25f;
    for (std::size_t i = 0; i < 8; ++i) for (auto& v : scene.triangles[i].vertices) v.normal = {};
    pair.render(128,96,camera).check(53,43,shell,"flat normal fallback still extrudes outward");

    scene.triangles.clear();
    octahedron(scene,0,-1.25f); octahedron(scene,1,1);
    scene.materials[0].toon_outline->thickness = .5f;
    pair.render(128,96,camera).check(62,48,clear,"outline starts at original pose");
    for (std::size_t i = 0; i < 8; ++i) for (auto& v : scene.triangles[i].vertices) v.position.x += .25f;
    pair.render(128,96,camera).check(62,48,shell,"outline follows live pose without stale geometry");
    quad(scene,2,.02f,.14f,-.22f,.22f,-1.5f);
    pair.render(128,96,camera).check(65,48,shell,"distant opaque geometry does not occlude outline");
    for (std::size_t i = 16; i < 18; ++i) for (auto& v : scene.triangles[i].vertices) v.position.z = .9f;
    pair.render(128,96,camera).check(65,48,green,"near opaque geometry occludes the outline");

    scene.materials[0].toon_outline.reset();
    scene.triangles.clear();
    quad(scene,0,-.8f,0,-.65f,.65f,0);
    quad(scene,2,0,.8f,-.65f,.65f,0);
    camera = {};
    pair.render(160,96,camera).check(79,48,blue,"legacy one-sided ink fixture before opt-in");
    scene.materials[0].toon_interior_ink = ToonInteriorInk{4,{1,0,.25f},20,true};
    const auto inked = pair.render(160,96,camera);
    inked.check(79,48,shell,"ink overlays the authored fragment near the welded boundary");
    inked.check(77,48,shell,"ink retains four-pixel width on the opted-in side");
    inked.check(75,48,blue,"ink does not reach outside its authored width");
    inked.check(81,48,green,"ink does not cross the owning face");
    pair.render(193,144,camera).check(93,72,shell,"ink width stays in viewport pixels after resize");
    for (auto& t : scene.triangles) for (auto& v : t.vertices) {
        v.position.x += .25f;
        if (t.material == 2 && v.position.x > .25f) v.position.z = .8f;
    }
    camera.projection = ProjectionKind::perspective;
    camera.fov_y_degrees = 22.62;
    pair.render(160,96,camera).check(90,48,shell,"ink follows posed perspective geometry and gl_FragCoord reciprocal W");
}
} // namespace

int main(int argc, char** argv) {
    try {
        const bool allow_software = argc == 2 && std::string_view(argv[1]) == "ON";
        test_program_and_lights(allow_software);
        test_sampling(allow_software);
        test_mask_and_blend(allow_software);
        test_outline_and_ink(allow_software);
        std::cout << "Vulkan/OpenGL matched authored material math, sRGB + linear UV2, mip/filter/wrap, MASK/pick, outline, and ink\n";
    } catch (const std::exception& e) {
        std::cerr << "Vulkan material parity: " << e.what() << '\n';
        return 1;
    }
}
