// SPDX-License-Identifier: MIT
// Included inside gpu.cpp's private implementation namespace. Like the other
// render targets, these GL objects belong to the enclosing private context.
class GlScreenSnapshot {
    static constexpr GLenum read_target = 0x8CA8, draw_target = 0x8CA9;
    static constexpr GLenum read_binding = 0x8CAA, draw_binding = 0x8CA6;
    static constexpr GLenum texture_max_level = 0x813D;

    struct Target {
        GLuint fbo = 0, texture = 0;
        int width = 0, height = 0;
        bool mip_levels_enabled = false;

        void resize(const Gl& gl, int w, int h) {
            if (width == w && height == h) return;
            width = height = 0;
            if (!fbo) gl.GenFramebuffers(1, &fbo);
            if (!texture) glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_to_edge);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_to_edge);
            glTexParameteri(GL_TEXTURE_2D, texture_max_level, 0);
            mip_levels_enabled = false;
            glTexImage2D(GL_TEXTURE_2D, 0, rgba16f, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
            gl.BindFramebuffer(draw_target, fbo);
            gl.FramebufferTexture2D(draw_target, color_attachment, GL_TEXTURE_2D, texture, 0);
            glDrawBuffer(color_attachment);
            check_error("could not allocate OpenGL screen snapshot");
            if (gl.CheckFramebufferStatus(draw_target) != complete)
                throw std::runtime_error("OpenGL screen snapshot framebuffer is incomplete");
            width = w;
            height = h;
        }
    };

    struct Restore {
        const Gl& gl;
        GLint read = 0, draw = 0, texture = 0;
        GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), srgb = glIsEnabled(framebuffer_srgb);

        explicit Restore(const Gl& api) : gl(api) {
            glGetIntegerv(read_binding, &read);
            glGetIntegerv(draw_binding, &draw);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        }
        ~Restore() {
            gl.BindFramebuffer(read_target, static_cast<GLuint>(read));
            gl.BindFramebuffer(draw_target, static_cast<GLuint>(draw));
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
            if (scissor) glEnable(GL_SCISSOR_TEST);
            if (srgb) glEnable(framebuffer_srgb);
        }
    };

    const Gl& gl;
    Target image, resolve;

    void blit(GLuint source, GLuint destination, int width, int height, bool flip_y) const {
        gl.BindFramebuffer(read_target, source);
        gl.BindFramebuffer(draw_target, destination);
        gl.BlitFramebuffer(0, 0, width, height,
                           0, flip_y ? height : 0, width, flip_y ? 0 : height,
                           GL_COLOR_BUFFER_BIT, GL_NEAREST);
        check_error("could not blit OpenGL screen snapshot");
    }

public:
    explicit GlScreenSnapshot(const Gl& api) : gl(api) {}
    GlScreenSnapshot(const GlScreenSnapshot&) = delete;
    GlScreenSnapshot& operator=(const GlScreenSnapshot&) = delete;

    bool has_extent(int width, int height) const noexcept {
        return image.texture && image.width == width && image.height == height;
    }

    // Capture the owned, current draw framebuffer, whose read buffer must
    // select color attachment zero. This never touches the default framebuffer.
    // flip_y maps the top row of the frame to texture row zero for authored UV.
    GLuint capture(GLuint source, int width, int height, bool multisampled, bool flip_y, bool mipmaps) {
        const Restore restore(gl);
        if (!source || source != static_cast<GLuint>(restore.draw) || source == image.fbo || source == resolve.fbo)
            throw std::logic_error("OpenGL screen snapshot requires the current owned color framebuffer");
        if (restore.scissor) glDisable(GL_SCISSOR_TEST);
        if (restore.srgb) glDisable(framebuffer_srgb);
        image.resize(gl, width, height);
        if (multisampled && flip_y) {
            // Resolve identical rectangles first; invert only between two
            // single-sample targets so the MSAA blit has no transform.
            resolve.resize(gl, width, height);
            blit(source, resolve.fbo, width, height, false);
            source = resolve.fbo;
        }
        blit(source, image.fbo, width, height, flip_y);
        if (mipmaps || image.mip_levels_enabled) glBindTexture(GL_TEXTURE_2D, image.texture);
        if (mipmaps != image.mip_levels_enabled) {
            GLint level = 0;
            if (mipmaps)
                for (int extent = width > height ? width : height; extent > 1; extent /= 2) ++level;
            // Base-only readers cannot address retained mips from an older copy.
            glTexParameteri(GL_TEXTURE_2D, texture_max_level, level);
            check_error("could not set OpenGL screen snapshot mip range");
            image.mip_levels_enabled = mipmaps;
        }
        if (mipmaps) {
            gl.GenerateMipmap(GL_TEXTURE_2D);
            check_error("could not generate OpenGL screen snapshot mipmaps");
        }
        return image.texture;
    }
};
