#include "camera.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace domiro;

namespace {
void verify(bool valid, const char* message) { if (!valid) throw std::runtime_error(message); }
bool near(double a, double b) { return std::abs(a-b) < 1e-5; }
std::size_t coverage(const Frame& f) {
    return std::count_if(f.pixels.begin(), f.pixels.end(), [](Pixel p) { return p.a != 0; });
}
Triangle at(float z) { return {{{-1, -1, z}, {1, -1, z}, {0, 1, z}}}; }
}

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--textures") {
            const std::filesystem::path root(argv[2]);
            std::filesystem::create_directories(root);
            write_tga(root / "base.tga", {2, 2, {{0,0,255,255}, {0,255,0,255}, {255,0,0,255}, {255,255,255,255}}});
            write_tga(root / "baked.tga", {2, 1, {{32,32,32,255}, {128,128,128,255}}});
            return 0;
        }
        Camera camera;
        camera.ortho_height = 6;
        camera.near_plane = 0.5;
        camera.far_plane = 8.5;
        const CameraView ortho(camera, {640,480});
        const auto p = ortho.project({2,1.5,1});
        verify(p.in_front && p.inside && near(p.x,480) && near(p.y,120) && near(p.depth,0.5625), "ortho projection");
        const auto ray = ortho.pickRay(0,0);
        verify(near(ray.origin.x,-4) && near(ray.origin.y,3) && near(ray.origin.z,4.5) &&
               near(ray.direction.z,-1) && near(ray.t_max,8), "ortho parallel near-plane ray");
        verify(!ortho.project({0,0,6}).in_front && !ortho.project({0,0,4.75}).inside &&
               !ortho.project({0,0,-4}).inside, "camera near/far/behind visibility");
        const auto alone = render({at(1)},64,48,camera);
        const auto offscreen = render({at(1), {{{90,90,0},{91,90,0},{90,91,0}}}},64,48,camera);
        verify(coverage(alone) > 0 && coverage(alone) == coverage(offscreen), "explicit camera must not refit");
        verify(coverage(render({at(4.75f),at(-4),at(6)},64,48,camera)) == 0, "excluded triangles emitted pixels");
        verify(coverage(render({at(-3.5f)},64,48,camera)) > 0, "far plane boundary disappeared");
        camera.projection = ProjectionKind::perspective;
        camera.fov_y_degrees = 90;
        const CameraView perspective(camera, {640,480});
        verify(near(perspective.project({2,0,1}).x,440) && near(perspective.project({2,0,-3}).x,380), "perspective divide");
        const auto corner = perspective.pickRay(480,120);
        verify(near(corner.origin.z,5) && near(corner.direction.x/-corner.direction.z,2.0/3) &&
               near(corner.direction.y/-corner.direction.z,0.5) && near(corner.t_min * -corner.direction.z,0.5), "perspective ray");
        verify(coverage(render({at(1)},64,48,camera)) > 2 * coverage(render({at(-3)},64,48,camera)), "perspective must shrink with distance");
        const Triangle crossing{{{-1,-1,3},{1,-1,3},{0,1,5.2f}}};
        const auto clipped = coverage(render({crossing},64,48,camera));
        verify(clipped > 0 && clipped < 64*48, "triangle crossing eye/near plane must be clipped");
        camera.target = {1,0,5};
        const CameraView turned(camera, {640,480});
        const auto center = turned.project({1,0,5});
        verify(center.inside && near(center.x,320) && near(turned.pickRay(320,240).direction.x,1), "right-handed off-axis view");
        std::cout << "Camera numerics and CPU clipping passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
