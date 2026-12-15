// SPDX-License-Identifier: MIT
#pragma once

// Private to gpu.cpp; include after SceneDraw and the authored vertex helpers.
// All objects share the render session's current, privately owned GL context.
struct GlVertexShadowCapture {
    explicit GlVertexShadowCapture(const Gl& gl, const ShaderLibraries& libraries)
        : clear_buffer(gl_proc<ClearBuffer>(gl.context, "glClearBufferfv")),
          indexed_enabled(gl_proc<IndexedEnabled>(gl.context, "glIsEnabledi")),
          enable_indexed(gl_proc<EnableIndexed>(gl.context, "glEnablei")),
          get_indexed_boolean(gl_proc<GetIndexedBoolean>(gl.context, "glGetBooleani_v")),
          color_mask(gl_proc<ColorMask>(gl.context, "glColorMaski")),
          clamp_color(gl_proc<ClampColor>(gl.context, "glClampColor")) {
        const auto vertex = linked_vertex_libraries(libraries);
        if (vertex.empty()) throw std::logic_error("OpenGL shadow capture requires an authored vertex program");
        shader = program(gl, "#version 330 core\n" + vertex + R"GLSL(
layout(location=2) in vec2 baseUv;
layout(location=3) in vec2 bakeUv;
uniform int captureWidth, captureHeight;
flat out vec4 capturedPosition;
void main() {
    vec2 uv = baseUv, uv2 = bakeUv;
    vec4 unusedClip = vec4(0.0);
    vec3 unusedNormal = vec3(0.0), unusedView, world;
    capturedPosition = vec4(0.0);
    if (godotVertex(uv, uv2, unusedClip, unusedNormal, unusedView, world)) {
        // Distinguish invalid shader output from a missing raster fragment
        // without relying on non-finite values surviving color storage.
        capturedPosition = any(isnan(world)) || any(isinf(world))
            ? vec4(0.0, 0.0, 0.0, -1.0) : vec4(world, 1.0);
    }
    // gl_VertexID includes glDrawArrays' first vertex. Never use the authored
    // clip position for this raster; a camera-offscreen caster still matters.
    ivec2 pixel = ivec2(gl_VertexID % captureWidth, gl_VertexID / captureWidth);
    vec2 ndc = (vec2(pixel) + vec2(0.5)) * 2.0 / vec2(captureWidth, captureHeight) - 1.0;
    gl_Position = vec4(ndc, 0.0, 1.0);
    gl_PointSize = 1.0;
}
)GLSL", R"GLSL(#version 330 core
flat in vec4 capturedPosition;
layout(location=0) out vec4 positionOut;
void main() { positionOut = capturedPosition; }
)GLSL");
        camera = gl.GetUniformLocation(shader, "authoredCamera[0]");
        model = gl.GetUniformLocation(shader, "godotModel[0]");
        values = shader_value_locations(gl,shader);
        vertex_id = gl.GetUniformLocation(shader, "godotVertexId");
        shadow_pass = gl.GetUniformLocation(shader, "godotShadowPass");
        capture_width = gl.GetUniformLocation(shader, "captureWidth");
        capture_height = gl.GetUniformLocation(shader, "captureHeight");
        check_error("could not create OpenGL authored shadow capture program");
    }

