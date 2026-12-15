#include "gpu_gl.hpp"
#include "scene.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace domiro;

namespace {
void require(bool valid, const char* message) { if (!valid) throw std::runtime_error(message); }
Pixel pixel(const Frame& f, int x, int y) { return f.pixels.at(y * f.width + x); }
bool near(int value, int expected, int tolerance = 2) { return std::abs(value - expected) <= tolerance; }
int srgb(double linear) {
    return int(std::lround(255 * (linear <= .0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1 / 2.4) - .055)));
}

SceneVertex vertex(float x, float y, float z, float u = 0, float v = 0) {
    return {{x, y, z}, {0, 0, 1}, {u, v}, {u, v}};
}
void quad(RenderScene& scene, std::size_t material, float z, float left = 0, float right = 1) {
    const auto a = vertex(-1, -1, z, left, 1), b = vertex(1, -1, z, right, 1);
    const auto c = vertex(1, 1, z, right, 0), d = vertex(-1, 1, z, left, 0);
    scene.triangles.push_back({{a, b, c}, material});
    scene.triangles.push_back({{a, c, d}, material});
}
SceneTriangle slash(std::size_t material, float z) {
    return {{vertex(-.81f, -.76f, z), vertex(.78f, -.63f, z), vertex(-.12f, .83f, z)}, material};
}

