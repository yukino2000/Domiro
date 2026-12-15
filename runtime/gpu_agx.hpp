// Included by gpu.cpp after its private GL helpers.
#include "gpu_agx_lut.inc"

constexpr std::string_view agx_display_function = R"GLSL(
uniform sampler3D agxLut;
vec3 applyAgx(vec3 scene) {
    vec3 wide = vec3(dot(agxMatrixR, scene), dot(agxMatrixG, scene), dot(agxMatrixB, scene));
    // Address in a log2 exposure grid; keep the scene signed up to this shaper.
    vec3 logCoord = clamp((log2(max(wide, vec3(exp2(agxMinEv)))) - agxMinEv) / agxEvSpan, 0.0, 1.0);
    int edge = textureSize(agxLut, 0).x - 1;
    vec3 p = logCoord * float(edge);
    ivec3 lo = min(ivec3(p), ivec3(edge - 1));
    vec3 f = p - vec3(lo);
    // Sort the fractional coordinates to choose the tetrahedron and its two
    // interior vertices. x is the fastest varying axis of the baked lattice.
    int a = f.x >= f.y ? (f.x >= f.z ? 0 : 2) : (f.y >= f.z ? 1 : 2);
    int c = f.x < f.y ? (f.x < f.z ? 0 : 2) : (f.y < f.z ? 1 : 2);
    if (a == c) c = 2; // All three fractions tied (then a is 0).
    int b = 3 - a - c;
    ivec3 hi = lo + ivec3(1);
    ivec3 first = lo; first[a]++;
    ivec3 second = hi; second[c]--;
    vec3 code = texelFetch(agxLut, lo, 0).rgb * (1.0 - f[a])
              + texelFetch(agxLut, first, 0).rgb * (f[a] - f[b])
              + texelFetch(agxLut, second, 0).rgb * (f[b] - f[c])
              + texelFetch(agxLut, hi, 0).rgb * f[c];
    // The table is sampled in a perceptual encoding for accuracy around black.
    // Return display-linear RGB; the sRGB framebuffer performs the only OETF.
    return pow(clamp(code, 0.0, 1.0), vec3(2.4));
}
)GLSL";

constexpr std::string_view scene_display_fragment = R"GLSL(
#ifdef MULTISAMPLE_INPUT
uniform sampler2DMS sceneColors;
uniform int sampleCount;
#else
uniform sampler2D sceneColors;
#endif
layout(location=0) out vec4 color;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
#ifdef MULTISAMPLE_INPUT
    vec4 scene = vec4(0.0);
    for (int i = 0; i < sampleCount; ++i) scene += texelFetch(sceneColors, p, i);
    scene /= float(sampleCount);
#else
    vec4 scene = texelFetch(sceneColors, p, 0);
#endif
    float alpha = floor(clamp(scene.a, 0.0, 1.0) * 255.0 + 0.5) / 255.0;
    if (alpha == 0.0) {
        color = vec4(0.0);
        return;
    }
    // Coverage and blending act in premultiplied scene-linear space. Use the
    // unquantized alpha to recover straight RGB for the nonlinear view and TGA.
    vec3 rgb = scene.rgb / scene.a;
#ifdef AGX_VIEW
    rgb = applyAgx(rgb);
#endif
    color = vec4(rgb, alpha);
}
)GLSL";

struct SceneDisplayPass {
    static constexpr GLenum texture_3d = 0x806F;
    GLuint shader = 0, vao = 0, lut = 0;
    GLenum source_target;
    DrawTarget output;

    SceneDisplayPass(const Gl& gl, int samples, bool agx)
        : source_target(samples > 1 ? texture_2d_ms : GL_TEXTURE_2D) {
        std::string fragment{"#version 330 core\n"};
        if (samples > 1) fragment += "#define MULTISAMPLE_INPUT\n";
        if (agx) {
            fragment += "#define AGX_VIEW\n";
            fragment += agx_lut_constants;
            fragment += agx_display_function;
        }
        fragment += scene_display_fragment;
        shader = program(gl, resolve_vertex, fragment);
        gl.UseProgram(shader);
        gl.Uniform1i(gl.GetUniformLocation(shader, "sceneColors"), 0);
        if (samples > 1) gl.Uniform1i(gl.GetUniformLocation(shader, "sampleCount"), samples);
        if (agx) {
            constexpr GLenum rgb10_a2 = 0x8059, uint_2_10_10_10_rev = 0x8368;
            using Image3D = void(APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei,
                                              GLint, GLenum, GLenum, const void*);
            const auto image_3d = gl_proc<Image3D>(gl.context, "glTexImage3D");
            gl.Uniform1i(gl.GetUniformLocation(shader, "agxLut"), 1);
            glGenTextures(1, &lut);
            gl.ActiveTexture(texture0 + 1);
            glBindTexture(texture_3d, lut);
            glTexParameteri(texture_3d, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(texture_3d, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            image_3d(texture_3d, 0, rgb10_a2, agx_lut_edge, agx_lut_edge, agx_lut_edge, 0,
                     GL_RGBA, uint_2_10_10_10_rev, agx_lut);
            check_error("could not upload AgX view LUT");
        }
        gl.GenVertexArrays(1, &vao);
        check_error("could not create scene display pass");
    }

    void resize(const Gl& gl, int width, int height) {
        setup_single_target(gl, width, height, srgb8_alpha8, output, false);
    }

    void resolve(const Gl& gl, GLuint source_color) const {
        gl.BindFramebuffer(framebuffer, output.framebuffer);
        glEnable(framebuffer_srgb);
        glDisable(GL_DEPTH_TEST);
        gl.UseProgram(shader);
        gl.BindVertexArray(vao);
        if (lut) {
            gl.ActiveTexture(texture0 + 1);
            glBindTexture(texture_3d, lut);
        }
        gl.ActiveTexture(texture0);
        glBindTexture(source_target, source_color);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        check_error("OpenGL scene display pass failed");
    }
};
