// SPDX-License-Identifier: MIT
#pragma once

#include "gpu.hpp"
#include "scene_shader.hpp"
#include <algorithm>
#include <optional>

namespace domiro {

struct CanvasRect { int x, y, width, height; };
inline constexpr unsigned max_canvas_lights = 8;
inline constexpr unsigned max_canvas_contours = 8, max_canvas_edges = 64;
struct CanvasProjection {
    std::array<float,2> origin{};
    float zoom = 1;
    std::array<float,2> map(std::array<float,2> p) const {
        return {(p[0]-origin[0])*zoom,(p[1]-origin[1])*zoom};
    }
};
struct CanvasOccluder {
    std::string id;
    std::vector<std::array<float,2>> points;
    std::array<float,2> origin{};
    std::array<float,2> offset{};
    unsigned mask = 1;
    bool enabled = true, sdf = true;
};
struct CanvasContours {
    std::array<std::array<float,4>,max_canvas_edges> edges{};
    std::array<std::array<float,4>,max_canvas_contours> ranges{};
    unsigned count = 0;
};
struct CanvasLight {
    bool directional;
    unsigned blend, mask; // add, sub, mix
    std::array<float,2> location, size; // toward-source direction or viewport position; point cookie extent
    std::array<float,4> color;
    float height, energy;
    std::shared_ptr<const Frame> cookie;
    std::string id;
    std::array<float,2> offset{};
    std::array<float,4> shadow_color{};
    unsigned shadow_mask = 0;
    bool enabled = true;
};
enum class CanvasBlend { Mix, Add, Sub, Mul, Premul, Disabled };
struct CanvasProgram {
    std::vector<ShaderUniform> uniforms;
    std::shared_ptr<const ShaderBytecode> code;
    bool uses_time = false;
    bool receives_lights = false; // Legacy/unshaded shader layouts never consume light state.
    bool indexed_quad = false;
    CanvasBlend blend = CanvasBlend::Mix;
    bool reads_screen() const { return code && code->reads_screen(); }
};

// Immutable after publication. Rows are top-down, tightly packed RGBA8 in
// display-referred RGB with straight alpha. Reuse the instance while unchanged.
struct CanvasRgbaFrame {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba8;
};

// Pixels, coordinates and clipping are top-down. Vertex (0,0) is the
// untransformed quad's upper left; UV spans [0,1] independent of clipping.
// Color and base texture are straight-alpha, display-referred RGBA. A null
// texture binds a solid white texel. Transform columns: [xx,xy,yx,yy,tx,ty].
struct CanvasItemDraw {
    std::shared_ptr<const CanvasProgram> program;
    std::shared_ptr<const Frame> texture;
    ShaderValues values{};
    std::array<float, 2> size{};
    std::array<float, 6> transform{1, 0, 0, 1, 0, 0};
    std::array<float, 4> color{1, 1, 1, 1};
    std::optional<CanvasRect> clip;
    unsigned light_mask = 1;
    std::shared_ptr<const std::vector<CanvasLight>> lights;
    CanvasProjection projection;
    std::shared_ptr<const CanvasContours> contours;
    std::shared_ptr<const Frame> normal_texture, specular_texture;
    std::array<float,4> specular_shininess{1,1,1,1};
    std::shared_ptr<const CanvasRgbaFrame> frame; // Overrides the static base texture.
    std::string frame_slot; // Stable per quad; unique among dynamic items in a draw list.
};

// A camera pass replaces the view; ordinary screen-space UI is always later.
struct ViewportLayers {
    std::vector<CanvasItemDraw> post, hud;
    float time = 0;
};

struct CanvasDrawList {
    int width, height; // Extent used by SCREEN_UV and SCREEN_PIXEL_SIZE.
    CanvasRect region; // Read back only this part of the viewport.
    float time = 0;
    const std::vector<CanvasItemDraw>& items; // Borrowed for this call; back-to-front source-over order.
    const Frame* backdrop = nullptr; // Borrowed same-target primary frame.
    bool attachment_rgba = false; // Raw RGBA for Godot RD destination blend equations.
};

namespace canvas_gpu { struct Backend; }

// Returns premultiplied top-down BGRA. With a backdrop the result includes
// the primary frame, so restore straight alpha rather than compositing twice.
class CanvasItemRenderer {
public:
    explicit CanvasItemRenderer(const RenderOptions&);
    ~CanvasItemRenderer();
    CanvasItemRenderer(const CanvasItemRenderer&) = delete;
    CanvasItemRenderer& operator=(const CanvasItemRenderer&) = delete;
    Frame draw(const CanvasDrawList&);
private:
    std::unique_ptr<canvas_gpu::Backend> backend_;
};

// Composite a premultiplied canvas patch onto a straight-alpha scene or UI
// backing. Both are display-referred; no tonemapping is applied to UI pixels.
inline Pixel canvas_over(Pixel over, Pixel under) {
    if (!over.a) return under;
    if (over.a == 255) return over;
    const unsigned remainder = 255u - over.a;
    const unsigned alpha = over.a + (under.a * remainder + 127) / 255;
    const auto c = [&](unsigned s, unsigned d) {
        const unsigned v = s * 255 + (d * under.a * remainder + 127) / 255;
        return static_cast<std::uint8_t>((std::min)(255u, (v + alpha / 2) / alpha));
    };
    return {c(over.b, under.b), c(over.g, under.g), c(over.r, under.r), static_cast<std::uint8_t>(alpha)};
}

} // namespace domiro
