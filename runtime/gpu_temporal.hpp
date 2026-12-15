// Implementation header included by gpu.cpp in its private GL namespace.
constexpr std::string_view temporal_scene_vertex = R"GLSL(
#define DOMIRO_TEMPORAL_AA
layout(location=6) in vec4 temporalPreviousClip;
uniform vec4 temporalJitter;
uniform bool temporalMoved;
out vec4 temporalOldClip;
vec4 temporal_position(vec4 clip, bool outline) {
    temporalOldClip = temporalMoved && !outline ? temporalPreviousClip : clip;
    clip.xy += temporalJitter.xy * clip.w;
    return clip;
}
)GLSL";

constexpr std::string_view temporal_scene_fragment = R"GLSL(
#define DOMIRO_TEMPORAL_AA
in vec4 temporalOldClip;
uniform vec4 temporalJitter;
layout(location=1) out vec4 temporalMotionOut;
void temporal_coverage(bool blend, float alpha) {
    if (blend) {
        if (alpha == 0.0) discard;
        temporalMotionOut = vec4(0.0, 0.0, 0.0, -1.0);
        return;
    }
    vec2 oldNdc = temporalOldClip.xy / temporalOldClip.w;
    vec2 oldPixel = (oldNdc * 0.5 + 0.5 + temporalJitter.xy * 0.5) * temporalJitter.zw;
    float oldDepth = temporalOldClip.z / temporalOldClip.w * 0.5 + 0.5;
    if (!(temporalOldClip.w > 0.0)) oldDepth = -1.0;
    temporalMotionOut = vec4(oldPixel - gl_FragCoord.xy, oldDepth, 1.0 + gl_FragCoord.z);
}
)GLSL";

constexpr std::string_view temporal_fragment = R"GLSL(#version 330 core
layout(location=0) out vec4 accumulated;
layout(location=1) out vec2 stateOut; // Signed coverage/depth and accepted history age.
uniform sampler2D currentColor, previousColor, previousState, currentMotion;
uniform sampler2DMS multisampleColor, multisampleMotion;
uniform int sampleCount, historyValid;
uniform vec4 movingRect, rejectRect;
uniform vec4 sampleJitter;
vec4 sample_color(ivec2 p) {
    if (sampleCount == 1) return texelFetch(currentColor, p, 0);
    vec4 result = vec4(0.0);
    for (int i = 0; i < sampleCount; ++i) result += texelFetch(multisampleColor, p, i);
    return result / float(sampleCount);
}
vec4 sample_motion(ivec2 p) {
    if (sampleCount == 1) return texelFetch(currentMotion, p, 0);
    vec4 front = vec4(0.0);
    for (int i = 0; i < sampleCount; ++i) {
        vec4 sampleMotion = texelFetch(multisampleMotion, p, i);
        if (sampleMotion.w < 0.0) return sampleMotion; // Any blend sample is ambiguous.
        if (sampleMotion.w > front.w) front = sampleMotion;
    }
    return front;
}
bool inside_rect(vec2 xy, vec4 rect) {
    return all(greaterThanEqual(xy, rect.xy)) && all(lessThan(xy, rect.zw));
}
void main() {
    vec2 xy = gl_FragCoord.xy;
    ivec2 p = ivec2(xy);
    vec4 current = sample_color(p);
    vec4 motion = sample_motion(p);
    accumulated = current;
    stateOut = vec2(motion.w, 1.0);
    if (historyValid == 0 || inside_rect(xy, rejectRect)) return;
    if (!inside_rect(xy, movingRect)) {
        // True jitter integration for static pixels, including thin silhouettes
        // and layered transparency with differing current sample coverage.
        float age = min(texelFetch(previousState, p, 0).y + 1.0, 8.0);
        accumulated = mix(texelFetch(previousColor, p, 0), current, 1.0 / age);
        stateOut.y = age;
        return;
    }
    // The current raster is translated by the jitter relative to the output
    // grid. Reconstruct the center for moving coverage before blending so a
    // rejected history sample does not turn jitter into visible object wobble.
    if (motion.w < 0.0 || !(dot(motion.xy, motion.xy) < 16.0 * 16.0)) return;
    ivec2 size = textureSize(previousColor, 0);
    vec2 currentAt = vec2(p) + sampleJitter.xy * sampleJitter.zw * 0.5;
    ivec2 c0 = ivec2(floor(currentAt));
    vec2 f = fract(currentAt);
    vec4 shifted = vec4(0.0);
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
        ivec2 at = clamp(c0 + ivec2(x,y), ivec2(0), size - 1);
        float weight = (x == 0 ? 1.0 - f.x : f.x) * (y == 0 ? 1.0 - f.y : f.y);
        shifted += sample_color(at) * weight;
    }
    current = accumulated = shifted;
    // Newly uncovered background and moving translucent stacks have no unique
    // correspondence. Never borrow from history there.
    if (motion.w <= 0.0 || !(motion.z >= 0.0 && motion.z <= 1.0)) return;
    vec2 location = vec2(p) + motion.xy;
    ivec2 base = ivec2(floor(location));
    vec2 frac = fract(location);
    vec4 history = vec4(0.0);
    float age = 0.0, matched = 0.0;
    vec4 emptyHistory = vec4(0.0);
    float emptyWeight = 0.0;
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
        ivec2 at = base + ivec2(x, y);
        if (any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, size))) continue;
        float weight = (x == 0 ? 1.0 - frac.x : frac.x) * (y == 0 ? 1.0 - frac.y : frac.y);
        vec2 old = texelFetch(previousState, at, 0).rg;
        if (old.x >= 1.0 && abs(old.x - 1.0 - motion.z) < 0.00015) {
            history += texelFetch(previousColor, at, 0) * weight;
            age += old.y * weight;
            matched += weight;
        } else if (old.x == 0.0) {
            emptyHistory += texelFetch(previousColor, at, 0) * weight;
            emptyWeight += weight;
        }
    }
    if (matched < 0.25) return;
    // Only an established foreground match can use empty edge taps for
    // fractional coverage. Never accept a different nonempty depth or blend.
    history = (history + emptyHistory) / (matched + emptyWeight);
    vec4 lo = current, hi = current;
    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
        vec4 neighbor = sample_color(clamp(p + ivec2(x,y), ivec2(0), size - 1));
        lo = min(lo, neighbor);
        hi = max(hi, neighbor);
    }
    age = min(age / matched + 1.0, 4.0); // More responsive than static accumulation.
    accumulated = mix(clamp(history, lo, hi), current, 1.0 / age);
    stateOut.y = age;
}
)GLSL";


