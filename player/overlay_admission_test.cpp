// SPDX-License-Identifier: MIT
#include "overlay_admission.hpp"
#include <iostream>

namespace {
using namespace domiro;
using namespace domiro::player;
using domiro::dynamics::TriangleRange;

void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

template<class Action>
void rejects(Action action, const char* message) {
    try { action(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error(message);
}

void check_admission() {
    Frame frame{8, 8, std::vector<Pixel>(64, {0, 0, 0, 255})};
    Camera camera;
    camera.ortho_height = 8;
    const Triangle granted{{{-3, 3, 0}, {3, 3, 0}, {-3, -3, 0}}};
    std::vector<Triangle> geometry{granted};
    std::vector<TriangleRange> grants{{0, 1}};
    OverlayAdmission admission;
    const auto at = [&](int x, int y) {
        return admission.build(frame, camera, geometry, grants).at(static_cast<std::size_t>(y)*frame.width + x);
    };
    require(at(2, 2) && !at(6, 6) && at(1, 1), "integer pixel coverage changed");
    frame.pixels[2 * 8 + 2].a = 127;
    require(!at(2, 2), "alpha below the input threshold was admitted");
    frame.pixels[2 * 8 + 2].a = 128;
    require(at(2, 2), "alpha at the input threshold was not admitted");

    geometry.push_back(granted);
    require(!at(2, 2), "equal-depth ungranted occluder admitted input");
    for (auto& vertex : geometry.back()) vertex.z = 1;
    require(!at(2, 2), "front-most ungranted occluder admitted input");
    grants[0].offset = 1; // Change the contents without changing vector identity or size.
    require(at(2, 2), "same-size change of grants left stale eligibility");
    std::reverse(geometry.begin(), geometry.end());
    require(!at(2, 2), "grant behind ungranted geometry admitted input");
    for (auto& vertex : geometry.front()) vertex.z = -1;
    require(at(2, 2), "ungranted geometry behind the grant blocked input");
    geometry.front() = geometry.back();
    require(!at(2, 2), "equal-depth earlier occluder admitted input");

    geometry.pop_back();
    rejects([&]{ at(2, 2); }, "invalid overlay admission range");
    grants[0] = {0, 1};
    std::swap(geometry.front()[0], geometry.front()[2]);
    require(at(2, 2), "reversed winding or rebuild after failed range validation changed coverage");
    geometry.front()[1].x = 9; // Intersects the side clip plane.
    require(at(2, 2) && !at(0, 0), "side-plane clipping changed admission");
    for (auto& vertex : geometry.front()) vertex.x += 20;
    require(!at(2, 2), "offscreen geometry kept stale admission");

    frame = {16, 16, std::vector<Pixel>(256, {0, 0, 0, 255})};
    camera = {};
    camera.projection = ProjectionKind::perspective;
    camera.eye = {0, 0, 0};
    camera.target = {0, 0, -1};
    camera.near_plane = 1;
    camera.far_plane = 5;
    geometry.front() = {{{0, 0.4f, -0.5f}, {-1, -1, -2}, {1, -1, -2}}};
    require(at(8, 10) && !at(8, 2), "perspective near-plane or resized mask changed coverage");
    // A small forehead-sized grant and an ungranted nearer triangle. Compare
    // bounded and ordinary full-viewport depth testing, including near clipping.
    geometry.push_back({{{-.06f,.01f,-1.1f},{.06f,.01f,-1.1f},{0,-.4f,-1.1f}}});
    geometry.resize(25,Triangle{{{91,0,-2},{92,0,-2},{91,1,-2}}});
    const auto small=admission.build(frame,camera,geometry,grants);
    grants.push_back({2,22}); // only off-screen grants, same visible geometry
    require(small==admission.build(frame,camera,geometry,grants),"narrow grant accelerated mask changed visible depth winners");
    grants.clear();
    require(admission.build(frame, camera, geometry, grants).empty(), "no grants left a usable mask");

    camera = {};
    const Triangle full{{{-1, 1, 0}, {1, 1, 0}, {-1, -1, 0}}};
    geometry.assign(129, full);
    frame = {512, 512, std::vector<Pixel>(512 * 512)};
    grants = {{0, 1}};
    rejects([&]{ at(2, 2); }, "overlay grant hit-test budget exceeded");
}

void check_ortho_crop_boundaries() {
    const Triangle grant{{{-3,3,0},{3,3,0},{-3,-3,0}}};
    const Triangle leftTouch{{{-4,2,1},{-3,2,1},{-4,1,1}}};
    const Triangle topTouch{{{0,3,1},{-1,4,1},{1,4,1}}};
    const auto outside = std::nextafter(-3.f,-4.f);
    const Triangle leftMiss{{{-4,1,1},{outside,1,1},{-4,0,1}}};
    const Triangle clipped{{{-90,0,1},{-2,0,1},{-2,1,1}}};
    const Triangle filler{{{90,0,0},{91,0,0},{90,1,0}}};
    std::vector<Triangle> geometry{grant,leftTouch,topTouch,leftMiss,clipped};
    geometry.resize(64,filler);
    Frame frame{16,16,std::vector<Pixel>(256,{0,0,0,255})};
    Camera camera;
    camera.ortho_height = 16;
    OverlayAdmission cropped, full;
    std::vector<TriangleRange> narrow{{0,1}}, wide{{0,1},{5,59}};
    const auto check = [&] {
        const auto& mask = cropped.build(frame,camera,geometry,narrow);
        require(mask == full.build(frame,camera,geometry,wide), "orthographic crop changed full pixel mask");
        return mask;
    };
    const auto mask = check();
    require(!mask[6*16+5] && !mask[5*16+8], "exact crop-edge occluder was rejected");
    require(!mask[8*16+5] && mask[9*16+5], "side-plane clipped occluder changed");
    geometry[4] = filler;
    frame.pixels[8*16+5].a = 128;
    frame.pixels[9*16+5].a = 127;
    const auto changed = check();
    require(changed[7*16+5] && changed[8*16+5] && !changed[9*16+5],
            "subpixel miss, stale occluder depth or changed alpha");
    for (auto& p : geometry[0]) { p.x += 4; p.y -= 1; p.z -= 1; }
    camera.eye.x = camera.target.x = 1;
    check();
    narrow[0] = wide[0] = {2,1};
    check();
}

void check_retained_crop() {
    Frame frame{8, 6, std::vector<Pixel>(48, {0, 0, 0, 255})};
    std::vector<std::uint32_t> owners(frame.pixels.size(), 1);
    std::vector<TriangleRange> grants{{0, 1}};
    OverlayAdmission admission;
    const overlay_detail::PixelBox old{1, 1, 3, 3}, moved{5, 2, 7, 4};
    auto blue = admission.build_masked(frame, owners, 1, grants, &old);
    require(blue[9] && !blue[21], "GPU owner crop changed mask outside active alpha");
    frame.pixels[21].a = 127;
    frame.pixels[22].a = 128;
    owners[23] = 2;
    const auto& next = admission.build_masked(frame, owners, 1, grants, &moved);
    require(!next[9] && !next[21] && next[22] && !next[23], "stale GPU owner or alpha survived crop movement");
    frame = {12, 4, std::vector<Pixel>(48, {0, 0, 0, 255})}; // Same allocation size, new stride.
    const overlay_detail::PixelBox tiny{11, 3, 11, 3};
    const auto& resized = admission.build_masked(frame, owners, 1, grants, &tiny);
    require(!resized[22] && resized[47], "same-area resize reused stale mask coordinates");
    const overlay_detail::PixelBox noAlpha{};
    const auto& clear = admission.build_masked(frame, owners, 1, grants, &noAlpha);
    require(std::none_of(clear.begin(), clear.end(), [](auto b) { return b != 0; }), "blank GPU frame kept old hits");
}

void check_alpha_roi() {
    Frame frame{10, 10, std::vector<Pixel>(100)};
    Camera camera;
    camera.ortho_height = 10;
    const Triangle grip{{{-4, 4, 0}, {4, 4, 0}, {-4, -4, 0}}};
    const std::vector<Triangle> geometry{grip, {{{-2, 2, 1}, {1, 2, 1}, {-2, -1, 1}}}};
    const std::vector<TriangleRange> grants{{0, 1}};
    OverlayAdmission roi, full;
    const auto check = [&](overlay_detail::PixelBox box) {
        constexpr int stride = 7;
        std::vector<std::uint8_t> alpha(stride * (box.bottom - box.top + 1), 255);
        for (auto& p : frame.pixels) p.a = 0;
        for (int y = box.top; y <= box.bottom; ++y) for (int x = box.left; x <= box.right; ++x) {
            const auto coverage = static_cast<std::uint8_t>((x % 2) ? 127 : 128);
            frame.pixels[y * frame.width + x].a = coverage;
            alpha[(y - box.top) * stride + x - box.left] = coverage;
        }
        auto mask = roi.build_alpha(frame.width, frame.height, box, alpha, stride, camera, geometry, grants);
        require(mask == full.build(frame, camera, geometry, grants), "offset/padded alpha ROI changed native grip mask");
        return mask;
    };
    const auto first = check({1,1,5,4});
    require(first[12] && !first[33] && !first[34], "ROI fixture did not exercise threshold and occlusion");
    const auto moved = check({1,5,5,8});
    require(!moved[12] && moved[52], "moved ROI did not erase old hits");
    rejects([&] { roi.build_alpha(10, 10, {1,1,5,4}, {255}, 5, camera, geometry, grants); },
            "undersized alpha ROI must reject");
}
} // namespace

int main() try {
    check_admission();
    check_ortho_crop_boundaries();
    check_retained_crop();
    check_alpha_roi();
    std::cout << "overlay alpha, depth, ties, clipping, changing topology and work limit passed\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
