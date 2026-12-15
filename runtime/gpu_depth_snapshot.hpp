// SPDX-License-Identifier: MIT
// Included inside gpu.cpp's private implementation namespace. All objects
// belong to the lit render session's private context.
class GlDepthSnapshot {
    static constexpr GLenum draw_target = 0x8CA9, draw_binding = 0x8CA6;
    static constexpr GLenum active_texture = 0x84E0, texture_binding_ms = 0x9104, sampler_binding = 0x8919;
    static constexpr GLenum vao_binding = 0x85B5, program_binding = 0x8B8D;
    static constexpr GLenum unpack_buffer = 0x88EC, unpack_binding = 0x88EF;
    static constexpr GLenum r32f = 0x822E, red = 0x1903;
    // Inherit the patch scissor, already mirrored into snapshot coordinates.
    static constexpr std::array<GLenum, 9> disabled_caps{
        GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE,
        GL_DITHER, GL_COLOR_LOGIC_OP, framebuffer_srgb, multisample,
        0x8C89 /* GL_RASTERIZER_DISCARD */, 0x8037 /* GL_POLYGON_OFFSET_FILL */
    };

    static std::string fragment(int samples) {
        return "#version 330 core\n#define DOMIRO_DEPTH_SAMPLES " + std::to_string(samples) + R"GLSL(
#if DOMIRO_DEPTH_SAMPLES > 1
uniform sampler2DMS sceneDepth;
#else
uniform sampler2D sceneDepth;
#endif
uniform int targetHeight;
layout(location=0) out float rawDepth;
void main() {
    ivec2 sourcePixel = ivec2(gl_FragCoord.xy);
    sourcePixel.y = targetHeight - 1 - sourcePixel.y;
#if DOMIRO_DEPTH_SAMPLES > 1
    // Reverse Z: keep the nearest opaque hit, including partial MSAA coverage.
    rawDepth = 0.0;
    for (int i=0; i<DOMIRO_DEPTH_SAMPLES; ++i)
        rawDepth = max(rawDepth, texelFetch(sceneDepth, sourcePixel, i).r);
#else
    rawDepth = texelFetch(sceneDepth, sourcePixel, 0).r;
#endif
}
)GLSL";
    }

    const Gl& gl;
    const GLenum source_target;
    using IsEnabled = GLboolean (APIENTRY*)(GLenum, GLuint);
    using Enable = void (APIENTRY*)(GLenum, GLuint);
    using GetBoolean = void (APIENTRY*)(GLenum, GLuint, GLboolean*);
    using ColorMask = void (APIENTRY*)(GLuint, GLboolean, GLboolean, GLboolean, GLboolean);
    const IsEnabled is_enabled_i;
    const Enable enable_i;
    const GetBoolean get_boolean_i;
    const ColorMask color_mask_i;
    const GLuint shader;
    const GLint height_location;
    GLuint fbo = 0, texture = 0, vao = 0;
    int width = 0, height = 0;

    struct Restore {
        const GlDepthSnapshot& pass;
        GLint draw = 0, program = 0, vao = 0, active = 0, texture2d = 0, texture_ms = 0, sampler = 0;
        std::array<GLint, 4> viewport{};
        std::array<GLboolean, 4> color_mask{};
        std::array<GLboolean, disabled_caps.size()> enabled{};
        GLboolean blend = GL_FALSE;

        explicit Restore(const GlDepthSnapshot& owner) : pass(owner) {
            const auto& gl = pass.gl;
            glGetIntegerv(draw_binding, &draw);
            glGetIntegerv(program_binding, &program);
            glGetIntegerv(vao_binding, &vao);
            glGetIntegerv(GL_VIEWPORT, viewport.data());
            glGetIntegerv(active_texture, &active);
            gl.ActiveTexture(texture0);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture2d);
            if (pass.source_target == texture_2d_ms) glGetIntegerv(texture_binding_ms, &texture_ms);
            glGetIntegerv(sampler_binding, &sampler);
            for (std::size_t i=0; i<disabled_caps.size(); ++i) enabled[i] = glIsEnabled(disabled_caps[i]);
            blend = pass.is_enabled_i(GL_BLEND, 0);
            pass.get_boolean_i(GL_COLOR_WRITEMASK, 0, color_mask.data());
        }
        ~Restore() {
            const auto& gl = pass.gl;
            gl.BindFramebuffer(draw_target, static_cast<GLuint>(draw));
            gl.UseProgram(static_cast<GLuint>(program));
            gl.BindVertexArray(static_cast<GLuint>(vao));
            glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture2d));
            if (pass.source_target == texture_2d_ms) glBindTexture(texture_2d_ms, static_cast<GLuint>(texture_ms));
            gl.BindSampler(0, static_cast<GLuint>(sampler));
            gl.ActiveTexture(static_cast<GLenum>(active));
            pass.color_mask_i(0, color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
            if (blend) pass.enable_i(GL_BLEND, 0);
            for (std::size_t i=0; i<disabled_caps.size(); ++i) if (enabled[i]) glEnable(disabled_caps[i]);
        }
    };

    void resize(int w, int h) {
        if (has_extent(w, h)) return;
        width = height = 0;
        if (!fbo) gl.GenFramebuffers(1, &fbo);
        if (!texture) glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_to_edge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_to_edge);
        GLint unpack = 0;
        glGetIntegerv(unpack_binding, &unpack);
        if (unpack) gl.BindBuffer(unpack_buffer, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, r32f, w, h, 0, red, GL_FLOAT, nullptr);
        if (unpack) gl.BindBuffer(unpack_buffer, static_cast<GLuint>(unpack));
        gl.BindFramebuffer(draw_target, fbo);
        gl.FramebufferTexture2D(draw_target, color_attachment, GL_TEXTURE_2D, texture, 0);
        glDrawBuffer(color_attachment);
        check_error("could not allocate OpenGL R32F depth snapshot");
        if (gl.CheckFramebufferStatus(draw_target) != complete)
            throw std::runtime_error("OpenGL R32F depth snapshot framebuffer is incomplete");
        width = w;
        height = h;
    }

