// SPDX-License-Identifier: MIT
#include "effects_test_backend.hpp"
#include "scene.hpp"

#include <algorithm>
#include <iostream>
#include <string_view>

namespace {
using namespace domiro;

struct Range { std::size_t first, last; };

Range quad(RenderScene& scene, std::size_t material, float left, float right, float half_height, float z) {
    const auto begin = scene.triangles.size();
    const SceneVertex a{{left, -half_height, z}, {0, 0, 1}, {0, 1}},
                      b{{right, -half_height, z}, {0, 0, 1}, {1, 1}},
                      c{{left, half_height, z}, {0, 0, 1}, {0, 0}},
                      d{{right, half_height, z}, {0, 0, 1}, {1, 0}};
    scene.triangles.push_back({{a, b, c}, material});
    scene.triangles.push_back({{b, d, c}, material});
    return {begin, scene.triangles.size()};
}

void translate(RenderScene& scene, Range range, float x, float z) {
    for (std::size_t i = range.first; i < range.last; ++i) for (auto& vertex : scene.triangles[i].vertices) {
        vertex.position.x += x;
        vertex.position.z += z;
    }
}

Pixel sample(const Frame& frame, const Camera& camera, Vec3 position) {
    const auto p = CameraView(camera, {frame.width, frame.height}).project(position);
    if (!p.inside) throw std::runtime_error("bad test sample: projected outside camera");
    return frame.pixels.at(static_cast<std::size_t>(p.y) * frame.width + static_cast<std::size_t>(p.x));
}

void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

void receiver(Pixel p, bool lit, const char* label, bool cast_blue = false) {
    const bool valid = p.a == 255 && p.g >= 135 && p.g <= 139 &&
        (cast_blue ? p.r <= 2 : (lit ? p.r >= 216 && p.r <= 220 : p.r <= 2)) &&
        (cast_blue && !lit ? p.b <= 2 : p.b >= 147 && p.b <= 151);
    if (!valid) {
        std::cerr << label << ": observed RGBA " << int(p.r) << ' ' << int(p.g) << ' '
                  << int(p.b) << ' ' << int(p.a) << '\n';
        throw std::runtime_error(label);
    }
}

void verify(int samples, bool allow_software) {
    RenderScene scene;
    scene.light = {{.8f, 0, .6f}, {1, 0, 0}, .7f};
    scene.additional_lights = {{{0, 0, 1}, {0, 0, 1}, .3f}};
    scene.textures = {{1, 1, {{0, 64, 0, 255}}}, {2, 1, {{255, 255, 255, 0}, {255, 255, 255, 255}}}};
    scene.materials.resize(2);
    scene.materials[0].lightmap = 0;
    scene.materials[0].toon_ramp = {{-1, {1, 1, 1}}};
    scene.materials[1].fragment = {{FragmentOp::constant, {}, {1, 0, 1}}};
    const auto floor = quad(scene, 0, -1.45f, 1.45f, 1, 0);
    const auto caster = quad(scene, 1, -.27f, .27f, .28f, .9f);
    for (auto i=floor.first;i<floor.last;++i) scene.triangles[i].receives_shadow=true;
    for (auto i=caster.first;i<caster.last;++i) scene.triangles[i].casts_shadow=true;
    Camera camera;
    camera.ortho_height = 3;
    constexpr int width = 192, height = 144;
    auto options = effects_test::options(allow_software);
    options.msaa_samples = samples;
    {
        effects_test::Session plain(scene, options);
        const auto& device = plain.device();
        std::cout << samples << "x: " << device.driver_interface << ' ' << device.renderer << ' ' << device.version << '\n';
        const auto frame = plain.render(width, height, camera);
        receiver(sample(frame, camera, {-1.2f, 0, 0}), true, "shadow disabled by default");
    }
    options.directional_shadows = true;
    effects_test::Session session(scene, options);
    const auto render = [&] { return session.render(width, height, camera); };
    const auto probe = [&](const Frame& f, float x, float y = 0, float z = 0) { return sample(f, camera, {x, y, z}); };

    const auto first = render();
    const auto warm = session.stats();
    receiver(probe(first, -1.2f), false, "caster blocks selected light only; bake and second light survive");
    receiver(probe(first, 1.2f), true, "unoccluded planar receiver does not self-shadow");
    require(probe(first, 0).r == 255 && probe(first, 0).b == 255, "unlit authored caster color changed");
    require(probe(first, -1.52f).a == 0, "shadow painted transparent background outside receiver");

    scene.light.direction.x = -.8f;
    const auto light_rotated = render();
    receiver(probe(light_rotated, -1.2f), true, "moving light clears old shadow");
    receiver(probe(light_rotated, 1.2f), false, "moving light projects new shadow");
    scene.light.direction.x = .8f;

    translate(scene, caster, .38f, 0);
    const auto caster_moved = render();
    receiver(probe(caster_moved, -1.2f), true, "moving caster clears old shadow");
    receiver(probe(caster_moved, -.7f), false, "moving caster projects new shadow");
    translate(scene, caster, -.38f, 0);

    translate(scene, floor, 0, .45f);
    const auto receiver_moved = render();
    receiver(probe(receiver_moved, -1.2f, 0, .45f), true, "moving receiver does not retain old shadow");
    receiver(probe(receiver_moved, -.6f, 0, .45f), false, "moving receiver intersects new light rays");
    translate(scene, floor, 0, -.45f);

    scene.materials[1].blend = true;
    receiver(probe(render(), -1.2f), true, "BLEND does not cast an opaque shadow");
    scene.materials[1].blend = false;
    scene.light.intensity = 0;
    scene.additional_lights.front().direction = scene.light.direction;
    const auto next_light = render();
    receiver(probe(next_light, -1.2f), false, "first enabled light skips zero-energy entries", true);
    receiver(probe(next_light, 1.2f), true, "selected secondary light still illuminates open receiver", true);
    scene.additional_lights.front().intensity = 0;
    const auto unlit = probe(render(), 1.2f);
    require(unlit.a == 255 && unlit.r == 0 && unlit.b == 0 && unlit.g >= 135, "zero-energy lights disturb baked RGB");
    scene.light.intensity = .7f;
    scene.additional_lights.front() = {{0, 0, 1}, {0, 0, 1}, .3f};

    const auto after_motion = session.stats();
    require(after_motion.context_creations == warm.context_creations && after_motion.program_links == warm.program_links &&
            after_motion.framebuffer_reallocations == warm.framebuffer_reallocations &&
            after_motion.vertex_buffer_reallocations == warm.vertex_buffer_reallocations &&
            after_motion.texture_uploads == warm.texture_uploads && after_motion.sampler_creations == warm.sampler_creations,
            "fixed-size live shadows churned session resources");

    auto& mask = scene.materials[1];
    mask.alpha_cutoff = .75f;
    mask.base_texture = 1;
    mask.base_color[3] = .75f; // Equality is kept; transparent texture half is rejected.
    const auto holes = render();
    receiver(probe(holes, -1.33f), true, "texture alpha hole does not cast");
    receiver(probe(holes, -1.07f), false, "alpha exactly equal to cutoff casts");
    mask.base_color[3] = .7f;
    receiver(probe(render(), -1.07f), true, "MASK base-factor alpha participates in cutoff");
    mask.alpha_cutoff.reset();
    mask.base_texture = -1;

    const auto ortho = camera;
    camera.eye.x = camera.target.x = -1.2f;
    camera.ortho_height = .32;
    receiver(probe(render(), -1.2f), false, "off-camera caster is included in the scene fit");
    camera = ortho;
    camera.projection = ProjectionKind::perspective;
    camera.fov_y_degrees = 29;
    receiver(probe(render(), -1.2f), false, "perspective camera interpolates correct world-space shadow");
    receiver(probe(render(), 1.2f), true, "perspective camera does not alter open receiver lighting");
    if (samples == 1) {
        camera = ortho;
        camera.eye.x = camera.target.x = -.93f; // Zoom in on the right edge of the shadow.
        camera.ortho_height = .08;
        const auto zoom = render();
        require(std::any_of(zoom.pixels.begin(), zoom.pixels.end(), [](Pixel p) {
            return p.a == 255 && p.r > 20 && p.r < 195 && p.g >= 135 && p.g <= 139;
        }), "edge was not filtered by PCF");
    }
    const auto resized = session.render(width + 8, height, camera);
    require(resized.width == width + 8 && session.stats().framebuffer_reallocations == warm.framebuffer_reallocations + 1,
            "viewport resize reallocated the viewport-independent shadow map");
}

void verify_transmission_ownership(bool allow_software) {
    RenderScene scene;
    scene.light.direction={0,0,-1};
    scene.materials.resize(2);
    scene.materials[0].base_color={.4f,.4f,.4f,1};
    scene.materials[0].transmission_tint={1,.2f,0,1};
    scene.materials[0].transmission_depth=1;
    scene.materials[1].fragment={{FragmentOp::constant,{},{0,0,1}}}; // Opaque blue rear geometry.
    const auto floor=quad(scene,0,-.6f,.6f,.6f,0);
    const auto rear=quad(scene,1,-.6f,.6f,.6f,-.025f);
    for (auto i=floor.first;i<floor.last;++i) scene.triangles[i].receives_shadow=true;
    for (auto i=rear.first;i<rear.last;++i) scene.triangles[i].casts_shadow=true;
    auto options=effects_test::options(allow_software);
    options.directional_shadows=true;
    effects_test::Session renderer(scene,options);
    Camera camera;
    camera.ortho_height=2;
    constexpr int width=48,height=48;
    const auto warmed=renderer.render(width,height,camera);
    std::vector<std::uint32_t> warm_owners,disabled_owners;
    renderer.read_mask_pick(warm_owners);
    scene.materials[0].transmission_tint[3]=0;
    const auto disabled=renderer.render(width,height,camera);
    renderer.read_mask_pick(disabled_owners);
    require(warm_owners==disabled_owners,"thin transmission changed R32 ownership");
    const auto center=width*(height/2)+width/2;
    require(warm_owners.at(center)==1 || warm_owners.at(center)==2,"opaque receiver no longer owns its center");
    require(warmed.pixels.at(center).r>100 && warmed.pixels.at(center).b==0 &&
            disabled.pixels.at(center).r==0 && disabled.pixels.at(center).b==0,
            "transmission did not warm the opaque receiver independently of rear color");
    require(std::equal(warmed.pixels.begin(),warmed.pixels.end(),disabled.pixels.begin(),
        [](Pixel a,Pixel b){return a.a==b.a;}),"thin transmission changed alpha or silhouette");
}
} // namespace

int main(int argc, char** argv) {
    try {
        const bool allow_software = argc == 2 && std::string_view(argv[1]) == "ON";
        verify(1, allow_software);
        verify(4, allow_software);
        verify_transmission_ownership(allow_software);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
