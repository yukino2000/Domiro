#include "gpu_gl.hpp"
#include "scene.hpp"

#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

using namespace domiro;

namespace {
void require(bool valid, const char* message) { if (!valid) throw std::runtime_error(message); }
Pixel pixel(const Frame& f, int x, int y) { return f.pixels.at(y * f.width + x); }

void sampler_panel(RenderScene& scene, std::size_t material, float x, float y,
                   float u0, float u1, float v) {
    const SceneVertex a{{x - .75f, y - .75f, 0}, {0, 0, 1}, {u0, v}, {u0, v}};
    const SceneVertex b{{x + .75f, y - .75f, 0}, {0, 0, 1}, {u1, v}, {u1, v}};
    const SceneVertex c{{x + .75f, y + .75f, 0}, {0, 0, 1}, {u1, v}, {u1, v}};
    const SceneVertex d{{x - .75f, y + .75f, 0}, {0, 0, 1}, {u0, v}, {u0, v}};
    scene.triangles.push_back({{a, b, c}, material});
    scene.triangles.push_back({{a, c, d}, material});
}

bool test_base_samplers(RenderOptions options, const Camera& camera) {
    const auto repeat = SamplerWrap::repeat, mirror = SamplerWrap::mirrored_repeat, clamp = SamplerWrap::clamp_to_edge;
    RenderScene scene;
    scene.textures = {
        {2, 2, {{0, 0, 255, 255}, {0, 255, 0, 255}, {255, 0, 0, 255}, {255, 255, 255, 255}}},
        {256, 1, std::vector<Pixel>(256)},
    };
    for (std::size_t x = 0; x < scene.textures[1].pixels.size(); ++x) {
        const auto c = static_cast<std::uint8_t>((x / 4) % 2 ? 255 : 0);
        scene.textures[1].pixels[x] = {c, c, c, 255};
    }
    scene.materials.resize(8);
    for (auto& m : scene.materials) {
        m.base_texture = 0;
        m.fragment = {{FragmentOp::base_color}};
    }
    scene.materials[0].base_sampler = BaseSampler{repeat, repeat, SamplerMin::nearest, SamplerMag::nearest};
    scene.materials[1].base_sampler = BaseSampler{mirror, repeat, SamplerMin::nearest, SamplerMag::nearest};
    scene.materials[2].base_sampler = BaseSampler{repeat, mirror, SamplerMin::nearest, SamplerMag::nearest};
    scene.materials[4].base_sampler = BaseSampler{clamp, clamp, SamplerMin::nearest, SamplerMag::linear};
    scene.materials[5].base_sampler = BaseSampler{clamp, clamp, SamplerMin::linear, SamplerMag::nearest};
    scene.materials[6] = scene.materials[4]; // Same tuple, a separate material slot and texture.
    scene.materials[6].base_texture = scene.materials[7].base_texture = 1;
    scene.materials[7].base_sampler = BaseSampler{clamp, clamp, SamplerMin::nearest_mipmap_nearest, SamplerMag::nearest};
    for (std::size_t i = 0; i < 3; ++i)
        sampler_panel(scene, i, static_cast<float>(i) * 2 - 3, 1, -.25f, -.25f, 1.25f);
    // An explicit linear sampler must not leak into the following inherited slot.
    sampler_panel(scene, 4, -1, -1, .4f, .4f, .25f);
    sampler_panel(scene, 3, 3, 1, -.25f, -.25f, 1.25f);
    sampler_panel(scene, 3, -3, -1, .4f, .4f, .25f);
    sampler_panel(scene, 5, 1, -1, .4f, .4f, .25f);
    sampler_panel(scene, 6, 3, -1, 2.f / 256, 194.f / 256, .5f);

    GlRenderSession session(scene, options);
    Frame first;
    try { first = session.render(128, 64, camera); }
    catch (const std::runtime_error& error) {
        const std::string_view reason(error.what());
        if (options.msaa_samples == 1 || reason.find("is unsupported") == reason.npos) throw;
        std::cout << reason << '\n';
        return false;
    }
    const auto rgb = [&](const Frame& f, int x, int y, int r, int g, int b, int tolerance = 0) {
        const auto p = pixel(f, x, y);
        if (p.a != 255 || std::abs(p.r - r) > tolerance || std::abs(p.g - g) > tolerance || std::abs(p.b - b) > tolerance) {
            std::cerr << x << ',' << y << ": observed RGBA " << int(p.r) << ' ' << int(p.g) << ' ' << int(p.b) << ' '
                      << int(p.a) << "; expected " << r << ' ' << g << ' ' << b << " 255\n";
            throw std::runtime_error("base texture sampling differs from reference");
        }
    };
    rgb(first, 16, 16, 0, 255, 0); // Repeat S/T: (.75, .25).
    rgb(first, 48, 16, 255, 0, 0); // Mirror S: (.25, .25).
    rgb(first, 80, 16, 255, 255, 255); // Mirror T: (.75, .75).
    rgb(first, 112, 16, 0, 0, 255); // Inherited clamp: (0, 1).
    rgb(first, 48, 50, 218, 149, 0, 3); // Explicit linear magnification.
    if (options.texture_filter == TextureFilter::Nearest) rgb(first, 16, 50, 255, 0, 0);
    else rgb(first, 16, 50, 218, 149, 0, 3);
    rgb(first, 80, 50, 255, 0, 0); // Explicit nearest magnification.
    rgb(first, 112, 50, 255, 255, 255); // Explicit nearest minification, 8 texels per pixel.
    require(session.stats().texture_uploads == 2 && session.stats().sampler_creations == 5 &&
            session.stats().texture_mipmap_generations == 0, "different sampler tuples duplicated uploaded texels");

    // Add a mip sampler on a texture already uploaded with a non-mip sampler.
    // The last submitted material uses a sampler even during a 4x session.
    scene.triangles[scene.triangles.size() - 2].material = scene.triangles.back().material = 7;
    for (auto& triangle : scene.triangles) {
        if (triangle.material == 5) for (auto& v : triangle.vertices) v.uv = {-.25f, 1.25f};
    }
    for (int frame = 0; frame < 3; ++frame) {
        const auto image = session.render(128, 64, camera);
        rgb(image, 112, 50, 188, 188, 188, 4); // Mip 3 averages four white + four black texels.
        rgb(image, 16, 16, 0, 255, 0);
        rgb(image, 80, 50, 0, 0, 255); // Authored clamp must also clamp outside UV0.
    }
    const auto& stats = session.stats();
    require(stats.texture_uploads == 2 && stats.sampler_creations == 6 && stats.texture_mipmap_generations == 1 &&
            stats.framebuffer_reallocations == 1 && stats.vertex_buffer_reallocations == 1,
            "changing sampler state or rendering another frame rebuilt cached resources");
    session.invalidate_textures();
    rgb(session.render(128, 64, camera), 112, 50, 188, 188, 188, 4);
    require(stats.texture_uploads == 4 && stats.sampler_creations == 6 && stats.texture_mipmap_generations == 2,
            "texture invalidation did not regenerate exactly one mip chain while retaining samplers");

    // Approximate LOD 2.35, sampling mip-2 near the start of a white texel.
    // Nearest within the level returns white, whereas bilinear or trilinear interpolation does not.
    const float step = std::pow(2.f, 2.35f);
    for (auto& triangle : scene.triangles) {
        if (triangle.material == 7) for (auto& v : triangle.vertices)
            v.uv.u = (69.f - 12.5f * step + (v.position.x > 3.f ? 24.f * step : 0.f)) / 256.f;
    }
    rgb(session.render(128, 64, camera), 112, 50, 255, 255, 255);
    require(stats.texture_mipmap_generations == 2, "fractional LOD regenerated the cached mip chain");

    // With an addressed UV0 sampler, UV2 still uses the project's filtering and clamp.
    scene.materials[4].base_sampler = scene.materials[2].base_sampler;
    scene.materials[4].lightmap = 0;
    scene.materials[4].fragment = {{FragmentOp::baked_light}};
    for (auto& triangle : scene.triangles) {
        if (triangle.material == 4) for (auto& v : triangle.vertices) v.uv2 = {-.25f, 1.25f};
    }
    rgb(session.render(128, 64, camera), 48, 50, 0, 0, 255);
    require(stats.texture_uploads == 5 && stats.sampler_creations == 6 && stats.texture_mipmap_generations == 2,
            "sampling UV2 uploaded more than the separate linear texture");
    std::cout << "base sampling " << options.msaa_samples << "x: shared UV0 texels, independent wraps/min/mag, "
              << "inherited filtering and single cached mip chain verified\n";
    return true;
}

void test_retained_scene(const RenderOptions& options) {
    RenderScene scene;
    scene.textures = {{2, 1, {{0, 0, 255, 0}, {0, 0, 255, 255}}}};
    scene.materials.resize(2);
    scene.materials[0].base_color = {0, 1, 0, 1};
    scene.materials[1].base_texture = 0;
    scene.materials[1].alpha_cutoff = .5f;
    scene.light = {{0, 0, 1}, {1, 1, 1}, 1};
    sampler_panel(scene, 0, 0, 0, 0, 0, .5f);
    sampler_panel(scene, 1, 0, 0, .25f, .25f, .5f);
    for (std::size_t i = 2; i < 4; ++i)
        for (auto& v : scene.triangles[i].vertices) v.position.z = 1;
    GlRenderSession session(scene, options);
    constexpr int extent = 64, x = 34, y = 32;
    const auto render = [&](const Camera& camera) { return session.render(extent, extent, camera); };
    std::vector<std::uint32_t> owners;
    const auto pick = [&] { session.read_mask_pick(owners); return owners[y * extent + x]; };

    Camera camera;
    auto frame = render(camera);
    require(pixel(frame, x, y).g == 255 && pick() > 0 && pick() <= 2,
            "MASK hole disagrees with retained color geometry");
    const auto first = session.stats();
    require(first.scene_pose_uploads == 1 && first.scene_uv_uploads == 1, "initial scene streams not submitted");
    frame = render(camera);
    require(session.stats().scene_pose_uploads == 1 && session.stats().scene_uv_uploads == 1,
            "unchanged scene rewrote geometry");

    for (std::size_t i = 2; i < 4; ++i)
        for (auto& v : scene.triangles[i].vertices) v.uv.u = .75f;
    frame = render(camera);
    require(pixel(frame, x, y).r == 255 && pick() >= 3, "direct UV edit did not update color and MASK pick");
    require(session.stats().scene_uv_uploads == 2 && session.stats().scene_pose_uploads == 1,
            "UV edits did not remain independent of the pose stream");

    for (std::size_t i = 2; i < 4; ++i)
        for (auto& v : scene.triangles[i].vertices) v.normal = {0, 0, -2};
    frame = render(camera);
    require(pixel(frame, x, y).r > 100 && pixel(frame, x, y).r < 200 && pick() >= 3,
            "direct authored normal edit did not reach lighting");
    require(session.stats().scene_uv_uploads == 2 && session.stats().scene_pose_uploads == 2,
            "normal edit rewrote the UV stream");

    camera.projection = ProjectionKind::perspective;
    camera.eye = {1, .5f, 5};
    camera.fov_y_degrees = 24;
    camera.near_plane = .25;
    camera.far_plane = 100;
    auto perspective = render(camera);
    session.read_mask_pick(owners);
    const auto perspective_owners = owners;
    require(perspective_owners[y * extent + x] >= 3, "perspective reverse depth did not select the nearer triangle");
    if (first.scene_gpu_projection_frames != 0)
        require(session.stats().scene_pose_uploads == 2 && session.stats().scene_gpu_projection_frames == 5,
                "camera-only edit rewrote authored-normal GPU geometry");
    const auto gpu_frames = session.stats().scene_gpu_projection_frames;

    // Uniform binary scaling preserves perspective NDC but forces the numeric
    // guard onto CPU projection. Compare every color and ownership pixel.
    constexpr float scale = 0x1p41f;
    const auto scale_point = [](Vec3& v, float factor) { v = {v.x*factor, v.y*factor, v.z*factor}; };
    for (auto& t : scene.triangles) for (auto& v : t.vertices) scale_point(v.position, scale);
    auto large = camera;
    scale_point(large.eye, scale);
    large.near_plane *= scale;
    large.far_plane *= scale;
    frame = render(large);
    session.read_mask_pick(owners);
    require(session.stats().scene_gpu_projection_frames == gpu_frames &&
            owners == perspective_owners &&
            std::memcmp(frame.pixels.data(), perspective.pixels.data(), frame.pixels.size() * sizeof(Pixel)) == 0,
            "GPU projection or numeric CPU fallback changed perspective coverage, color or MASK ownership");

    for (auto& t : scene.triangles) for (auto& v : t.vertices) scale_point(v.position, 1 / scale);
    scene.triangles.back().material = scene.materials.size();
    bool rejected = false;
    try { (void)render(camera); }
    catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "same-size topology edit accepted an invalid material slot");
    scene.triangles.back().material = 0;
    scene.triangles[2].material = 0;
    require(pixel(render(camera), x, y).g != 0 && pick() >= 3, "valid topology edit did not replace retained runs");
    scene.triangles[2].vertices[0].uv2.u = std::numeric_limits<float>::infinity();
    rejected = false;
    try { (void)render(camera); }
    catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "non-finite direct UV2 edit reused a cached stream");
    scene.triangles[2].vertices[0].uv2.u = 0;
    require(pixel(render(camera), x, y).g != 0, "corrected UV2 did not recover after rejection");
    std::cout << "retained UV/pose streams, perspective/CPU equivalence, and live MASK topology verified (GPU projected frames: "
              << gpu_frames << ")\n";
}
}

