// SPDX-License-Identifier: MIT
#include "gpu.hpp"
#include "local_shadow.hpp"
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace domiro;
constexpr int size = 160;
void require(bool ok, const char* context) { if (!ok) throw std::runtime_error(context); }

void quad(RenderScene& scene, Vec3 center, float half, std::size_t material, bool cast, bool receive) {
    const auto x = center.x, y = center.y, z = center.z;
    const Vec3 points[]{{x-half,y-half,z},{x+half,y-half,z},{x+half,y+half,z},{x-half,y+half,z}};
    const int indices[][3]{{0,1,2},{0,2,3}};
    for (const auto& row : indices) {
        SceneTriangle triangle;
        triangle.material = material;
        triangle.render_layers = cast ? 2 : 1;
        triangle.casts_shadow = cast;
        triangle.receives_shadow = receive;
        for (int i = 0; i < 3; ++i) triangle.vertices[i] = {points[row[i]], {0,0,1}};
        scene.triangles.push_back(triangle);
    }
}
RenderScene fixture(SceneLightKind kind) {
    RenderScene scene;
    scene.materials.resize(2);
    scene.light.kind = kind;
    scene.light.position = {0,0,4};
    scene.light.direction = {0,0,-1};
    scene.light.range = 8;
    scene.light.spot_angle_degrees = 25;
    scene.light.decay = 0;
    scene.light.intensity = 3;
    scene.light.shadows = true;
    quad(scene, {0,0,0}, 2, 0, false, true);
    quad(scene, {0,0,2}, .35f, 1, true, false);
    return scene;
}
unsigned red(const Frame& frame, int x = size/2, int y = size/2) {
    unsigned sum = 0;
    for (int j = y-2; j <= y+2; ++j) for (int i = x-2; i <= x+2; ++i) {
        const auto pixel = frame.pixels.at(j*size+i);
        require(pixel.a == 255, "shadow sample missed the receiver");
        sum += pixel.r;
    }
    return sum/25;
}
void verify(RenderOptions options, Camera camera, SceneLightKind kind) {
    auto scene = fixture(kind);
    const auto view = CameraView(camera,{size,size});
    local_shadow::Plan fit;
    const std::vector<Vec3> ordinary;
    fit.prepare(scene, view, {ordinary,ordinary}, false);
    require(fit.faces.size() == (kind == SceneLightKind::Omni ? 6 : 1), "incorrect number of light faces");
    RenderSession renderer(scene, options);
    require(renderer.device().backend==options.backend && !renderer.device().known_software,"hardware backend fell back");
    auto sample = [&] { return renderer.render_final(size,size,camera); };
    const auto shadow = red(sample());
    scene.triangles[2].casts_shadow = scene.triangles[3].casts_shadow = false;
    const auto no_caster = red(sample());
    scene.triangles[2].casts_shadow = scene.triangles[3].casts_shadow = true;
    scene.triangles[0].receives_shadow = scene.triangles[1].receives_shadow = false;
    const auto no_receiver = red(sample());
    scene.triangles[0].receives_shadow = scene.triangles[1].receives_shadow = true;
    scene.light.shadows = false;
    const auto light_off = red(sample());
    scene.light.shadows = true;
    scene.materials[1].alpha_cutoff = .5f;
    scene.materials[1].base_color[3] = 0;
    const auto masked = red(sample());
    scene.materials[1].base_color[3] = 1;
    const auto solid = red(sample());
    std::cout << (kind==SceneLightKind::Omni ? "Omni" : "Spot") << " shadow=" << shadow
        << " no_caster=" << no_caster << " no_receiver=" << no_receiver << " off=" << light_off
        << " masked=" << masked << " solid=" << solid << '\n';
    require(shadow + 64 < no_caster && solid + 64 < masked, "local depth or MASK coverage did not shadow");
    require(no_receiver == no_caster && light_off == no_caster && masked == no_caster,
        "a shadow leaked outside its opt-in controls");

    // An off-camera receiver must not cause a first atlas allocation even
    // though both triangle roles and the light opt-in are present.
    Camera empty_camera = camera;
    empty_camera.eye.x = empty_camera.target.x = 10;
    fit.prepare(scene, CameraView(empty_camera,{size,size}), {ordinary,ordinary}, false);
    require(!fit.active(), "off-camera receiver activated a local light");
    RenderSession idle(scene,options);
    idle.render(size,size,empty_camera);
    const auto first = idle.stats().framebuffer_reallocations;
    idle.render(size,size,camera);
    require(idle.stats().framebuffer_reallocations == first+1,"local atlas was allocated before first eligible camera");
}
}
int main(int argc, char** argv) try {
    require(argc>=2 && argc<=3,"usage: domiro-local-shadow-probe opengl|vulkan [--taa]");
    RenderOptions options;
    options.backend = parse_render_backend(argv[1]);
    options.temporal_aa = argc==3 && std::string_view(argv[2])=="--taa";
    require(options.backend==RenderBackend::OpenGL || options.backend==RenderBackend::Vulkan,"hardware backend required");
    Camera camera;
    camera.eye = {0,0,6};
    camera.ortho_height = 4;
    camera.cull_mask = 1;
    for (auto kind : {SceneLightKind::Omni,SceneLightKind::Spot}) verify(options,camera,kind);
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