    // Replay selected authored spans into their original corner indices,
    // including casters outside the render camera.
    template<class VisitSpans>
    void capture(const Gl& gl, SceneDraw& draw, const RenderScene& scene, Viewport viewport,
                 const VisitSpans& spans, bool casting, std::vector<Vec3>& output) {
        std::size_t end = 0;
        spans([&](auto first, auto count) { end = std::max(end, first + count); });
        if (!end) return;
        if (scene.triangles.size() > scene_effects::max_authored_capture_vertices / 3)
            throw std::invalid_argument("OpenGL authored vertex capture limit exceeded");
        if (output.size() != scene.triangles.size() * 3)
            throw std::logic_error("OpenGL authored vertex capture requires a full corner-indexed output");

        constexpr std::size_t max_row = 1024;
        static_assert(scene_effects::max_authored_capture_vertices <= max_row * max_row);
        const auto vertices = end * 3;
        const auto row = std::min(vertices, max_row);
        const auto rows = (vertices + row - 1) / row;
        const auto w = static_cast<int>(row), h = static_cast<int>(rows);
        if (const auto count = row * rows; count > pixel_capacity) {
            // glReadPixels overwrites every element; do not zero-fill a second copy.
            pixels.reset(new CapturedPixel[count]);
            pixel_capacity = count;
        }
        const State prior(gl, *this);
        if (w != width || h != height) {
            // Mark storage invalid until allocation and completeness checks pass.
            width = height = 0;
            setup_single_target(gl, w, h, rgba32f, target, false);
            width = w;
            height = h;
        } else gl.BindFramebuffer(framebuffer, target.framebuffer);

        glViewport(0, 0, w, h);
        for (const auto cap : disabled_caps) glDisable(cap);
        glEnable(program_point_size);
        gl.Disablei(GL_BLEND, 0);
        color_mask(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const GLfloat clear[4]{};
        clear_buffer(GL_COLOR, 0, clear);
        gl.UseProgram(shader);
        if (shadow_pass >= 0) gl.Uniform1i(shadow_pass, casting);
        set_authored_camera(gl, camera, draw.projection);
        set_authored_frame(gl,gl.GetUniformLocation(shader,"godotFrame"),viewport,scene.shader_time);
        set_authored_camera_layers(gl,gl.GetUniformLocation(shader,"godotCameraLayers"),draw.camera_layers);
        gl.Uniform1i(capture_width, w);
        gl.Uniform1i(capture_height, h);
        gl.BindVertexArray(draw.vao);
        spans([&](auto first, auto count) {
            bind_shader_model(gl, scene, draw.libraries, first, vertex_id, model, values, true);
            glDrawArrays(GL_POINTS, static_cast<GLint>(first * 3), static_cast<GLsizei>(count * 3));
        });
        check_error("OpenGL authored vertex point capture failed");

        gl.BindBuffer(pixel_pack_buffer, 0);
        for (const auto param : pack_params) glPixelStorei(param, 0);
        // Do not allow color readback to clamp negative or HDR world coordinates.
        clamp_color(clamp_read_color, GL_FALSE);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, pixels.get());
        check_error("OpenGL authored vertex position readback failed");
        spans([&](auto first, auto count) {
            for (auto i = first * 3; i < (first + count) * 3; ++i) {
                const auto& p = pixels[i];
                if (p[3] == -1.0f || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
                    throw std::invalid_argument("non-finite OpenGL authored vertex position");
                if (p[3] != 1.0f) throw std::runtime_error("missing OpenGL authored vertex position");
                output[i] = {p[0], p[1], p[2]};
            }
        });
    }

private:
    static constexpr GLenum rgba32f = 0x8814;
    static constexpr GLenum draw_framebuffer_target = 0x8CA9, read_framebuffer_target = 0x8CA8;
    static constexpr GLenum draw_framebuffer_binding = 0x8CA6, read_framebuffer_binding = 0x8CAA;
    static constexpr GLenum renderbuffer_binding = 0x8CA7, vertex_array_binding = 0x85B5, current_program = 0x8B8D;
    static constexpr GLenum pixel_pack_buffer = 0x88EB, pixel_pack_buffer_binding = 0x88ED, clamp_read_color = 0x891C;
    static constexpr GLenum program_point_size = 0x8642, rasterizer_discard = 0x8C89;
    static constexpr std::array<GLenum, 8> disabled_caps{
        GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST, GL_DITHER, GL_COLOR_LOGIC_OP,
        framebuffer_srgb, multisample, rasterizer_discard
    };
    // RGBA32F rows are multiples of 16 bytes, so GL_PACK_ALIGNMENT (1/2/4/8) is irrelevant.
    static constexpr std::array<GLenum, 4> pack_params{
        GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS, GL_PACK_SWAP_BYTES
    };
    using ClearBuffer = void (APIENTRY*)(GLenum, GLint, const GLfloat*);
    using IndexedEnabled = GLboolean (APIENTRY*)(GLenum, GLuint);
    using EnableIndexed = void (APIENTRY*)(GLenum, GLuint);
    using GetIndexedBoolean = void (APIENTRY*)(GLenum, GLuint, GLboolean*);
    using ColorMask = void (APIENTRY*)(GLuint, GLboolean, GLboolean, GLboolean, GLboolean);
    using ClampColor = void (APIENTRY*)(GLenum, GLenum);
    const ClearBuffer clear_buffer;
    const IndexedEnabled indexed_enabled;
    const EnableIndexed enable_indexed;
    const GetIndexedBoolean get_indexed_boolean;
    const ColorMask color_mask;
    const ClampColor clamp_color;
    DrawTarget target;
    GLuint shader = 0;
    GLint camera, model, vertex_id, shadow_pass, capture_width, capture_height;
    ShaderValueLocations values;
    int width = 0, height = 0;
    using CapturedPixel = std::array<GLfloat, 4>;
    static_assert(sizeof(CapturedPixel) == 4 * sizeof(GLfloat));
    std::unique_ptr<CapturedPixel[]> pixels;
    std::size_t pixel_capacity = 0;

    // The next draw or pick observes exactly the same mutable GL state even if
    // allocation, vertex validation, or a driver error aborts this pass.
    struct State {
        State(const Gl& g, const GlVertexShadowCapture& owner) : gl(g), pass(owner) {
            glGetIntegerv(draw_framebuffer_binding, &draw_target);
            glGetIntegerv(read_framebuffer_binding, &read_target);
            glGetIntegerv(renderbuffer_binding, &color_target);
            glGetIntegerv(vertex_array_binding, &vao);
            glGetIntegerv(current_program, &program_id);
            glGetIntegerv(GL_VIEWPORT, viewport.data());
            glGetIntegerv(pixel_pack_buffer_binding, &pack_buffer);
            glGetIntegerv(clamp_read_color, &read_clamp);
            for (std::size_t i = 0; i < pack_params.size(); ++i) glGetIntegerv(pack_params[i], &pack[i]);
            for (std::size_t i = 0; i < disabled_caps.size(); ++i) enabled[i] = glIsEnabled(disabled_caps[i]);
            point_size = glIsEnabled(program_point_size);
            blend = pass.indexed_enabled(GL_BLEND, 0);
            pass.get_indexed_boolean(GL_COLOR_WRITEMASK, 0, mask.data());
        }
        ~State() {
            pass.clamp_color(clamp_read_color, static_cast<GLenum>(read_clamp));
            for (std::size_t i = 0; i < pack_params.size(); ++i) glPixelStorei(pack_params[i], pack[i]);
            gl.BindBuffer(pixel_pack_buffer, static_cast<GLuint>(pack_buffer));
            pass.color_mask(0, mask[0], mask[1], mask[2], mask[3]);
            if (blend) pass.enable_indexed(GL_BLEND, 0);
            if (!point_size) glDisable(program_point_size);
            for (std::size_t i = 0; i < disabled_caps.size(); ++i) if (enabled[i]) glEnable(disabled_caps[i]);
            gl.BindFramebuffer(draw_framebuffer_target, static_cast<GLuint>(draw_target));
            gl.BindFramebuffer(read_framebuffer_target, static_cast<GLuint>(read_target));
            gl.BindRenderbuffer(renderbuffer, static_cast<GLuint>(color_target));
            gl.BindVertexArray(static_cast<GLuint>(vao));
            gl.UseProgram(static_cast<GLuint>(program_id));
            glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        }
        const Gl& gl;
        const GlVertexShadowCapture& pass;
        GLint draw_target = 0, read_target = 0, color_target = 0, vao = 0, program_id = 0;
        GLint pack_buffer = 0, read_clamp = GL_FALSE;
        std::array<GLint, 4> viewport{}, pack{};
        std::array<GLboolean, disabled_caps.size()> enabled{};
        std::array<GLboolean, 4> mask{};
        GLboolean point_size = GL_FALSE, blend = GL_FALSE;
    };
};