struct TemporalPass : scene_effects::TemporalState {
    struct Target { GLuint fbo = 0, color = 0, state = 0; } images[2];
    int index = 0, samples;
    GLuint shader = 0, vao = 0, scene_motion = 0, motion_buffer = 0;
    std::size_t motion_capacity = 0;
    GLint history_valid, moving_rect, reject_rect, sample_jitter;

    TemporalPass(const Gl& gl, int count) : samples(count) {
        shader = program(gl, resolve_vertex, temporal_fragment);
        gl.UseProgram(shader);
        const auto locate = [&](const char* name) { return gl.GetUniformLocation(shader, name); };
        gl.Uniform1i(locate("currentColor"), 0);
        gl.Uniform1i(locate("multisampleColor"), 1);
        gl.Uniform1i(locate("previousColor"), 2);
        gl.Uniform1i(locate("previousState"), 3);
        gl.Uniform1i(locate("currentMotion"), 4);
        gl.Uniform1i(locate("multisampleMotion"), 5);
        gl.Uniform1i(locate("sampleCount"), samples);
        history_valid = locate("historyValid");
        moving_rect = locate("movingRect");
        reject_rect = locate("rejectRect");
        sample_jitter = locate("sampleJitter");
        gl.GenVertexArrays(1, &vao);
        for (auto& image : images) {
            gl.GenFramebuffers(1, &image.fbo);
            glGenTextures(1, &image.color);
            glGenTextures(1, &image.state);
        }
        glGenTextures(1, &scene_motion);
        gl.GenBuffers(1, &motion_buffer);
        check_error("could not create OpenGL temporal history objects");
    }

    void check_size(int width, int height) const {
        constexpr auto max_bytes = 384ull * 1024 * 1024;
        // RGBA32F for each scene raster sample; two RGBA16F + RG32F history pairs.
        if (static_cast<std::uint64_t>(width) * height * (16 * samples + 32) > max_bytes)
            throw std::runtime_error("OpenGL temporal history exceeds the 384 MiB attachment budget");
    }