void test_msaa(RenderOptions options) {
    RenderScene scene;
    scene.materials = {{{1, 0, 0, .5f}, -1, -1, true}, {{0, 1, 0, .5f}, -1, -1, true}};
    scene.triangles = {slash(1, .25f), slash(0, 0)}; // Deliberately submit near before far.
    const auto legacy = render_gl(scene, 64, 64, options, Camera{});
    for (const auto p : legacy.pixels) require(p.a == 0 || near(p.a, 191, 1), "off introduced partial coverage");
    const auto center = pixel(legacy, 32, 32);
    require(near(center.a, 191) && near(center.r, srgb(1.0 / 3)) && near(center.g, srgb(2.0 / 3)),
            "off changed the legacy transparent result");

    for (const int samples : {0, 3, 16}) {
        options.msaa_samples = samples;
        bool refused = false;
        try { GlRenderSession invalid(scene, options); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "unsupported MSAA option accepted");
    }
    options.msaa_samples = 1;
    auto invalid_filter = options;
    invalid_filter.texture_filter = static_cast<TextureFilter>(-1);
    bool refused_filter = false;
    try { GlRenderSession invalid(scene, invalid_filter); }
    catch (const std::invalid_argument&) { refused_filter = true; }
    require(refused_filter, "unsupported texture filter accepted");

    int verified = 0;
    options.texture_filter = TextureFilter::LinearMipmap;
    for (const int samples : {2, 4, 8}) {
        options.msaa_samples = samples;
        scene.materials.resize(2);
        scene.materials[1].base_color = {0, 1, 0, .5f};
        scene.materials[1].blend = true;
        scene.triangles = {slash(1, .25f), slash(0, 0)};
        bool first_frame = true;
        try {
            GlRenderSession session(scene, options);
            const auto blended = session.render(64, 64, Camera{});
            first_frame = false;
            int edges = 0;
            require(pixel(blended, 32, 32).a == 191, "wrong alpha over compositing at triangle interior");
            for (const auto p : blended.pixels) {
                if (p.a == 0) {
                    require(!(p.r || p.g || p.b), "uncovered MSAA sample left nonzero transparent RGB");
                    continue;
                }
                require(near(p.r, srgb(1.0 / 3)) && near(p.g, srgb(2.0 / 3)) && p.b == 0,
                        "MSAA layered transparent edge lost straight color after resolve");
                if (p.a < 190) ++edges;
            }
            require(edges > 40, "MSAA did not produce partial coverage along the transparent edge");

            // Use the prior transparent alpha to recover the exact coverage of
            // a white triangle over an opaque black plane. An sRGB-byte average
            // instead of a linear-light average fails at every partial pixel.
            scene.materials[1].base_color = {1, 1, 1, 1};
            scene.materials[1].blend = false;
            scene.materials.push_back({{0, 0, 0, 1}});
            scene.triangles = {slash(1, .25f)};
            quad(scene, 2, 0);
            const auto opaque = session.render(64, 64, Camera{});
            for (std::size_t i = 0; i < opaque.pixels.size(); ++i) {
                const int covered = int(std::lround(blended.pixels[i].a * samples / (255 * .75)));
                const int expected = srgb(double(covered) / samples);
                const auto p = opaque.pixels[i];
                require(p.a == 255 && near(p.r, expected) && near(p.g, expected) && near(p.b, expected),
                        "MSAA did not resolve per-sample depth/color in linear light");
            }

            // Oversized requests fail before they allocate or disturb the cached target.
            bool refused = false;
            try { (void)session.render(4096, 4096, Camera{}); }
            catch (const std::runtime_error& e) { refused = std::string_view(e.what()).find("attachment budget") != std::string_view::npos; }
            require(refused, "large MSAA framebuffer did not hit the attachment budget");
            require(session.stats().framebuffer_reallocations == 1, "same-size MSAA draws reallocated attachments");
            const auto resized = session.render(96, 96, Camera{});
            require(pixel(resized, 48, 48).r == 255 && pixel(resized, 2, 2).r == 0,
                    "MSAA resize lost the lit draw or resolve state");
            const auto& stats = session.stats();
            require(stats.context_creations == 1 && stats.framebuffer_reallocations == 2 && stats.frames_rendered == 3,
                    "MSAA did not preserve session resources through resize");

            const std::vector<Triangle> triangle{{{{-.81f, -.76f, 0}, {.78f, -.63f, 0}, {-.12f, .83f, 0}}}};
            RenderOptions flat_options;
            flat_options.allow_software = options.allow_software;
            flat_options.msaa_samples = samples;
            const auto unlit = render_gl(triangle, 64, 64, flat_options, Camera{});
            int unlit_edges = 0;
            for (const auto p : unlit.pixels) {
                if (p.a > 0 && p.a < 255) ++unlit_edges;
                if (p.a > 0) require(near(p.r, 100) && near(p.g, 192) && near(p.b, 240),
                                     "MSAA changed the legacy unlit palette or darkened a straight edge");
            }
            require(unlit_edges > 40, "unlit MSAA did not resolve partial coverage");

            scene.materials[2] = {{1, 1, 1, 1}, 0};
            scene.textures = {{2, 1, {{0, 0, 0, 255}, {255, 255, 255, 255}}}};
            scene.triangles.clear();
            quad(scene, 2, 0);
            for (int frame = 0; frame < 2; ++frame) {
                const auto sampled = session.render(96, 96, Camera{});
                require(near(pixel(sampled, 47, 37).r, srgb(.5 - 1.0 / 96)),
                        "scene texture bindings did not survive the MSAA resolve pass");
            }
            require(session.stats().texture_uploads == 1 && session.stats().framebuffer_reallocations == 2,
                    "combined texture filtering and MSAA rebuilt cached resources");
            ++verified;
            std::cout << "MSAA " << samples << "x: " << edges
                      << " layered edge pixels; linear opaque edge, unlit palette and cached mip sampling verified\n";
        } catch (const std::runtime_error& e) {
            const auto reason = std::string_view(e.what());
            if (!first_frame || reason.find("is unsupported") == reason.npos) throw;
            std::cout << "MSAA " << samples << "x: exact hardware refusal: " << reason << '\n';
        }
    }
    require(verified > 0, "none of the requested MSAA modes could be verified on this device");
}