int main(int argc, char** argv) {
    try {
        RenderOptions options;
        options.allow_software = argc == 2 && std::string_view(argv[1]) == "ON";
        Camera camera;
        camera.ortho_height = 4;
        RenderScene scene;
        scene.textures = {{1, 1, {{255, 255, 255, 255}}}, {1, 1, {{0, 0, 0, 255}}}};
        scene.materials = {{{1, 1, 1, 1}, 0, 1, false}};
        scene.triangles.resize(1);
        auto& vertices = scene.triangles.front().vertices;
        vertices[0].position = {-1, -1, 0};
        vertices[1].position = {1, -1, 0};
        vertices[2].position = {0, 1, 0};
        scene.light = {{0, 0, 1}, {1, 0, 0}, 1};
        scene.additional_lights = {{{0, 0, -1}, {0, 0, 1}, 1}};
        GlRenderSession session(scene, options);
        const auto initial_links = session.stats().program_links;
        const auto& device = session.device();
        std::cout << device.driver_interface << ": " << device.vendor << " / " << device.renderer << " / " << device.version << '\n';
        if (device.known_software) {
            bool blocked = false;
            try { GlRenderSession denied(scene); }
            catch (const std::runtime_error& e) { blocked = std::string_view(e.what()).find("driver is software") != std::string_view::npos; }
            require(blocked, "persistent device silently accepted software GL");
        }
        const auto first = session.render(64, 48, camera);
        const auto center = pixel(first, 32, 24);
        require(center.r == 255 && center.g == 0 && center.b >= 147 && center.b <= 151 && center.a == 255,
                "both directional lights must reach the first frame (rear light contributes a toon shadow band)");
        const auto offline = render_gl(scene, 64, 48, options, camera);
        require(pixel(offline, 32, 24).b == center.b, "offline call changed material lighting behavior");
        for (auto& v : vertices) v.position.x += 1.5f;
        scene.additional_lights.clear();
        const auto moved = session.render(64, 48, camera);
        const auto right = pixel(moved, 50, 24);
        require(pixel(moved, 32, 24).a == 0 && right.r == 255 && right.b == 0 && right.a == 255,
                "deformed positions, light update or offscreen clear lost after interleaved device use");
        auto stats = session.stats();
        require(stats.context_creations == 1 && stats.program_links == initial_links && stats.framebuffer_reallocations == 1 &&
                stats.texture_uploads == 2 && stats.vertex_buffer_reallocations == 1 && stats.frames_rendered == 2,
                "same-size animation reallocated cached GL objects");
        const auto resized = session.render(96, 48, camera);
        require(pixel(resized, 66, 24).r == 255 && pixel(resized, 48, 24).a == 0 &&
                session.stats().framebuffer_reallocations == 2 && session.stats().texture_uploads == 2,
                "viewport resize failed or reuploaded scene textures");
        scene.light.color = {1, 1, 1};
        scene.textures.front().pixels.front() = {0, 255, 0, 255};
        session.invalidate_textures();
        const auto refreshed = session.render(96, 48, camera);
        const auto updated = pixel(refreshed, 66, 24);
        require(updated.g == 255 && updated.r == 0 && updated.b == 0 && updated.a == 255,
                "explicit texture invalidation produced stale readback");
        stats = session.stats();
        require(stats.context_creations == 1 && stats.program_links == initial_links && stats.framebuffer_reallocations == 2 &&
                stats.texture_uploads == 4 && stats.vertex_buffer_reallocations == 1 && stats.frames_rendered == 4,
                "texture refresh rebuilt unrelated GPU resources");

        auto& fragment = scene.materials.front().fragment;
        fragment = {{FragmentOp::constant, {}, {1, 0, 0}}, {FragmentOp::clamp, {0}}};
        const auto red = pixel(session.render(96, 48, camera), 66, 24);
        require(red.r == 255 && red.g == 0 && red.b == 0 && red.a == 255, "authored RGB did not replace the diffuse formula");
        fragment[1].refs[0] = 1;
        bool rejected = false;
        try { (void)session.render(96, 48, camera); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "direct API accepted a cyclic fragment dependency");
        fragment.resize(1);
        fragment[0].literal = {0, 0, 1};
        const auto blue = pixel(session.render(96, 48, camera), 66, 24);
        require(blue.r == 0 && blue.g == 0 && blue.b == 255 && blue.a == 255, "edited program reused stale uniforms");
        fragment.clear();
        const auto restored = pixel(session.render(96, 48, camera), 66, 24);
        require(restored.g == 255 && restored.r == 0 && restored.b == 0 && restored.a == 255, "removed program did not restore diffuse shading");
        stats = session.stats();
        require(stats.context_creations == 1 && stats.program_links == initial_links && stats.framebuffer_reallocations == 2 &&
                stats.texture_uploads == 4 && stats.vertex_buffer_reallocations == 1 && stats.frames_rendered == 7,
                "fragment edits rebuilt cached GL objects");
        std::cout << "7 readbacks; cached context, programs, attachments, textures and VBO verified\n";
        auto linear = options;
        linear.texture_filter = TextureFilter::Linear;
        test_retained_scene(options);
        require(test_base_samplers(linear, camera), "single-sample base sampler test did not run");
        bool verified_msaa = false;
        options.texture_filter = TextureFilter::Nearest;
        for (const int samples : {4, 2, 8}) {
            options.msaa_samples = samples;
            if ((verified_msaa = test_base_samplers(options, camera))) break;
        }
        require(verified_msaa, "no exact MSAA mode available for base sampler test");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