    void resize(const Gl& gl, int width, int height, GLuint scene_fbo) {
        reset();
        constexpr GLenum rg = 0x8227, rg32f = 0x8230, rgba32f = 0x8814;
        const auto allocate = [&](GLuint texture, GLenum storage, GLenum format) {
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, storage, width, height, 0, format, GL_FLOAT, nullptr);
        };
        gl.ActiveTexture(texture0);
        constexpr GLenum outputs[]{color_attachment, color_attachment + 1};
        for (auto& image : images) {
            gl.BindFramebuffer(framebuffer, image.fbo);
            allocate(image.color, rgba16f, GL_RGBA);
            gl.FramebufferTexture2D(framebuffer, outputs[0], GL_TEXTURE_2D, image.color, 0);
            allocate(image.state, rg32f, rg);
            gl.FramebufferTexture2D(framebuffer, outputs[1], GL_TEXTURE_2D, image.state, 0);
            gl.DrawBuffers(2, outputs);
            check_error("could not allocate OpenGL temporal history");
            if (gl.CheckFramebufferStatus(framebuffer) != complete)
                throw std::runtime_error("OpenGL temporal history framebuffer is incomplete");
        }
        gl.BindFramebuffer(framebuffer, scene_fbo);
        if (samples == 1) allocate(scene_motion, rgba32f, GL_RGBA);
        else {
            glBindTexture(texture_2d_ms, scene_motion);
            gl.TexImage2DMultisample(texture_2d_ms, samples, rgba32f, width, height, GL_TRUE);
        }
        gl.FramebufferTexture2D(framebuffer, outputs[1], samples == 1 ? GL_TEXTURE_2D : texture_2d_ms, scene_motion, 0);
        gl.DrawBuffers(2, outputs);
        check_error("could not allocate OpenGL temporal geometry metadata");
        if (gl.CheckFramebufferStatus(framebuffer) != complete)
            throw std::runtime_error("OpenGL temporal scene framebuffer is incomplete");
    }


    void upload_motion(const Gl& gl, GLuint scene_vao) {
        if (!motion_stream) {
            gl.BindVertexArray(scene_vao);
            gl.DisableVertexAttribArray(6);
            return;
        }
        gl.BindVertexArray(scene_vao);
        gl.BindBuffer(array_buffer, motion_buffer);
        gl.VertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, sizeof(std::array<float, 4>), nullptr);
        gl.EnableVertexAttribArray(6);
        const auto bytes = previous_clip.size() * sizeof(scene_effects::TemporalTriangleClip);
        if (bytes > motion_capacity) {
            gl.BufferData(array_buffer, static_cast<std::ptrdiff_t>(bytes), previous_clip.data(), dynamic_draw);
            motion_capacity = bytes;
        } else gl.BufferSubData(array_buffer, 0, static_cast<std::ptrdiff_t>(bytes), previous_clip.data());
        check_error("could not upload OpenGL temporal motion vertices");
    }


    GLuint accumulate(const Gl& gl, GLuint current_color, Viewport size) {
        const auto& old = images[index];
        const auto& next = images[1 - index];
        gl.BindFramebuffer(framebuffer, next.fbo);
        glDisable(framebuffer_srgb);
        glDisable(GL_DEPTH_TEST);
        gl.UseProgram(shader);
        gl.Uniform1i(history_valid, valid);
        gl.Uniform4fv(moving_rect, 1, moving.edges.data());
        gl.Uniform4fv(reject_rect, 1, rejected.edges.data());
        gl.Uniform4fv(sample_jitter, 1, jitter(size).data());
        gl.BindVertexArray(vao);
        const auto bind = [&](int unit, GLenum target, GLuint texture) {
            gl.ActiveTexture(texture0 + unit);
            glBindTexture(target, texture);
        };
        bind(0, GL_TEXTURE_2D, samples == 1 ? current_color : 0);
        bind(1, texture_2d_ms, samples > 1 ? current_color : 0);
        bind(2, GL_TEXTURE_2D, old.color);
        bind(3, GL_TEXTURE_2D, old.state);
        bind(4, GL_TEXTURE_2D, samples == 1 ? scene_motion : 0);
        bind(5, texture_2d_ms, samples > 1 ? scene_motion : 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        check_error("OpenGL temporal accumulation failed");
        index = 1 - index;
        advance();
        return next.color;
    }
};