void test_textures(RenderOptions options) {
    RenderScene scene;
    scene.materials.resize(1);
    scene.textures.resize(1);
    for (const auto filter : {TextureFilter::Nearest, TextureFilter::Linear, TextureFilter::LinearMipmap}) {
        options.texture_filter = filter;
        scene.materials[0].base_texture = 0;
        scene.materials[0].lightmap = -1;
        scene.light.intensity = 1;
        scene.textures[0] = {2, 1, {{0, 0, 0, 255}, {255, 255, 255, 255}}};
        scene.triangles.clear();
        quad(scene, 0, 0);
        GlRenderSession session(scene, options);
        const auto magnified = session.render(64, 64, Camera{});
        const bool nearest = filter == TextureFilter::Nearest;
        if (nearest) {
            require(pixel(magnified, 31, 29).r == 0 && pixel(magnified, 32, 29).r == 255,
                    "nearest magnification interpolated texels");
        } else {
            require(near(pixel(magnified, 31, 29).r, srgb(.5 - 1.0 / 64)),
                    "linear magnification did not interpolate sRGB base texels in linear light");
        }

        // A 4-white/4-black stripe pattern projects to 8 texels per pixel.
        // With a phase offset, the base level samples only white, but mip 3 is 50% grey.
        scene.textures[0] = {256, 1, std::vector<Pixel>(256)};
        for (int x = 0; x < 256; ++x) {
            const auto value = static_cast<std::uint8_t>((x / 4) % 2 ? 255 : 0);
            scene.textures[0].pixels[x] = {value, value, value, 255};
        }
        session.invalidate_textures();
        scene.triangles.clear();
        quad(scene, 0, 0, 2.f / 256, 1.f + 2.f / 256);
        const auto minified = session.render(32, 32, Camera{});
        const bool mip = filter == TextureFilter::LinearMipmap;
        const int expected_min = mip ? srgb(.5) : 255;
        for (int x = 3; x < 29; ++x) require(near(pixel(minified, x, 3).r, expected_min, 4),
                                           "minification did not use the requested texture filter");

        // LOD 2.5 at x=5, centered on a white mip-2 texel; mip 3 is .5.
        // The result must be near .75 linear, not either adjacent mip level.
        const float step = std::sqrt(32.f);
        const float offset = 38.f - 5.5f * step;
        scene.triangles.clear();
        quad(scene, 0, 0, offset / 256, (offset + 32 * step) / 256);
        const auto fractional = pixel(session.render(32, 32, Camera{}), 5, 9).r;
        require(near(fractional, mip ? srgb(.75) : 255, 7), "fractional LOD did not blend adjacent mip levels");
        require(session.stats().texture_uploads == 2, "same-size animated UVs rebuilt the texture or mip chain");

        scene.materials[0].base_texture = -1;
        scene.materials[0].lightmap = 0;
        scene.light.intensity = 0;
        scene.textures[0] = {2, 1, {{0, 0, 0, 255}, {128, 128, 128, 255}}};
        session.invalidate_textures();
        scene.triangles.clear();
        quad(scene, 0, 0);
        const auto lightmap = pixel(session.render(64, 64, Camera{}), 31, 29).r;
        require(near(lightmap, nearest ? 0 : srgb((128.0 / 255) * (.5 - 1.0 / 64))),
                "filter did not retain linear-light UV2 texture data");
        std::cout << (nearest ? "nearest" : mip ? "linear-mipmap" : "linear") << ": minified "
                  << int(pixel(minified, 12, 3).r) << ", fractional LOD " << int(fractional)
                  << ", magnified lightmap " << int(lightmap) << '\n';
    }
}

void test_retained_flat(const RenderOptions& options) {
    constexpr int extent = 64;
    const Camera camera{};
    std::vector<Triangle> triangles{{{{-.8f, -.8f, 0}, {.8f, -.8f, 0}, {0, .8f, 0}}}};
    GlRenderSession session(triangles, options, false);
    require(pixel(session.render(extent, extent, camera), 32, 32).a == 255,
            "flat triangle should cover center before deformation");
    const auto warm = session.stats();
    for (auto& v : triangles.front()) v.x += 5;
    require(pixel(session.render(extent, extent, camera), 32, 32).a == 0,
            "flat retained stream used stale geometry or depth after deformation");
    for (auto& v : triangles.front()) v.x -= 5;
    require(pixel(session.render_final(extent, extent, camera), 32, 32).a == 255,
            "flat retained stream failed to update positions in its existing buffer");
    const auto& after = session.stats();
    require(after.context_creations == warm.context_creations && after.program_links == warm.program_links &&
            after.vertex_buffer_reallocations == warm.vertex_buffer_reallocations &&
            after.framebuffer_reallocations == warm.framebuffer_reallocations,
            "rendering flat geometry across updates recreated retained resources");
}
} // namespace

int main(int argc, char** argv) {
    try {
        RenderOptions options;
        options.allow_software = argc == 2 && std::string_view(argv[1]) == "ON";
        const auto device = query_gl_device();
        std::cout << device.driver_interface << ": " << device.vendor << " / " << device.renderer << " / " << device.version << '\n';
        test_msaa(options);
        test_textures(options);
        test_retained_flat(options);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
