// SPDX-License-Identifier: MIT
// Included inside gpu.cpp's private implementation namespace.
class GlOpaqueSurface {
    static constexpr GLenum draw_fbo = 0x8CA9, read_fbo = 0x8CA8;
    static constexpr GLenum draw_binding = 0x8CA6, read_binding = 0x8CAA;
    static constexpr GLenum surface_attachment = color_attachment + 2;
    static constexpr GLenum texture_binding_ms = 0x9104, sampler_binding = 0x8919, active_texture = 0x84E0;
    static constexpr GLenum vao_binding = 0x85B5, program_binding = 0x8B8D;
    static constexpr GLenum unpack_buffer = 0x88EC, unpack_binding = 0x88EF;

    const Gl& gl;
    const int samples;
    const GLenum source_target;
    GLuint source = 0, snapshot = 0, output = 0, shader = 0, vao = 0;
    GLint height_location = -1;
    int width = 0, height = 0;

    void prepare(int w, int h, RenderSessionStats& stats) {
        if (has_extent(w,h)) return;
        width = height = 0;
        if (!output) gl.GenFramebuffers(1, &output);
        if (!source) glGenTextures(1, &source);
        if (!snapshot) glGenTextures(1, &snapshot);
        GLint draw = 0, tex = 0, ms = 0, unpack = 0;
        glGetIntegerv(draw_binding, &draw);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
        if (samples > 1) glGetIntegerv(texture_binding_ms, &ms);
        glGetIntegerv(unpack_binding, &unpack);
        if (unpack) gl.BindBuffer(unpack_buffer, 0);
        const auto storage = [&](GLuint texture) {
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_to_edge);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_to_edge);
            glTexImage2D(GL_TEXTURE_2D, 0, rgba16f, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
        };
        GLint actual_samples = 1;
        if (samples > 1) {
            glBindTexture(source_target, source);
            gl.TexImage2DMultisample(source_target, samples, rgba16f, w, h, GL_TRUE);
            glGetTexLevelParameteriv(source_target, 0, texture_samples, &actual_samples);
            glBindTexture(source_target, static_cast<GLuint>(ms));
        } else storage(source);
        storage(snapshot);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex));
        if (unpack) gl.BindBuffer(unpack_buffer, static_cast<GLuint>(unpack));
        gl.BindFramebuffer(draw_fbo, output);
        gl.FramebufferTexture2D(draw_fbo, color_attachment, GL_TEXTURE_2D, snapshot, 0);
        glDrawBuffer(color_attachment);
        const auto status = gl.CheckFramebufferStatus(draw_fbo);
        gl.BindFramebuffer(draw_fbo, static_cast<GLuint>(draw));
        check_error("could not allocate OpenGL opaque normal/roughness textures");
        if (actual_samples != samples || status != complete)
            throw std::runtime_error("OpenGL opaque normal/roughness framebuffer or requested sample count unsupported");
        width = w;
        height = h;
        ++stats.opaque_surface_allocations;
        stats.opaque_surface_backings = 1;
    }

    void flip(GLuint scene) const {
        GLint read = 0, buffer = 0;
        glGetIntegerv(read_binding, &read);
        gl.BindFramebuffer(read_fbo, scene);
        glGetIntegerv(GL_READ_BUFFER, &buffer);
        glReadBuffer(surface_attachment);
        gl.BindFramebuffer(draw_fbo, output);
        const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
        if (scissor) glDisable(GL_SCISSOR_TEST);
        gl.BlitFramebuffer(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        gl.BindFramebuffer(draw_fbo, scene);
        glReadBuffer(static_cast<GLenum>(buffer));
        gl.BindFramebuffer(read_fbo, static_cast<GLuint>(read));
        check_error("could not copy OpenGL opaque normal/roughness snapshot");
    }

    void resolve(GLuint scene, GLuint depth) const {
        if (!depth) throw std::logic_error("OpenGL MSAA opaque surface resolve needs owned sampleable depth");
        GLint prior_program = 0, prior_vao = 0, active = 0;
        GLint viewport[4]{};
        glGetIntegerv(program_binding, &prior_program);
        glGetIntegerv(vao_binding, &prior_vao);
        glGetIntegerv(active_texture, &active);
        glGetIntegerv(GL_VIEWPORT, viewport);
        GLint textures[2]{}, samplers[2]{};
        const GLuint inputs[]{source, depth};
        for (GLuint unit=0; unit<2; ++unit) {
            gl.ActiveTexture(texture0+unit);
            glGetIntegerv(texture_binding_ms, &textures[unit]);
            glGetIntegerv(sampler_binding, &samplers[unit]);
            glBindTexture(texture_2d_ms, inputs[unit]);
            gl.BindSampler(unit, 0);
        }
        // The lit pre-alpha pipeline is unblended and has its color writes
        // enabled. Leave its depth/stencil attachments bound only on scene.
        constexpr GLenum caps[]{GL_DEPTH_TEST, GL_CULL_FACE, GL_SCISSOR_TEST};
        GLboolean restore[3]{};
        for (unsigned i=0; i<3; ++i) if ((restore[i]=glIsEnabled(caps[i]))) glDisable(caps[i]);
        gl.BindFramebuffer(draw_fbo, output);
        glViewport(0,0,width,height);
        gl.UseProgram(shader);
        gl.Uniform1i(height_location, height);
        gl.BindVertexArray(vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gl.BindFramebuffer(draw_fbo, scene);
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
        gl.BindVertexArray(static_cast<GLuint>(prior_vao));
        gl.UseProgram(static_cast<GLuint>(prior_program));
        for (unsigned i=0; i<3; ++i) if (restore[i]) glEnable(caps[i]);
        for (GLuint unit=0; unit<2; ++unit) {
            gl.ActiveTexture(texture0+unit);
            glBindTexture(texture_2d_ms, static_cast<GLuint>(textures[unit]));
            gl.BindSampler(unit, static_cast<GLuint>(samplers[unit]));
        }
        gl.ActiveTexture(static_cast<GLenum>(active));
        check_error("could not resolve nearest OpenGL opaque normal/roughness sample");
    }

public:
    GlOpaqueSurface(const Gl& api, int count, RenderSessionStats& stats)
        : gl(api), samples(count), source_target(samples > 1 ? texture_2d_ms : GL_TEXTURE_2D) {
        if (samples == 1) return;
        shader = program(gl, resolve_vertex, "#version 330 core\n#define SAMPLES " + std::to_string(samples) + R"GLSL(
layout(location=0) out vec4 result;
uniform sampler2DMS surfaceSamples, depthSamples;
uniform int targetHeight;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    pixel.y = targetHeight - 1 - pixel.y;
    int nearest = 0;
    float best = texelFetch(depthSamples, pixel, 0).r;
    // Reverse Z; first sample wins on a tie, and untouched samples were
    // cleared to zero. Never average distinct normals or roughness values.
    for (int i=1; i<SAMPLES; ++i) {
        float d = texelFetch(depthSamples, pixel, i).r;
        if (d > best) { best = d; nearest = i; }
    }
    result = texelFetch(surfaceSamples, pixel, nearest);
}
)GLSL");
        GLint old = 0;
        glGetIntegerv(program_binding, &old);
        gl.UseProgram(shader);
        gl.Uniform1i(gl.GetUniformLocation(shader, "surfaceSamples"), 0);
        gl.Uniform1i(gl.GetUniformLocation(shader, "depthSamples"), 1);
        height_location = gl.GetUniformLocation(shader, "targetHeight");
        gl.UseProgram(static_cast<GLuint>(old));
        gl.GenVertexArrays(1, &vao);
        check_error("could not create OpenGL opaque surface resolve pass");
        ++stats.program_links;
    }

    bool has_extent(int w, int h) const noexcept { return snapshot && width==w && height==h; }

    void release(RenderSessionStats& stats) {
        if (!output) return;
        gl.DeleteFramebuffers(1, &output);
        const GLuint textures[]{source,snapshot};
        glDeleteTextures(2, textures);
        source = snapshot = output = 0;
        width = height = 0;
        stats.opaque_surface_backings = 0;
    }

    // Scoped binding of the third output during the real opaque draw only.
    class OpaqueDraw {
        GlOpaqueSurface& pass;
        GLuint scene;
        GLint write;

        void detach() {
            if (!scene) return;
            const auto& gl = pass.gl;
            gl.Uniform1i(write, 0);
            glDrawBuffer(color_attachment);
            gl.FramebufferTexture2D(draw_fbo, surface_attachment, pass.source_target, 0, 0);
            scene = 0;
        }

    public:
        OpaqueDraw(GlOpaqueSurface& owner, GLuint scene_fbo, GLint write_flag, int w, int h, RenderSessionStats& stats)
            : pass(owner), scene(scene_fbo), write(write_flag) {
            pass.prepare(w,h,stats);
            const auto& gl = pass.gl;
            GLint active = 0;
            glGetIntegerv(draw_binding, &active);
            if (!scene || scene != static_cast<GLuint>(active) || scene == pass.output || write < 0)
                throw std::logic_error("OpenGL opaque normal/roughness requires the current owned scene framebuffer");
            gl.FramebufferTexture2D(draw_fbo, surface_attachment, pass.source_target, pass.source, 0);
            constexpr GLenum buffers[]{color_attachment, GL_NONE, surface_attachment};
            gl.DrawBuffers(3, buffers);
            const GLfloat empty[4]{};
            try {
                check_error("could not attach OpenGL opaque normal/roughness texture");
                if (gl.CheckFramebufferStatus(draw_fbo) != complete)
                    throw std::runtime_error("OpenGL opaque normal/roughness scene framebuffer is incomplete");
                gl.ClearBufferfv(GL_COLOR, 2, empty);
                gl.Uniform1i(write, 1);
            } catch (...) {
                detach();
                throw;
            }
        }
        OpaqueDraw(const OpaqueDraw&) = delete;
        OpaqueDraw& operator=(const OpaqueDraw&) = delete;
        ~OpaqueDraw() { detach(); }

        GLuint capture(GLuint depth, RenderSessionStats& stats) {
            const auto source_fbo = scene;
            if (pass.samples == 1) pass.flip(source_fbo);
            detach();
            if (pass.samples > 1) pass.resolve(source_fbo,depth);
            ++stats.opaque_surface_captures;
            return pass.snapshot;
        }
    };
};