public:
    GlDepthSnapshot(const Gl& api, int samples)
        : gl(api), source_target(samples > 1 ? texture_2d_ms : GL_TEXTURE_2D),
          is_enabled_i(gl_proc<IsEnabled>(api.context, "glIsEnabledi")),
          enable_i(gl_proc<Enable>(api.context, "glEnablei")),
          get_boolean_i(gl_proc<GetBoolean>(api.context, "glGetBooleani_v")),
          color_mask_i(gl_proc<ColorMask>(api.context, "glColorMaski")),
          shader(program(api, resolve_vertex, fragment(samples))),
          height_location(gl.GetUniformLocation(shader, "targetHeight")) {
        gl.GenVertexArrays(1, &vao);
        check_error("could not create OpenGL depth snapshot pass");
    }
    GlDepthSnapshot(const GlDepthSnapshot&) = delete;
    GlDepthSnapshot& operator=(const GlDepthSnapshot&) = delete;

    bool has_extent(int w, int h) const noexcept { return texture && width == w && height == h; }

    // The source is the lit view's currently bound depth attachment. Sample
    // it with a different draw FBO bound (no depth/stencil texture feedback).
    GLuint capture(GLuint source_fbo, GLuint source_depth, int w, int h) {
        const Restore restore(*this);
        if (!source_fbo || source_fbo != static_cast<GLuint>(restore.draw) || source_fbo == fbo ||
            !source_depth || source_depth == texture)
            throw std::logic_error("OpenGL depth snapshot requires the current owned depth texture");
        resize(w,h);
        gl.BindFramebuffer(draw_target, fbo);
        glViewport(0, 0, w, h);
        for (std::size_t i=0; i<disabled_caps.size(); ++i) if (restore.enabled[i]) glDisable(disabled_caps[i]);
        if (restore.blend) gl.Disablei(GL_BLEND, 0);
        color_mask_i(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl.UseProgram(shader);
        gl.Uniform1i(height_location, h);
        gl.BindVertexArray(vao);
        glBindTexture(source_target, source_depth);
        gl.BindSampler(0, 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        check_error("could not copy OpenGL owned depth snapshot");
        return texture;
    }
};
