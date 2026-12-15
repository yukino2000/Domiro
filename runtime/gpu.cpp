#include "gpu_gl.hpp"
#include "camera.hpp"
#include "scene.hpp"
#include "scene_light_uniforms.hpp"
#include "scene_shader_geometry.hpp"
#include "scene_shader_texture.hpp"
#include "scene_stencil.hpp"
#include "scene_texture_residency.hpp"
#include "gpu_context.hpp"
#include "mask_cutout_shader.hpp"
#include "mask_pick_shader.hpp"
#include "directional_shadow_shader.hpp"
#include "scene_effects.hpp"
#include "local_shadow.hpp"
#include "toon_interior_ink.hpp"
#include "shaders/scene_surface_glsl.inc"
#include "shaders/scene_opaque_surface_glsl.inc"
#include "shaders/local_shadow_glsl.inc"
#include "canvas_item_gpu.hpp"
#include <unordered_map>

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace domiro {
namespace {
#ifndef APIENTRY
#define APIENTRY
#endif

template<class F>
F gl_proc(const GlContext& context, const char* name) {
    const auto proc = context.address(name);
    if (!proc) throw std::runtime_error(std::string("OpenGL entry point unavailable: ") + name);
    // Drivers supply function pointers for the exact signatures of these names.
    return reinterpret_cast<F>(proc);
}

struct Gl {
    const GlContext& context;
#define ENTRY(type, name, ...) type (APIENTRY* name)(__VA_ARGS__) = gl_proc<decltype(name)>(context, "gl" #name)
    ENTRY(void, GenVertexArrays, GLsizei, GLuint*);
    ENTRY(void, DeleteVertexArrays, GLsizei, const GLuint*);
    ENTRY(void, BindVertexArray, GLuint);
    ENTRY(void, GenBuffers, GLsizei, GLuint*);
    ENTRY(void, BindBuffer, GLenum, GLuint);
    ENTRY(void, BufferData, GLenum, std::ptrdiff_t, const void*, GLenum);
    ENTRY(void, BufferSubData, GLenum, std::ptrdiff_t, std::ptrdiff_t, const void*);
    ENTRY(void, EnableVertexAttribArray, GLuint);
    ENTRY(void, DisableVertexAttribArray, GLuint);
    ENTRY(void, VertexAttrib4fv, GLuint, const GLfloat*);
    ENTRY(void, VertexAttribI4uiv, GLuint, const GLuint*);
    ENTRY(void, VertexAttribIPointer, GLuint, GLint, GLenum, GLsizei, const void*);
    ENTRY(void, VertexAttribPointer, GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
    ENTRY(GLuint, CreateShader, GLenum);
    ENTRY(void, ShaderSource, GLuint, GLsizei, const char* const*, const GLint*);
    ENTRY(void, CompileShader, GLuint);
    ENTRY(void, GetShaderiv, GLuint, GLenum, GLint*);
    ENTRY(void, GetShaderInfoLog, GLuint, GLsizei, GLsizei*, char*);
    ENTRY(GLuint, CreateProgram);
    ENTRY(void, DeleteProgram, GLuint);
    ENTRY(void, AttachShader, GLuint, GLuint);
    ENTRY(void, DeleteShader, GLuint);
    ENTRY(void, LinkProgram, GLuint);
    ENTRY(void, GetProgramiv, GLuint, GLenum, GLint*);
    ENTRY(void, GetProgramInfoLog, GLuint, GLsizei, GLsizei*, char*);
    ENTRY(void, UseProgram, GLuint);
    ENTRY(void, GenFramebuffers, GLsizei, GLuint*);
    ENTRY(void, DeleteFramebuffers, GLsizei, const GLuint*);
    ENTRY(void, BindFramebuffer, GLenum, GLuint);
    ENTRY(void, BlitFramebuffer, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    ENTRY(GLenum, CheckFramebufferStatus, GLenum);
    ENTRY(void, FramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint);
    ENTRY(void, DrawBuffers, GLsizei, const GLenum*);
    ENTRY(void, Disablei, GLenum, GLuint);
    ENTRY(void, GenRenderbuffers, GLsizei, GLuint*);
    ENTRY(void, DeleteRenderbuffers, GLsizei, const GLuint*);
    ENTRY(void, BindRenderbuffer, GLenum, GLuint);
    ENTRY(void, RenderbufferStorage, GLenum, GLenum, GLsizei, GLsizei);
    ENTRY(void, RenderbufferStorageMultisample, GLenum, GLsizei, GLenum, GLsizei, GLsizei);
    ENTRY(void, GetRenderbufferParameteriv, GLenum, GLenum, GLint*);
    ENTRY(void, FramebufferRenderbuffer, GLenum, GLenum, GLenum, GLuint);
    ENTRY(void, ClearBufferuiv, GLenum, GLint, const GLuint*);
    ENTRY(void, ClearBufferfv, GLenum, GLint, const GLfloat*);
    ENTRY(void, ActiveTexture, GLenum);
    ENTRY(void, TexImage2DMultisample, GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean);
    ENTRY(void, GenerateMipmap, GLenum);
    ENTRY(void, GenSamplers, GLsizei, GLuint*);
    ENTRY(void, DeleteSamplers, GLsizei, const GLuint*);
    ENTRY(void, BindSampler, GLuint, GLuint);
    ENTRY(void, SamplerParameteri, GLuint, GLenum, GLint);
    ENTRY(GLint, GetUniformLocation, GLuint, const char*);
    ENTRY(void, Uniform1i, GLint, GLint);
    ENTRY(void, BlendFuncSeparate, GLenum, GLenum, GLenum, GLenum);
    ENTRY(void, BlendEquation, GLenum);
    ENTRY(void, Uniform4iv, GLint, GLsizei, const GLint*);
    ENTRY(void, Uniform4uiv, GLint, GLsizei, const GLuint*);
    ENTRY(void, Uniform1f, GLint, GLfloat);
    ENTRY(void, Uniform3fv, GLint, GLsizei, const GLfloat*);
    ENTRY(void, Uniform4fv, GLint, GLsizei, const GLfloat*);
    ENTRY(const GLubyte*, GetStringi, GLenum, GLuint);
#undef ENTRY
    using Uniform4dvProc = void (APIENTRY*)(GLint, GLsizei, const GLdouble*);
    Uniform4dvProc uniform4dv = reinterpret_cast<Uniform4dvProc>(context.address("glUniform4dv"));
};

// Core GL enums not exposed by the Windows SDK's OpenGL 1.1 header.
constexpr GLenum array_buffer = 0x8892;
constexpr GLenum first_vertex_convention = 0x8E4D;
constexpr GLenum vertex_stage = 0x8B31, fragment_stage = 0x8B30;
constexpr GLenum dynamic_draw = 0x88E8;
constexpr GLenum compile_status = 0x8B81, link_status = 0x8B82, log_length = 0x8B84;
constexpr GLenum framebuffer = 0x8D40, renderbuffer = 0x8D41, rgba8 = 0x8058, depth32f = 0x8CAC;
constexpr GLenum color_attachment = 0x8CE0, depth_attachment = 0x8D00, complete = 0x8CD5;
constexpr GLenum depth32f_stencil8 = 0x8CAD, depth_stencil_attachment = 0x821A;
constexpr GLenum bgra = 0x80E1;
constexpr GLenum r32ui = 0x8236, red_integer = 0x8D94;
constexpr GLenum srgb8_alpha8 = 0x8C43, framebuffer_srgb = 0x8DB9, texture0 = 0x84C0;
constexpr GLenum clamp_to_edge = 0x812F;
constexpr GLenum mirrored_repeat = 0x8370;
constexpr GLenum multisample = 0x809D, max_samples = 0x8D57, renderbuffer_samples = 0x8CAB;
constexpr GLenum texture_2d_ms = 0x9100, texture_samples = 0x9106, max_color_texture_samples = 0x910E, rgba16f = 0x881A;

bool scene_shader_fp64(const Gl& gl) {
    if (!gl.uniform4dv) return false;
    GLint major = 0;
    glGetIntegerv(0x821B /* GL_MAJOR_VERSION */, &major);
    if (major >= 4) return true;
    GLint count = 0;
    glGetIntegerv(0x821D /* GL_NUM_EXTENSIONS */, &count);
    bool fp64 = false, precise = false;
    for (GLint i = 0; i < count; ++i) {
        const std::string_view name(reinterpret_cast<const char*>(gl.GetStringi(GL_EXTENSIONS, i)));
        fp64 |= name == "GL_ARB_gpu_shader_fp64";
        precise |= name == "GL_ARB_gpu_shader5";
    }
    return fp64 && precise;
}


constexpr std::string_view default_vertex = R"GLSL(#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec4 clipPosition;
flat out vec3 faceNormal;
void main() {
    gl_Position = clipPosition;
    faceNormal = normal;
}
)GLSL";
constexpr std::string_view default_fragment = R"GLSL(#version 330 core
flat in vec3 faceNormal;
layout(location = 0) out vec4 color;
void main() {
    float light = dot(normalize(faceNormal), vec3(-0.4, 0.3, 0.8660254038));
    vec3 band = light >= 0.70 ? vec3(100, 192, 240) :
                light >= 0.35 ? vec3(63, 125, 179) : vec3(37, 70, 111);
    color = vec4(band / 255.0, 1.0);
}
)GLSL";

constexpr std::string_view resolve_vertex = R"GLSL(#version 330 core
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";
constexpr std::string_view resolve_fragment = R"GLSL(#version 330 core
uniform sampler2DMS colors;
uniform int sampleCount;
layout(location=0) out vec4 color;

vec3 linearize(vec3 srgb) {
    return mix(pow((srgb + 0.055) / 1.055, vec3(2.4)), srgb / 12.92,
               lessThanEqual(srgb, vec3(0.04045)));
}
void main() {
    vec4 sum = vec4(0);
    for (int i = 0; i < sampleCount; ++i) {
        vec4 sampleColor = texelFetch(colors, ivec2(gl_FragCoord.xy), i);
        // Geometry/custom draws historically write straight display-encoded bytes.
        sampleColor = clamp(sampleColor, 0.0, 1.0);
        sampleColor.rgb = linearize(sampleColor.rgb) * sampleColor.a;
        sum += sampleColor;
    }
    float alpha = sum.a / float(sampleCount);
    float byteAlpha = floor(alpha * 255.0 + 0.5) / 255.0;
    color = byteAlpha > 0.0 ? vec4(sum.rgb / sum.a, byteAlpha) : vec4(0);
    // FRAMEBUFFER_SRGB encodes RGB once; alpha is written unchanged.
}
)GLSL";

std::string read_shader(const std::filesystem::path& path) {
    constexpr std::streamoff limit = 64 * 1024;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("cannot open trusted GLSL source");
    const auto size = input.tellg();
    if (size <= 0 || size > limit) throw std::runtime_error("trusted GLSL source must contain 1 to 65536 bytes");
    std::string source(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(source.data(), static_cast<std::streamsize>(size)) || source.find('\0') != source.npos) {
        throw std::runtime_error("cannot read trusted GLSL text source");
    }
    return source;
}

std::string get_log(bool is_program, const Gl& gl, GLuint object) {
    GLint length = 0;
    (is_program ? gl.GetProgramiv : gl.GetShaderiv)(object, log_length, &length);
    std::string log(static_cast<std::size_t>(std::clamp(length, 1, 8192)), '\0');
    GLsizei actual = 0;
    (is_program ? gl.GetProgramInfoLog : gl.GetShaderInfoLog)(object, static_cast<GLsizei>(log.size()), &actual, log.data());
    log.resize(static_cast<std::size_t>(actual));
    return log;
}

GLuint compile(const Gl& gl, GLenum type, std::string_view source) {
    const auto shader = gl.CreateShader(type);
    if (!shader) throw std::runtime_error("OpenGL failed to allocate shader object");
    const auto* text = source.data();
    const auto length = static_cast<GLint>(source.size());
    gl.ShaderSource(shader, 1, &text, &length);
    gl.CompileShader(shader);
    GLint ok = 0;
    gl.GetShaderiv(shader, compile_status, &ok);
    if (!ok) throw std::runtime_error(std::string(type == vertex_stage ? "vertex" : "fragment") +
                                      " GLSL compilation failed: " + get_log(false, gl, shader));
    return shader;
}

GLuint program(const Gl& gl, std::string_view vertex, std::string_view fragment) {
    const auto v = compile(gl, vertex_stage, vertex);
    const auto f = compile(gl, fragment_stage, fragment);
    const auto result = gl.CreateProgram();
    if (!result) throw std::runtime_error("OpenGL failed to allocate shader program");
    gl.AttachShader(result, v);
    gl.AttachShader(result, f);
    gl.DeleteShader(v);
    gl.DeleteShader(f);
    gl.LinkProgram(result);
    GLint ok = 0;
    gl.GetProgramiv(result, link_status, &ok);
    if (!ok) throw std::runtime_error("GLSL program link failed: " + get_log(true, gl, result));
    return result;
}

std::string gl_string(GLenum key) {
    const auto* data = glGetString(key);
    if (!data) throw std::runtime_error("OpenGL device query returned no driver data");
    return reinterpret_cast<const char*>(data);
}

RenderDevice device(const GlContext& context) {
    RenderDevice info{RenderBackend::OpenGL, gl_string(GL_VENDOR), gl_string(GL_RENDERER),
                      gl_string(GL_VERSION), false, context.backend(), {}};
    std::string id = info.renderer;
    for (auto& c : id) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    for (const auto marker : {"llvmpipe", "softpipe", "swrast", "swiftshader", "software", "gdi generic",
                              "microsoft basic render driver", "lavapipe"}) {
        if (id.find(marker) != id.npos) info.known_software = true;
    }
    return info;
}

struct Vertex { Vec3 position, normal; std::array<float, 4> clip; };

std::vector<Vertex> pack(const std::vector<Triangle>& triangles, int width, int height, bool custom) {
    if (triangles.empty()) return {};
    double lx = triangles[0][0].x, ly = triangles[0][0].y, lz = triangles[0][0].z;
    double hx = lx, hy = ly, hz = lz;
    for (const auto& triangle : triangles) {
        for (const auto& v : triangle) {
            lx = std::min(lx, double(v.x)); hx = std::max(hx, double(v.x));
            ly = std::min(ly, double(v.y)); hy = std::max(hy, double(v.y));
            lz = std::min(lz, double(v.z)); hz = std::max(hz, double(v.z));
        }
    }
    const auto range = std::max((hx - lx) / width, (hy - ly) / height);
    if (range == 0 && !custom) return {};
    const double xy_scale = range != 0 ? 1.8 / range : 0;
    const double sx = xy_scale / width, sy = xy_scale / height;
    // Camera looks down -Z; the nearer positive-Z surface has greater depth.
    const double sz = hz != lz ? 1.8 / (hz - lz) : 0;
    const double cx = (lx + hx) * .5, cy = (ly + hy) * .5, cz = (lz + hz) * .5;
    std::vector<Vertex> data;
    data.reserve(triangles.size() * 3);
    for (const auto& t : triangles) {
        const auto& [a, b, c] = t;
        const double ux = double(b.x) - a.x, uy = double(b.y) - a.y, uz = double(b.z) - a.z;
        const double vx = double(c.x) - a.x, vy = double(c.y) - a.y, vz = double(c.z) - a.z;
        const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        if (!custom && nz == 0) continue;
        const double length = std::hypot(nx, ny, nz);
        if (length == 0) continue;
        const double inv = (nz < 0 ? -1.0 : 1.0) / length;
        const Vec3 normal{float(nx * inv), float(ny * inv), float(nz * inv)};
        for (const auto& v : t) {
            const Vec3 pos{float((v.x - cx) * sx), float((v.y - cy) * sy), float((v.z - cz) * sz)};
            data.push_back({pos, normal, {pos.x, pos.y, pos.z, 1}});
        }
    }
    return data;
}

std::array<float, 4> narrow_clip(ClipPoint p) {
    constexpr double limit = std::numeric_limits<float>::max();
    for (const double v : {p.x, p.y, p.z, p.w}) {
        if (!(v >= -limit && v <= limit)) throw std::invalid_argument("OpenGL clip coordinate out of float range");
    }
    return {float(p.x), float(p.y), float(p.z), float(p.w)};
}

Vec3 unit_normal(const Triangle& t, Vec3 toward, float* winding_sign = nullptr) {
    const auto& [a, b, c] = t;
    const double ux = double(b.x) - a.x, uy = double(b.y) - a.y, uz = double(b.z) - a.z;
    const double vx = double(c.x) - a.x, vy = double(c.y) - a.y, vz = double(c.z) - a.z;
    const double nx = uy*vz-uz*vy, ny = uz*vx-ux*vz, nz = ux*vy-uy*vx;
    // A cross product of finite float positions and the sum of its squared
    // components are representable in double. No scaled hypot is necessary.
    const double len = std::sqrt(nx*nx + ny*ny + nz*nz);
    if (!(len > 0)) {
        if (winding_sign) *winding_sign = 0;
        return {};
    }
    const double sign = nx*toward.x + ny*toward.y + nz*toward.z < 0 ? -1 : 1;
    if (winding_sign) *winding_sign = static_cast<float>(sign);
    return {float(nx / len * sign), float(ny / len * sign), float(nz / len * sign)};
}

std::vector<Vertex> pack(const std::vector<Triangle>& triangles, const CameraView& view) {
    std::vector<Vertex> data;
    data.reserve(triangles.size() * 3);
    for (const auto& t : triangles) {
        const auto normal = unit_normal(t, view.to_camera(t[0]));
        if (normal.x == 0 && normal.y == 0 && normal.z == 0) continue;
        for (const auto& v : t) {
            data.push_back({v, normal, narrow_clip(view.clip(v))});
        }
    }
    return data;
}

void check_error(const char* operation) {
    const auto error = glGetError();
    if (error != GL_NO_ERROR) {
        throw std::runtime_error(std::string(operation) + " (OpenGL error " + std::to_string(error) + ")");
    }
}

void check_sampling_options(const RenderOptions& options) {
    if (options.msaa_samples != 1 && options.msaa_samples != 2 &&
        options.msaa_samples != 4 && options.msaa_samples != 8) {
        throw std::invalid_argument("OpenGL MSAA requires 1 (off), 2, 4 or 8 samples");
    }
    switch (options.texture_filter) {
    case TextureFilter::Nearest:
    case TextureFilter::Linear:
    case TextureFilter::LinearMipmap: return;
    }
    throw std::invalid_argument("invalid OpenGL texture filter");
}

void check_frame_size(int width, int height, int samples) {
    const auto pixels = static_cast<std::uint64_t>(width) * height;
    if (width < 1 || height < 1 || width > max_extent || height > max_extent || pixels > max_pixels)
        throw std::runtime_error("invalid frame size");
    // Bound requested GPU storage independently of driver limits: RGBA16F and
    // DEPTH32F per sample, plus one single-sample SRGB8_ALPHA8 resolve image.
    constexpr auto max_msaa_bytes = 256ull * 1024 * 1024;
    if (samples > 1 && pixels * (12 * samples + 4) > max_msaa_bytes)
        throw std::runtime_error("OpenGL MSAA framebuffer exceeds the 256 MiB attachment budget");
}

struct DrawTarget { GLuint framebuffer = 0, attachments[2]{}; };

void setup_single_target(const Gl& gl, int width, int height, GLenum color_format, DrawTarget& target,
                         bool depth, bool stencil = false) {
    if (!target.framebuffer) {
        gl.GenFramebuffers(1, &target.framebuffer);
        gl.GenRenderbuffers(depth ? 2 : 1, target.attachments);
    }
    gl.BindFramebuffer(framebuffer, target.framebuffer);
    const auto& attachments = target.attachments;
    gl.BindRenderbuffer(renderbuffer, attachments[0]);
    gl.RenderbufferStorage(renderbuffer, color_format, width, height);
    gl.FramebufferRenderbuffer(framebuffer, color_attachment, renderbuffer, attachments[0]);
    if (depth) {
        gl.BindRenderbuffer(renderbuffer, attachments[1]);
        gl.RenderbufferStorage(renderbuffer, stencil ? depth32f_stencil8 : depth32f, width, height);
        gl.FramebufferRenderbuffer(framebuffer, stencil ? depth_stencil_attachment : depth_attachment,
                                   renderbuffer, attachments[1]);
    }
    glDrawBuffer(color_attachment);
    glReadBuffer(color_attachment);
    check_error("could not allocate OpenGL single-sample target");
    if (gl.CheckFramebufferStatus(framebuffer) != complete) throw std::runtime_error("OpenGL framebuffer is incomplete");
}

struct SceneLinearTarget {
    GLuint framebuffer = 0, color = 0, depth = 0;

    void resize(const Gl& gl, int width, int height, bool sample_depth, bool stencil = false) {
        if (!framebuffer) {
            gl.GenFramebuffers(1, &framebuffer);
            glGenTextures(1, &color);
            if (sample_depth) glGenTextures(1, &depth);
            else gl.GenRenderbuffers(1, &depth);
        }
        gl.BindFramebuffer(domiro::framebuffer, framebuffer);
        gl.ActiveTexture(texture0);
        glBindTexture(GL_TEXTURE_2D, color);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, rgba16f, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
        gl.FramebufferTexture2D(domiro::framebuffer, color_attachment, GL_TEXTURE_2D, color, 0);
        if (sample_depth) {
            glBindTexture(GL_TEXTURE_2D, depth);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, depth32f, width, height, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            check_error("could not allocate OpenGL sampleable scene depth");
            gl.FramebufferTexture2D(domiro::framebuffer, depth_attachment, GL_TEXTURE_2D, depth, 0);
        } else {
            gl.BindRenderbuffer(renderbuffer, depth);
            gl.RenderbufferStorage(renderbuffer, stencil ? depth32f_stencil8 : depth32f, width, height);
            gl.FramebufferRenderbuffer(domiro::framebuffer, stencil ? depth_stencil_attachment : depth_attachment,
                                       renderbuffer, depth);
        }
        glDrawBuffer(color_attachment);
        glReadBuffer(color_attachment);
        check_error("could not allocate OpenGL scene-linear target");
        if (gl.CheckFramebufferStatus(domiro::framebuffer) != complete)
            throw std::runtime_error("OpenGL scene-linear framebuffer is incomplete");
    }
};

#include "gpu_agx.hpp"
#include "gpu_screen_snapshot.hpp"
#include "gpu_depth_snapshot.hpp"
#include "gpu_opaque_surface.hpp"
#include "gpu_msaa_owner.hpp"

struct MsaaPass {
    int samples;
    bool sample_depth;
    GLuint shader = 0, vao = 0, framebuffer_id = 0, color = 0, depth = 0;
    DrawTarget output;

    MsaaPass(const Gl& gl, int count, bool legacy_geometry, bool read_depth = false)
        : samples(count), sample_depth(read_depth) {
        constexpr GLenum max_depth_texture_samples = 0x910F;
        GLint max_color = 0, max_depth = 0;
        glGetIntegerv(max_color_texture_samples, &max_color);
        glGetIntegerv(sample_depth ? max_depth_texture_samples : max_samples, &max_depth);
        check_error("could not query OpenGL MSAA limits");
        if (samples > std::min(max_color, max_depth))
            throw std::runtime_error("OpenGL MSAA " + std::to_string(samples) + "x is unsupported" +
                (sample_depth ? " for the sampleable scene color/depth targets" : " on this device"));
        if (legacy_geometry) {
            shader = program(gl, resolve_vertex, resolve_fragment);
            gl.UseProgram(shader);
            gl.Uniform1i(gl.GetUniformLocation(shader, "colors"), 0);
            gl.Uniform1i(gl.GetUniformLocation(shader, "sampleCount"), samples);
            gl.GenVertexArrays(1, &vao);
        }
        gl.GenFramebuffers(1, &framebuffer_id);
        glGenTextures(1, &color);
        if (sample_depth) glGenTextures(1, &depth);
        else gl.GenRenderbuffers(1, &depth);
        check_error("could not create OpenGL MSAA objects");
    }

    void allocate_depth(const Gl& gl, int width, int height, bool sampled, const std::string& request) {
        const auto attach = [&](bool texture, GLuint name) {
            if (texture) gl.FramebufferTexture2D(framebuffer, depth_attachment, texture_2d_ms, name, 0);
            else gl.FramebufferRenderbuffer(framebuffer, depth_attachment, renderbuffer, name);
        };
        const auto destroy = [&](bool texture, GLuint name) {
            if (texture) glDeleteTextures(1, &name);
            else gl.DeleteRenderbuffers(1, &name);
        };
        const bool replacing = sampled != sample_depth;
        GLuint next = depth;
        if (replacing) {
            if (sampled) {
                GLint limit = 0;
                glGetIntegerv(0x910F /* GL_MAX_DEPTH_TEXTURE_SAMPLES */, &limit);
                if (samples > limit) throw std::runtime_error(request + " exceeds sampleable depth texture limit");
                glGenTextures(1, &next);
            } else gl.GenRenderbuffers(1, &next);
        }
        try {
            GLint actual = 0;
            if (sampled) {
                glBindTexture(texture_2d_ms, next);
                gl.TexImage2DMultisample(texture_2d_ms, samples, depth32f, width, height, GL_TRUE);
                glGetTexLevelParameteriv(texture_2d_ms, 0, texture_samples, &actual);
            } else {
                gl.BindRenderbuffer(renderbuffer, next);
                gl.RenderbufferStorageMultisample(renderbuffer, samples, depth32f, width, height);
                gl.GetRenderbufferParameteriv(renderbuffer, renderbuffer_samples, &actual);
            }
            check_error((request + " depth allocation failed").c_str());
            if (actual != samples)
                throw std::runtime_error(request + " depth format unsupported (driver selected " + std::to_string(actual) + " samples)");
            attach(sampled, next);
            check_error("could not attach OpenGL MSAA scene depth target");
            if (gl.CheckFramebufferStatus(framebuffer) != complete)
                throw std::runtime_error(request + " framebuffer is incomplete");
        } catch (...) {
            if (replacing) {
                attach(sample_depth, depth);
                destroy(sampled, next);
            }
            throw;
        }
        if (replacing) {
            destroy(sample_depth, depth);
            sample_depth = sampled;
            depth = next;
        }
    }

    void set_depth_texture(const Gl& gl, int width, int height, bool sampled) {
        if (sampled == sample_depth) return;
        gl.BindFramebuffer(framebuffer, framebuffer_id);
        gl.ActiveTexture(texture0);
        allocate_depth(gl, width, height, sampled, "OpenGL MSAA " + std::to_string(samples) + "x");
    }

    void resize(const Gl& gl, int width, int height, bool sampled = false) {
        gl.BindFramebuffer(framebuffer, framebuffer_id);
        gl.ActiveTexture(texture0);
        glBindTexture(texture_2d_ms, color);
        gl.TexImage2DMultisample(texture_2d_ms, samples, rgba16f, width, height, GL_TRUE);
        const auto request = "OpenGL MSAA " + std::to_string(samples) + "x";
        check_error((request + " color allocation failed").c_str());
        GLint actual_color = 0;
        glGetTexLevelParameteriv(texture_2d_ms, 0, texture_samples, &actual_color);
        check_error("could not verify actual OpenGL MSAA color sample count");
        if (actual_color != samples)
            throw std::runtime_error(request + " color format unsupported (driver selected " + std::to_string(actual_color) + " samples)");
        gl.FramebufferTexture2D(framebuffer, color_attachment, texture_2d_ms, color, 0);
        glDrawBuffer(color_attachment);
        allocate_depth(gl, width, height, sampled, request);
        if (shader) setup_single_target(gl, width, height, srgb8_alpha8, output, false);
    }

    void begin(const Gl& gl) const {
        gl.BindFramebuffer(framebuffer, framebuffer_id);
        glEnable(multisample);
        glDisable(framebuffer_srgb);
    }

    void resolve(const Gl& gl) const {
        gl.BindFramebuffer(framebuffer, output.framebuffer);
        glEnable(framebuffer_srgb);
        glDisable(GL_DEPTH_TEST);
        gl.UseProgram(shader);
        gl.BindVertexArray(vao);
        gl.ActiveTexture(texture0);
        glBindTexture(texture_2d_ms, color);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        check_error("OpenGL MSAA resolve failed");
    }
};

#include "gpu_temporal.hpp"

int gl_bottom(int frame_height, RenderRect region) {
    return frame_height - region.y - region.height;
}

Frame read_frame(int frame_height, RenderRect region, RenderReadbackObserver observer) {
    const int width = region.width, height = region.height;
    Frame result{width, height, std::vector<Pixel>(static_cast<std::size_t>(width) * height)};
    ScopedRenderReadback readback(observer);
    glReadPixels(region.x, gl_bottom(frame_height, region), width, height, bgra, GL_UNSIGNED_BYTE, result.pixels.data());
    check_error("OpenGL BGRA readback failed");
    for (int y = 0; y < height / 2; ++y) {
        auto start = result.pixels.begin() + y * width;
        std::swap_ranges(start, start + width, result.pixels.begin() + (height - 1 - y) * width);
    }
    return result;
}

std::string scene_vertex_prefix(bool fp64) {
    GLint major = 0;
    if (fp64) glGetIntegerv(0x821B /* GL_MAJOR_VERSION */, &major);
    std::string result = major >= 4 ? "#version 400 core\n" : "#version 330 core\n";
    if (fp64) {
        if (major < 4) result += "#extension GL_ARB_gpu_shader_fp64 : require\n"
                                 "#extension GL_ARB_gpu_shader5 : require\n";
        result += "#define DOMIRO_GPU_CAMERA\n";
    }
    result += R"GLSL(
#ifdef DOMIRO_GPU_CAMERA
uniform bool cameraProjectsWorld;
uniform dvec4 cameraRows[5];
double camera_dot(dvec3 a, dvec3 b) {
    precise double value = (a.x*b.x + a.y*b.y) + a.z*b.z;
    return value;
}
#endif
vec4 scene_camera_position(vec4 position) {
#ifdef DOMIRO_GPU_CAMERA
    if (cameraProjectsWorld) {
        precise dvec3 delta = dvec3(position.xyz) - cameraRows[0].xyz;
        precise double depth = camera_dot(delta, cameraRows[3].xyz);
        precise double x = camera_dot(delta, cameraRows[1].xyz) / cameraRows[1].w;
        precise double y = camera_dot(delta, cameraRows[2].xyz) / cameraRows[2].w;
        precise double z = depth * cameraRows[4].x + cameraRows[4].y;
        return vec4(dvec4(x, y, z, cameraRows[3].w != 0.0 ? depth : 1.0));
    }
#endif
    return position;
}
)GLSL";
    return result;
}

struct CameraUniforms {
    GLint world, rows;
    CameraUniforms(const Gl& gl, GLuint shader)
        : world(gl.GetUniformLocation(shader, "cameraProjectsWorld")),
          rows(gl.GetUniformLocation(shader, "cameraRows[0]")) {}

    void set(const Gl& gl, const CameraView::ProjectionRows* projection) const {
        if (world < 0) return;
        gl.Uniform1i(world, projection != nullptr);
        if (projection) gl.uniform4dv(rows, 5, projection->data());
    }
};

constexpr std::string_view scene_vertex = R"GLSL(
layout(location=0) in vec4 p;
layout(location=1) in vec4 n; // xyz for lighting, w converts the flat fallback back to outward.
layout(location=2) in vec2 texCoord;
layout(location=3) in vec2 bakeCoord;
#ifdef DOMIRO_DIRECTIONAL_SHADOW
layout(location=5) in vec4 shadowClipPosition;
out vec3 shadowClip;
#endif
out vec3 normal;
out vec2 uv, uv2;
out vec4 vertexBaseColor;
#ifndef DOMIRO_GODOT_VERTEX
uniform vec4 authoredCamera[5];
#endif
out vec3 authoredViewPosition;
#ifdef DOMIRO_MSAA_OWNERS
flat out uint sceneOwner;
#endif
layout(location=4) in vec4 inkData;
out vec3 inkDistance;
flat out float inkEdges;
uniform vec4 outlineStyle; // Linear RGB, then thickness (0 for the base pass).
uniform vec4 outlineDelta[3]; // World axes transformed as homogeneous clip directions.
void main() {
    gl_Position = scene_camera_position(p);
    gl_PointSize = 1.0;
    normal = n.xyz; uv = texCoord; uv2 = bakeCoord;
    vertexBaseColor = godotMesh0;
    float depth = authoredCamera[3].w != 0.0 ? gl_Position.w :
        (gl_Position.z - authoredCamera[4].y) / authoredCamera[4].x;
    authoredViewPosition = vec3(gl_Position.xy * vec2(authoredCamera[1].w, authoredCamera[2].w), -depth);
#ifdef DOMIRO_GODOT_VERTEX
    vec3 changedViewPosition, changedWorldPosition;
    if (godotVertex(uv,uv2,gl_Position,normal,changedViewPosition,changedWorldPosition)) {
        authoredViewPosition = changedViewPosition;
    }
#endif
#ifdef DOMIRO_VERTEX_LIGHT_COLOR
    godotEvaluateVertexLights(authoredViewPosition,normal);
#endif
#ifdef DOMIRO_DIRECTIONAL_SHADOW
    shadowClip = shadowClipPosition.w != 0.0 ? shadowClipPosition.xyz : vec3(2.0);
#endif
    if (outlineStyle.w > 0.0) {
        vec3 grow = n.xyz * (n.w * outlineStyle.w);
        gl_Position += grow.x * outlineDelta[0] + grow.y * outlineDelta[1] + grow.z * outlineDelta[2];
    }
#ifdef DOMIRO_TEMPORAL_AA
    gl_Position = temporal_position(gl_Position, outlineStyle.w > 0.0);
#endif
    inkDistance = inkData.xyz; inkEdges = inkData.w;
    #ifdef DOMIRO_MSAA_OWNERS
    sceneOwner=uint(gl_VertexID/3)+1u;
    #endif
}
)GLSL";
constexpr std::string_view scene_fragment_header = R"GLSL(#version 330 core
)GLSL";
constexpr std::string_view streaming_glsl=R"GLSL(#extension GL_ARB_shader_image_load_store : require
layout(early_fragment_tests) in;
layout(r32ui) uniform uimageBuffer godotStreamingWords;
uniform int godotStreamingRow;
void godotSubmitStreamingLod(float lod) {
    lod=isnan(lod) ? 12.0 : clamp(lod,-32.0,32.0);
    if (godotStreamingRow>=0)
        imageAtomicMax(godotStreamingWords,godotStreamingRow,~floatBitsToUint(exp2(2.0*(lod-12.0))));
}
)GLSL";
constexpr std::string_view scene_fragment_lights = R"GLSL(
in vec3 normal, authoredViewPosition;
uniform vec4 authoredCamera[5];
uniform int lightCount;
uniform vec4 lightDirection[8], lightEnergy[8], lightPositionRange[8], lightShape[8];
mat4 godotViewMatrix() {
    vec3 r=authoredCamera[1].xyz, u=authoredCamera[2].xyz, b=-authoredCamera[3].xyz, eye=authoredCamera[0].xyz;
    return mat4(vec4(r.x,u.x,b.x,0), vec4(r.y,u.y,b.y,0), vec4(r.z,u.z,b.z,0),
                vec4(-dot(r,eye),-dot(u,eye),-dot(b,eye),1));
}

// Same Godot Mobile attenuation as scene_local_lighting.glsl.
vec4 sceneLocalLightSample(int slot, vec3 positionView) {
    vec4 positionRange = lightPositionRange[slot];
    vec3 delta = positionRange.xyz - positionView;
    float distance = length(delta);
    vec3 direction = distance > 0.0 ? delta / distance : vec3(0.0);
    if (distance >= positionRange.w) return vec4(direction, 0.0);
    float q = distance / positionRange.w;
    q *= q;
    float falloff = 1.0 - q*q;
    vec3 shape = lightShape[slot].xyz;
    float weight = falloff*falloff * pow(max(distance, 0.0001), -shape.x);
    if (lightDirection[slot].w == 2.0) {
        vec3 spotAxis = mat3(godotViewMatrix()) * lightDirection[slot].xyz;
        float scos = max(dot(-direction, spotAxis), shape.y);
        float rim = clamp((1.0 - scos) / (1.0 - shape.y), 0.0001, 1.0);
        weight *= 1.0 - pow(rim, shape.z);
    }
    return vec4(direction, weight);
}
vec4 sceneLocalLightSample(int slot) { return sceneLocalLightSample(slot,authoredViewPosition); }
float sceneShadowVisibility(int slot, vec3 positionView) {
#ifdef DOMIRO_DIRECTIONAL_SHADOW
    if (slot == directionalShadowLight) return directional_shadow_visibility();
#endif
#ifdef DOMIRO_LOCAL_SHADOWS
    return domiro_local_shadow_visibility(slot,positionView);
#else
    return 1.0;
#endif
}
float sceneShadowVisibility(int slot) { return sceneShadowVisibility(slot,authoredViewPosition); }
float sceneShadowSeparation(int slot, vec3 positionView) {
#ifdef DOMIRO_DIRECTIONAL_SHADOW
    if (slot == directionalShadowLight) return directional_shadow_depth_separation();
#endif
#ifdef DOMIRO_LOCAL_SHADOWS
    return domiro_local_shadow_depth_separation(slot,positionView);
#else
    return -1.0;
#endif
}
float sceneShadowSeparation(int slot) { return sceneShadowSeparation(slot,authoredViewPosition); }
)GLSL";
constexpr std::string_view scene_fragment = R"GLSL(
in vec2 uv, uv2;
in vec4 vertexBaseColor;
uniform bool vertexColorAsAlbedo;
layout(location=0) out vec4 color;
uniform sampler2D baseMap, bakeMap, sceneNormalMap;
uniform vec4 surfaceStyle, surfaceFlowCoat;
uniform vec4 transmissionTint, transmissionParams;
uniform bool hasBase, hasBake, blendPass;
uniform bool sceneRadiance; // AgX must receive unclipped radiance after compositing.
uniform vec4 baseFactor;
uniform float alphaCutoff;
uniform int toonCount;
uniform vec4 toonBands[8]; // (minDot, linear RGB)
uniform int fragmentCount;
uniform vec4 fragmentRows[16]; // (opcode, 3 operand indices or 3 literal channels)
uniform vec4 outlineStyle;

vec3 authoredRgb(vec3 base, vec3 direct, vec3 baked, vec3 n) {
    vec3 values[16];
    const vec3 limit = vec3(65536.0);
    for (int i = 0; i < 16; ++i) {
        if (i == fragmentCount) break;
        vec4 row = fragmentRows[i];
        ivec3 ref = ivec3(row.yzw);
        vec3 value = vec3(0.0);
        switch (int(row.x)) { // FragmentOp tags; host validates every referenced index.
        case 0: value = base; break;
        case 1: value = min(direct, limit); break;
        case 2: value = baked; break;
        case 3: value = n; break;
        case 4: value = row.yzw; break;
        case 5: value = values[ref.x] + values[ref.y]; break;
        case 6: value = values[ref.x] * values[ref.y]; break;
        case 7: value = mix(values[ref.x], values[ref.y], clamp(values[ref.z], 0.0, 1.0)); break;
        case 8: value = clamp(values[ref.x], 0.0, 1.0); break;
        }
        values[i] = clamp(value, -limit, limit);
    }
    return values[fragmentCount - 1];
}

vec3 directBand(float ndotl) {
    if (toonCount == 0) return vec3(ndotl >= 0.70 ? 1.0 : ndotl >= 0.35 ? 0.65 : 0.30);
    ndotl = clamp(ndotl, -1.0, 1.0);
    vec3 band = toonBands[0].yzw;
    for (int i = 1; i < toonCount; ++i) {
        if (ndotl < toonBands[i].x) break;
        band = toonBands[i].yzw;
    }
    return band;
}
#ifdef DOMIRO_GODOT_SHADER
vec4 godotFragment(int shaderId, vec2 baseUv, vec2 bakeUv, bool front);
uniform int godotShaderId;
uniform int godotSpatialBlend;
#ifdef DOMIRO_ALPHA_DEPTH_PREPASS
uniform bool godotAlphaDepthPrepass;
#endif
#endif
void main() {
#ifdef DOMIRO_GODOT_FRAGMENT_DEPTH
    // A static depth write in any linked arm makes depth an explicit
    // output for every surviving invocation, including built-in materials.
    gl_FragDepth = gl_FragCoord.z;
#endif
    if (outlineStyle.w > 0.0) {
        color = vec4(outlineStyle.rgb, 1.0);
#ifdef DOMIRO_TEMPORAL_AA
        temporal_coverage(false, 1.0);
#endif
        return;
    }
#ifdef DOMIRO_GODOT_SHADER
    if (godotShaderId != 0) {
        vec4 authored = godotFragment(godotShaderId, uv, uv2, gl_FrontFacing);
#ifdef DOMIRO_ALPHA_DEPTH_PREPASS
        if (godotAlphaDepthPrepass && !(authored.a >= 0.99)) discard;
#endif
        float alpha = blendPass ? clamp(authored.a, 0.0, 1.0) : 1.0;
        if (!(alpha > 0.0) && (godotSpatialBlend < 3 || godotSpatialBlend == 5)) discard;
        color = vec4(clamp(authored.rgb, vec3(sceneRadiance ? -65504.0 : 0.0),
                                        vec3(sceneRadiance ? 65504.0 : 1.0)) *
                     (godotSpatialBlend == 0 ? alpha : 1.0), alpha);
#ifdef DOMIRO_MSAA_OWNERS
        sampleOwner=uvec2(sceneOwner,floatBitsToUint(gl_FragCoord.z));
#endif
#ifdef DOMIRO_TEMPORAL_AA
        temporal_coverage(blendPass, alpha);
#endif
        return;
    }
#endif
    vec4 texel = hasBase ? texture(baseMap, uv) : vec4(1);
    if (vertexColorAsAlbedo) texel *= vertexBaseColor;
    if (mask_cutout_rejected(baseFactor.a, texel.a, alphaCutoff)) discard;
    vec4 base = baseFactor * texel;
    vec3 baked = hasBake ? texture(bakeMap, uv2).rgb : vec3(0);
    float len = length(normal);
    vec3 n = len > 0.0 ? normal / len : vec3(0);
    bool styled = len > 0.0 && (surfaceStyle.x>0.0 || surfaceStyle.y!=0.0 || surfaceStyle.w>0.0);
    mat3 viewBasis = mat3(godotViewMatrix());
    vec3 geometricNormal = viewBasis * n;
    vec3 V = vec3(0.0,0.0,1.0);
    mat3 surfaceBasis;
    if (styled) {
        V = normalize(-authoredViewPosition);
        surfaceBasis = sceneSurfaceFrame(authoredViewPosition,uv,geometricNormal);
        if (surfaceStyle.x>0.0)
            n = transpose(viewBasis)*sceneMappedNormal(surfaceBasis,texture(sceneNormalMap,uv).rg,surfaceStyle.x);
        surfaceBasis = sceneAnisotropyFrame(surfaceBasis,surfaceFlowCoat.xy,viewBasis*n);
    }
#ifdef DOMIRO_OPAQUE_SURFACE
    if (godotCaptureOpaqueSurface)
        godotOpaqueSurface = godotPackOpaqueSurface(viewBasis*n, surfaceStyle.z);
#endif
    vec3 specular = vec3(0.0);
    vec3 irradiance = fragmentCount == 0 ? baked : vec3(0.0);
    for (int i = 0; i < lightCount; ++i) {
        vec3 direction = lightDirection[i].xyz;
        float attenuation = 1.0;
        if (lightDirection[i].w != 0.0) {
            vec4 local = sceneLocalLightSample(i);
            direction = transpose(mat3(godotViewMatrix())) * local.xyz;
            attenuation = local.w;
        }
        vec3 energy = lightEnergy[i].xyz * (attenuation*sceneShadowVisibility(i));
        vec2 coat = vec2(0.0,1.0);
        if (styled && (surfaceStyle.y != 0.0 || surfaceStyle.w > 0.0)) {
            vec3 L = viewBasis*direction;
            coat = sceneCoatDirect(geometricNormal,V,L,surfaceStyle.w,surfaceFlowCoat.z);
            float substrate = surfaceStyle.y != 0.0 ?
                sceneAnisotropicHighlight(surfaceBasis,surfaceStyle.y,surfaceStyle.z,V,L) : 0.0;
            specular += energy * (substrate*coat.y + 3.14159265358979323846*coat.x);
        }
        irradiance += energy * directBand(dot(n, direction)) * coat.y;
        if (transmissionTint.a>0.0 && attenuation>0.0)
            irradiance += sceneSurfaceTransmission(transmissionTint,transmissionParams.x,transmissionParams.y,
                sceneShadowSeparation(i),attenuation,dot(n,direction),lightEnergy[i].xyz);
    }
    float alpha = blendPass ? base.a : 1.0;
    if (vertexColorAsAlbedo && !(alpha > 0.0)) discard;
    vec3 rgb = fragmentCount == 0
        ? base.rgb * min(irradiance, vec3(1.0e30))
        : authoredRgb(base.rgb, irradiance, baked, n);
    rgb += specular;
    // Bound half-float storage without clipping the AgX exposure range.
    // Standard intentionally retains the historic per-material LDR clamp.
    rgb = clamp(rgb, vec3(sceneRadiance ? -65504.0 : 0.0), vec3(sceneRadiance ? 65504.0 : 1.0));
    rgb = interiorInkRgb(rgb);
    color = vec4(rgb * alpha, alpha);
#ifdef DOMIRO_MSAA_OWNERS
    sampleOwner=uvec2(sceneOwner,floatBitsToUint(gl_FragCoord.z));
#endif
#ifdef DOMIRO_TEMPORAL_AA
    temporal_coverage(blendPass, alpha);
#endif
}
)GLSL";
static_assert(max_fragment_nodes == 16, "keep fixed shader storage in sync");

struct LitVertex { std::array<float, 4> position, normal; };
struct SceneUv { Uv base, bake; };
static_assert(sizeof(SceneUv) == 4 * sizeof(float));
static_assert(sizeof(Triangle) == 9 * sizeof(float));
struct PosedTriangle {
    Triangle positions, normals;
    std::size_t material = 0;
    bool outlined = false, needs_facing = false, safe_for_gpu = true;
    std::uint8_t point_count = 0;
};
struct MaterialRun { std::size_t material, first, count; };

struct DirtyRange {
    std::size_t begin = 0, end = 0;
    void include(std::size_t first, std::size_t count) {
        begin = end ? std::min(begin, first) : first;
        end = std::max(end, first + count);
    }
    bool any() const { return end != 0; }
};

// These deliberately broad bounds guarantee float-representable output and
// avoid denormal input on the GPU. Unusual cameras/positions use narrow_clip
// and its existing range checks on the CPU instead.
constexpr double shader_project_limit = 0x1p40;
bool shader_position_safe(Vec3 p) {
    for (const float v : {p.x, p.y, p.z}) {
        const auto a = std::abs(v);
        if (!(a <= shader_project_limit && (a == 0 || a >= std::numeric_limits<float>::min())))
            return false;
    }
    return true;
}

bool shader_camera_safe(const CameraView::ProjectionRows& rows) {
    return std::all_of(rows.begin(), rows.end(), [](double x) { return std::abs(x) <= shader_project_limit; }) &&
           rows[7] >= 1 / shader_project_limit && rows[11] >= 1 / shader_project_limit;
}
struct SortedTriangle { std::size_t index; double depth; };

bool normalized_color(float value) { return value >= 0 && value <= 1; }
Vec3 normalize_or(Vec3 v, Vec3 fallback) {
    const double n = std::sqrt(double(v.x)*v.x + double(v.y)*v.y + double(v.z)*v.z);
    if (!std::isfinite(n)) throw std::invalid_argument("non-finite normal or light direction");
    if (n == 0) return fallback;
    return {float(v.x/n), float(v.y/n), float(v.z/n)};
}

void resident_texture_parameters(TextureFilter filter, unsigned levels) {
    constexpr GLenum texture_max_level = 0x813D;
    const auto mag = filter == TextureFilter::Nearest ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_to_edge);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_to_edge);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    filter == TextureFilter::LinearMipmap ? GL_LINEAR_MIPMAP_LINEAR : mag);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
    // Absolute authored mips are exactly the complete relative chain [0, levels).
    glTexParameteri(GL_TEXTURE_2D, texture_max_level, static_cast<GLint>(levels - 1));
}

struct TextureCache {
    std::vector<GLuint> handles;
    std::bitset<max_scene_textures> mip_ready;
    const CameraTextureFrames* frames = nullptr;
    std::map<int,std::uint64_t> camera_revisions;
    const WebTextureFrames* web_frames = nullptr;
    std::map<int,std::shared_ptr<const CanvasRgbaFrame>> uploaded_web;
    struct Resident {
        GLuint texture = 0;
        unsigned first = TextureResidencyFrame::absent;
        std::uint64_t bytes = 0;
    };
    std::map<std::size_t, Resident> resident;
    GLuint resident_white = 0;

    void prepare_resident(const Gl& gl, const RenderScene& scene, const TextureResidencyFrame& plan,
                          TextureFilter filter, RenderSessionStats& stats) {
        for (std::size_t slot = 0; slot < scene.textures.size(); ++slot) {
            if (!scene.textures[slot].camera_resident) continue;
            const auto first = plan.mip(slot);
            auto old = resident.find(slot);
            if (first == TextureResidencyFrame::absent) {
                if (old == resident.end()) continue;
                glDeleteTextures(1, &old->second.texture);
                --stats.resident_texture_backings;
                stats.resident_texture_bytes -= old->second.bytes;
                ++stats.resident_texture_changes;
                resident.erase(old);
                continue;
            }
            if (old != resident.end() && old->second.first == first) continue;
            const auto count = plan.count(slot);
            if (first >= count) throw std::logic_error("invalid OpenGL resident texture mip suffix");
            if (old == resident.end()) old = resident.try_emplace(slot).first;
            auto& current = old->second;
            Resident next;
            next.first = first;
            gl.ActiveTexture(texture0);
            glGenTextures(1, &next.texture);
            glBindTexture(GL_TEXTURE_2D, next.texture);
            try {
                resident_texture_parameters(filter, count - first);
                for (auto level = first; level < count; ++level) {
                    const auto mip = plan.level(slot, level);
                    glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(level - first), srgb8_alpha8, mip.width, mip.height,
                                 0, bgra, GL_UNSIGNED_BYTE, mip.pixels);
                    next.bytes += std::uint64_t(mip.width) * mip.height * sizeof(Pixel);
                }
                check_error("could not upload OpenGL resident texture mip suffix");
            } catch (...) {
                glDeleteTextures(1, &next.texture);
                if (!current.texture) resident.erase(old);
                throw;
            }
            if (current.texture) glDeleteTextures(1, &current.texture);
            else ++stats.resident_texture_backings;
            stats.resident_texture_bytes -= current.bytes;
            stats.resident_texture_bytes += next.bytes;
            stats.resident_texture_uploaded_bytes += next.bytes;
            ++stats.resident_texture_changes;
            current = next;
        }
    }

    void bind_resident(std::size_t slot, TextureFilter filter) {
        const auto backing = resident.find(slot);
        if (backing != resident.end()) {
            glBindTexture(GL_TEXTURE_2D, backing->second.texture);
            return;
        }
        if (!resident_white) {
            const Pixel white{255,255,255,255};
            auto fresh = GLuint{};
            glGenTextures(1, &fresh);
            glBindTexture(GL_TEXTURE_2D, fresh);
            resident_texture_parameters(filter, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, srgb8_alpha8, 1, 1, 0, bgra, GL_UNSIGNED_BYTE, &white);
            try { check_error("could not upload OpenGL resident texture fallback"); }
            catch (...) { glDeleteTextures(1, &fresh); throw; }
            resident_white = fresh;
        } else glBindTexture(GL_TEXTURE_2D, resident_white);
    }

    void invalidate() {
        if (!handles.empty()) glDeleteTextures(static_cast<GLsizei>(handles.size()), handles.data());
        handles.clear();
        mip_ready.reset();
        camera_revisions.clear();
        uploaded_web.clear();
        for (const auto& [slot, backing] : resident) glDeleteTextures(1, &backing.texture);
        resident.clear();
        if (resident_white) glDeleteTextures(1, &resident_white);
        resident_white = 0;
    }
};

void bind_scene_texture(const Gl& gl, const RenderScene& scene, int index, bool srgb,
                        TextureFilter filter, bool needs_mips, TextureCache& cache, RenderSessionStats& stats) {
    if (index < 0) {
        glBindTexture(GL_TEXTURE_2D, 0);
        return;
    }
    const auto slot = static_cast<std::size_t>(index);
    const auto& src = scene.textures[slot];
    if (src.camera_resident) {
        if (!srgb) throw std::logic_error("resident texture requires an OpenGL sRGB base slot");
        cache.bind_resident(slot, filter);
        return;
    }
    auto& texture = cache.handles[slot];
    const void* pixels = src.pixels.data();
    const auto* web = src.web_id.empty() ? nullptr : &web_texture_frame(cache.web_frames,slot);
    auto* previous = web ? &cache.uploaded_web[index] : nullptr;
    const auto format = web ? GL_RGBA : bgra;
    if (web) pixels = *web ? (*web)->rgba8.data() : nullptr;
    std::uint64_t* known = nullptr, revision = 0;
    if (src.camera_capture) {
        if (!cache.frames) throw std::logic_error("camera texture sampled outside its consuming render session");
        const auto& feed = cache.frames->get(index);
        pixels = feed.frame->pixels.data();
        revision = feed.revision;
        known = &cache.camera_revisions[index];
    }
    const bool upload = texture == 0;
    const bool refresh = web ? *previous != *web : known && *known != revision;
    if (upload) glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    try {
        if (upload) {
            cache.mip_ready.reset(index);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_to_edge);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_to_edge);
            const auto mag = filter == TextureFilter::Nearest ? GL_NEAREST : GL_LINEAR;
            const auto min = filter == TextureFilter::LinearMipmap ? GL_LINEAR_MIPMAP_LINEAR : mag;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
            glTexImage2D(GL_TEXTURE_2D, 0, srgb ? srgb8_alpha8 : rgba8, src.width, src.height, 0,
                         format, GL_UNSIGNED_BYTE, pixels);
            check_error("could not upload scene texture");
        }
        if ((upload || refresh) && !pixels) {
            // GL 3.3 has no glClearTexImage. Keep the declared textureSize
            // without allocating a full-size placeholder for an absent feed.
            static constexpr std::uint8_t zeros[256*1024]{};
            const int rows = int(sizeof(zeros)) / (4*src.width);
            for (int y=0;y<src.height;y+=rows)
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, src.width, std::min(rows,src.height-y), format, GL_UNSIGNED_BYTE, zeros);
            check_error("could not clear spatial web texture");
            cache.mip_ready.reset(index);
        } else if (!upload && refresh) {
            if (web && *previous) {
                const auto r=web_damage(**previous,**web);
                if (r.width) {
                    glPixelStorei(GL_UNPACK_ROW_LENGTH,src.width);
                    glTexSubImage2D(GL_TEXTURE_2D,0,r.x,r.y,r.width,r.height,format,GL_UNSIGNED_BYTE,
                                    (*web)->rgba8.data()+4*(src.width*r.y+r.x));
                    glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
                }
            } else glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, src.width, src.height, format, GL_UNSIGNED_BYTE, pixels);
            check_error("could not refresh scene texture");
            cache.mip_ready.reset(index);
        }
        // A different sampler can require a chain even after this texture was first
        // drawn without one. For even 1xN, the extra texels are bounded by level 0.
        if (needs_mips && !cache.mip_ready[index]) {
            gl.GenerateMipmap(GL_TEXTURE_2D);
            check_error("could not generate scene texture mipmaps");
            cache.mip_ready.set(index);
            ++stats.texture_mipmap_generations;
        }
    } catch (...) {
        if (upload || (web && refresh)) {
            glDeleteTextures(1, &texture);
            texture = 0;
        }
        throw;
    }
    if (known) *known = revision;
    if (previous) *previous = *web;
    if (upload || refresh) ++stats.texture_uploads;
}

constexpr GLint sampler_wrap_modes[] = {GL_REPEAT, mirrored_repeat, clamp_to_edge};
constexpr GLint sampler_min_modes[] = {GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST,
    GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR};
constexpr GLint sampler_mag_modes[] = {GL_NEAREST, GL_LINEAR};
constexpr auto sampler_wrap_count = static_cast<std::size_t>(SamplerWrap::count);
constexpr auto sampler_min_count = static_cast<std::size_t>(SamplerMin::count);
constexpr auto sampler_mag_count = static_cast<std::size_t>(SamplerMag::count);
static_assert(std::size(sampler_wrap_modes) == sampler_wrap_count &&
              std::size(sampler_min_modes) == sampler_min_count && std::size(sampler_mag_modes) == sampler_mag_count);

struct SamplerCache {
    // Owned by the render session's GL context; one handle per distinct tuple,
    // shared across materials, textures and instance material slots.
    std::array<GLuint, sampler_wrap_count * sampler_wrap_count * sampler_min_count * sampler_mag_count> handles{};

    GLuint get(const Gl& gl, const std::optional<BaseSampler>& sampler, RenderSessionStats& stats) {
        if (!sampler) return 0;
        const auto s = static_cast<std::size_t>(sampler->wrap_s);
        const auto t = static_cast<std::size_t>(sampler->wrap_t);
        const auto min = static_cast<std::size_t>(sampler->min_filter);
        const auto mag = static_cast<std::size_t>(sampler->mag_filter);
        auto& handle = handles[((s * sampler_wrap_count + t) * sampler_min_count + min) * sampler_mag_count + mag];
        if (handle) return handle;
        GLuint name = 0;
        gl.GenSamplers(1, &name);
        gl.SamplerParameteri(name, GL_TEXTURE_WRAP_S, sampler_wrap_modes[s]);
        gl.SamplerParameteri(name, GL_TEXTURE_WRAP_T, sampler_wrap_modes[t]);
        gl.SamplerParameteri(name, GL_TEXTURE_MIN_FILTER, sampler_min_modes[min]);
        gl.SamplerParameteri(name, GL_TEXTURE_MAG_FILTER, sampler_mag_modes[mag]);
        try { check_error("could not create base texture sampler"); }
        catch (...) { gl.DeleteSamplers(1, &name); throw; }
        handle = name;
        ++stats.sampler_creations;
        return handle;
    }
};

bool uses_mipmaps(SamplerMin filter) {
    return filter != SamplerMin::nearest && filter != SamplerMin::linear;
}

// Units 0/1 are legacy base/lightmap and unit 2 is the directional shadow.
constexpr GLuint first_spatial_sampler_unit = 3;
constexpr GLuint normal_sampler_unit = first_spatial_sampler_unit + max_spatial_samplers;
std::string spatial_sampler_name(std::size_t slot) {
    return "godotSampler"+std::to_string(slot);
}

struct ViewportTextures { GLuint screen = 0, depth = 0, normal_roughness = 0; };

struct SpatialSamplerUnits {
    const Gl& gl;
    std::size_t used = 0;
    ~SpatialSamplerUnits() {
        for (std::size_t i=0;i<used;++i) gl.BindSampler(first_spatial_sampler_unit+GLuint(i),0);
    }
    void bind(const RenderScene& scene,const ShaderProgram& program,TextureFilter filter,
              TextureCache& srgb,TextureCache& data,SamplerCache& cache,RenderSessionStats& stats,
              ViewportTextures viewport = {}) {
        const auto& samplers=program.code->spatial_samplers;
        if (samplers.empty()) return;
        used=std::max(used,samplers.size());
        for (std::size_t i=0;i<samplers.size();++i) {
            const auto unit=first_spatial_sampler_unit+GLuint(i);
            const auto& policy=samplers[i];
            const auto spec=spatial_sampler_state(policy);
            gl.ActiveTexture(texture0+unit);
            if (policy.screen) {
                if (!viewport.screen) throw std::logic_error("spatial screen sampler requires a color-pass snapshot");
                glBindTexture(GL_TEXTURE_2D,viewport.screen);
            } else if (policy.depth) {
                if (!viewport.depth) throw std::logic_error("spatial depth sampler requires an opaque depth snapshot");
                glBindTexture(GL_TEXTURE_2D,viewport.depth);
            } else if (policy.normal_roughness) {
                if (!viewport.normal_roughness) throw std::logic_error("spatial normal/roughness sampler requires an opaque surface snapshot");
                glBindTexture(GL_TEXTURE_2D, viewport.normal_roughness);
            } else {
                bind_scene_texture(gl,scene,program.spatial_textures[i],policy.srgb,filter,uses_mipmaps(spec.min_filter),
                    policy.srgb?srgb:data,stats);
            }
            gl.BindSampler(unit,cache.get(gl,spec,stats));
        }
        gl.ActiveTexture(texture0);
    }
};

void set_spatial_sampler_units(const Gl& gl,GLuint shader) {
    for (std::size_t i=0;i<max_spatial_samplers;++i)
        gl.Uniform1i(gl.GetUniformLocation(shader,spatial_sampler_name(i).c_str()),GLint(first_spatial_sampler_unit+i));
}

template<class Enum>
bool valid_sampler_mode(Enum mode) {
    return static_cast<std::size_t>(mode) < static_cast<std::size_t>(Enum::count);
}

void validate_scene(const RenderScene& scene, const WebTextureFrames* frames) {
    if (scene.textures.size() > max_scene_textures || scene.materials.size() > max_scene_materials ||
        scene.triangles.size() > max_scene_triangles) throw std::invalid_argument("scene exceeds size limits");
    validate_scene_texture_data(scene,frames);
    const auto valid = [&](int index) { return index == -1 || (index >= 0 && std::size_t(index) < scene.textures.size()); };
    validate_spatial_shader_textures(scene);
    for (const auto& m : scene.materials) {
        if (!std::all_of(m.base_color.begin(), m.base_color.end(), normalized_color) ||
            !valid(m.base_texture) || !valid(m.lightmap)) throw std::invalid_argument("invalid scene material");
        if (m.base_sampler && (m.base_texture < 0 || !valid_sampler_mode(m.base_sampler->wrap_s) ||
            !valid_sampler_mode(m.base_sampler->wrap_t) || !valid_sampler_mode(m.base_sampler->min_filter) ||
            !valid_sampler_mode(m.base_sampler->mag_filter))) throw std::invalid_argument("invalid base texture sampler");
        validate_toon_ramp(m.toon_ramp);
        validate_fragment_program(m.fragment);
        validate_mask_cutout(m);
        validate_toon_outline(m);
        validate_toon_interior_ink(m);
    }
}

class ShaderFaceCull {
public:
    ~ShaderFaceCull() { reset(); }
    void material(const SceneMaterial& m) { set(m.shader ? m.shader->code->cull : ShaderCullMode::Disabled, bool(m.shader)); }
    void reset() { set(ShaderCullMode::Disabled,false); }

private:
    ShaderCullMode active_ = ShaderCullMode::Disabled;
    bool authored_ = false;
    void set(ShaderCullMode mode,bool authored) {
        if (mode == active_ && authored==authored_) return;
        active_ = mode;
        authored_ = authored;
        glFrontFace(authored?GL_CW:GL_CCW);
        if (mode == ShaderCullMode::Disabled) glDisable(GL_CULL_FACE);
        else {
            glCullFace(mode == ShaderCullMode::Front ? GL_FRONT : GL_BACK);
            glEnable(GL_CULL_FACE);
        }
    }
};

using ShaderLibraries = std::vector<std::shared_ptr<const ShaderBytecode>>;

bool has_spatial_varyings(const ShaderLibraries& libraries) {
    return std::any_of(libraries.begin(), libraries.end(), [](const auto& code) { return code->spatial_varyings; });
}

std::string spatial_varying_interface(const ShaderLibraries& libraries, std::string_view direction) {
    if (!has_spatial_varyings(libraries)) return {};
    // Generated libraries transfer their private m_ values through these
    // shared stage interfaces. Keep the bank names outside library namespacing.
    std::string source;
    for (char bank = '0'; bank <= '3'; ++bank) {
        source += "smooth ";
        source += direction;
        source += " vec4 godotSmooth";
        source += bank;
        source += ";\nflat ";
        source += direction;
        source += " uvec4 godotFlat";
        source += bank;
        source += ";\n";
    }
    return source;
}

ShaderLibraries scene_shader_libraries(const RenderScene& scene) {
    ShaderLibraries libraries;
    for (const auto& m : scene.materials) if (m.shader) {
        const auto& code = m.shader->code;
        const auto* fragment=code && code->mode==ShaderMode::Spatial?code->find_stage(ShaderBackend::Gl,"fragment"):nullptr;
        if (!fragment || fragment->glsl.empty()) throw std::invalid_argument("missing OpenGL Godot spatial stage");
        if (std::find(libraries.begin(),libraries.end(),code) == libraries.end()) {
            if (libraries.size() == max_scene_shaders) throw std::invalid_argument("too many scene shader programs");
            libraries.push_back(code);
        }
    }
    return libraries;
}
constexpr const char* godot_gl_uniforms=R"GLSL(
uniform vec4 godotValues[16];
uniform vec4 godotFrame;
uniform uvec4 godotCameraLayers;
uniform bool godotShadowPass;
uniform ivec4 domiroUniformInts[16];
uniform uvec4 domiroUniformUInts[16];
vec4 domiro_float_uniform(int slot) { return godotValues[slot]; }
int domiro_int_uniform(int slot) { return domiroUniformInts[slot].x; }
bool domiro_bool_uniform(int slot) { return domiroUniformInts[slot].x != 0; }
ivec4 domiro_ivec_uniform(int slot) { return domiroUniformInts[slot]; }
bvec4 domiro_bvec_uniform(int slot) { return notEqual(domiroUniformInts[slot],ivec4(0)); }
uvec4 domiro_uvec_uniform(int slot) { return domiroUniformUInts[slot]; }
)GLSL";

std::string prefixed_shader_library(std::string_view text,std::string_view prefix) {
    std::string out;
    const auto id_char=[](char c) {
        return (c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') || c=='_';
    };
    for (std::size_t at=0;at<text.size();) {
        if (!id_char(text[at])) { out+=text[at++]; continue; }
        auto finish=at+1;
        while (finish<text.size() && id_char(text[finish])) ++finish;
        const auto name=text.substr(at,finish-at);
        const bool shared_value=name=="domiro_float_uniform" || name=="domiro_int_uniform" || name=="domiro_bool_uniform" ||
                                name=="domiro_ivec_uniform" || name=="domiro_bvec_uniform" || name=="domiro_uvec_uniform";
        if (!shared_value && (name.substr(0,2)=="m_" || name.substr(0,7)=="domiro_" || name=="DomiroGodotSurface")) out+=prefix;
        out+=name;
        at=finish;
    }
    return out+'\n';
}

constexpr std::string_view mesh_color_input = "layout(location=9) in vec4 godotMesh0;\n";
std::string linked_vertex_libraries(const ShaderLibraries& libraries,bool color=false) {
    std::string source = spatial_varying_interface(libraries, "out"), cases;
    source += mesh_color_input;
    if (std::any_of(libraries.begin(),libraries.end(),[](const auto& code) {
        return code->spatial_color.flags & SpatialColorPolicy::Hash;
    })) source+="#define DOMIRO_ALPHA_HASH\nout vec3 godotAlphaHashPosition;\n";
    std::string light_cases;
    if (color && std::any_of(libraries.begin(),libraries.end(),[](const auto& code){return code->spatial_vertex_lighting;}))
        source+=R"GLSL(
#define DOMIRO_VERTEX_LIGHT_COLOR
uniform int lightCount;
uniform vec4 lightDirection[8], lightEnergy[8], lightPositionRange[8], lightShape[8];
out vec4 godotVertexDiffuse, godotVertexSpecular;
)GLSL";
    unsigned channels=0;
    for (const auto& code:libraries) channels |= code->vertex_channels;
    if (channels&1) source+="out vec4 godotColor;\n";
    for (unsigned lane=1;lane<mesh_channel_count;++lane) if (channels&(1u<<lane))
        source+="layout(location="+std::to_string(9+lane)+") in "+
            (lane==bone_indices_lane?"uvec4":"vec4")+" godotMesh"+std::to_string(lane)+";\n";
    if (std::any_of(libraries.begin(),libraries.end(),[](const auto& code){return code->spatial_instance_custom;}))
        source+="uniform vec4 godotInstanceCustom;\n";
    for (std::size_t i=0;i<libraries.size();++i) if (libraries[i]->uses_vertex) {
        const auto* vertex=libraries[i]->find_stage(ShaderBackend::Gl,"vertex");
        if (!vertex) throw std::invalid_argument("missing OpenGL Godot vertex stage");
        const auto prefix="dv"+std::to_string(i)+"_";
        source+=prefixed_shader_library(vertex->glsl,prefix);
        if (color && libraries[i]->spatial_vertex_lighting)
            light_cases+="case "+std::to_string(i+1)+": "+prefix+
                "domiro_godot_vertex_light(p,n,godotVertexDiffuse,godotVertexSpecular); break;\n";
        cases+="case "+std::to_string(i+1)+": { "+prefix+"domiro_godot_vertex(p,n,uv,uv2,model,view,projection,position,writesPosition);";
        if (libraries[i]->spatial_point_size) {
            const auto size=prefix+"domiro_point_size";
            cases+=" gl_PointSize=isnan("+size+")?1.0:clamp("+size+",1.0,64.0);";
        }
        if (libraries[i]->spatial_writes_matrices) {
            cases+="\n    viewPosition=("+prefix+"domiro_modelview_matrix*vec4(p,1)).xyz;"
                " worldPosition=(inverse(view)*vec4(viewPosition,1)).xyz;"
                " worldNormal=transpose(mat3(view))*("+prefix+"domiro_modelview_normal_matrix*n);"
                " vec4 rdClip=writesPosition?position:"+prefix+"domiro_projection_matrix*vec4(viewPosition,1);"
                " clip=vec4(rdClip.xy,2.0*rdClip.z-rdClip.w,rdClip.w); return true; }\n";
        } else cases+=" break; }\n";
    }
    if (cases.empty()) return source;
    if (!light_cases.empty()) source+=R"GLSL(
void godotEvaluateVertexLights(vec3 p,vec3 n) {
    godotVertexDiffuse=godotVertexSpecular=vec4(0.0);
    switch (godotVertexId) {
)GLSL"+light_cases+R"GLSL(
    }
}
)GLSL";
    return std::string(godot_gl_uniforms)+R"GLSL(
#define DOMIRO_GODOT_VERTEX
layout(location=7) in vec3 godotLocalPosition;
layout(location=8) in vec3 godotLocalNormal;
uniform vec4 godotModel[4];
uniform vec4 authoredCamera[5];
uniform int godotVertexId;
)GLSL"+source+R"GLSL(
bool godotVertex(inout vec2 uv,inout vec2 uv2,inout vec4 clip,inout vec3 worldNormal,
                 out vec3 viewPosition,out vec3 worldPosition) {
    if (godotVertexId==0) return false;
    vec3 r=authoredCamera[1].xyz, u=authoredCamera[2].xyz, b=-authoredCamera[3].xyz, eye=authoredCamera[0].xyz;
    mat4 view=mat4(vec4(r.x,u.x,b.x,0),vec4(r.y,u.y,b.y,0),vec4(r.z,u.z,b.z,0),
                   vec4(-dot(r,eye),-dot(u,eye),-dot(b,eye),1));
    float perspective=authoredCamera[3].w;
    mat4 projection=mat4(vec4(1.0/authoredCamera[1].w,0,0,0),vec4(0,1.0/authoredCamera[2].w,0,0),
        vec4(0,0,-(authoredCamera[4].x+perspective)*0.5,-perspective),
        vec4(0,0,(authoredCamera[4].y+1.0-perspective)*0.5,1.0-perspective));
    mat4 model=mat4(godotModel[0],godotModel[1],godotModel[2],godotModel[3]);
    vec3 p=godotLocalPosition, n=godotLocalNormal;
    vec4 position; bool writesPosition;
    switch (godotVertexId) {
)GLSL"+cases+R"GLSL(
    default: return false;
    }
#ifdef DOMIRO_ALPHA_HASH
    godotAlphaHashPosition=p;
#endif
    worldPosition=(model*vec4(p,1)).xyz;
    viewPosition=(view*vec4(worldPosition,1)).xyz;
    worldNormal=transpose(inverse(mat3(model)))*n;
    vec4 rdClip=writesPosition?position:projection*vec4(viewPosition,1);
    clip=vec4(rdClip.xy,2.0*rdClip.z-rdClip.w,rdClip.w);
    return true;
}
)GLSL";
}

enum class ShaderFragmentPass { color, pick, shadow, local_shadow };

bool links_shader_fragment(const ShaderBytecode& code, ShaderFragmentPass pass) {
    switch (pass) {
    case ShaderFragmentPass::color: return true;
    case ShaderFragmentPass::pick: return code.needs_coverage_fragment();
    case ShaderFragmentPass::shadow: return code.uses_discard;
    case ShaderFragmentPass::local_shadow:
        return code.uses_discard && !code.spatial_shadow_incompatible && !code.metadata.count("writes_position");
    }
    return false;
}

std::string linked_shader_libraries(const ShaderLibraries& libraries, ShaderFragmentPass pass = ShaderFragmentPass::color) {
    if (std::none_of(libraries.begin(), libraries.end(),
            [pass](const auto& code) { return links_shader_fragment(*code, pass); })) return {};
    std::string source = "#define DOMIRO_GODOT_SHADER\n";
    if ((pass == ShaderFragmentPass::color || pass == ShaderFragmentPass::pick) &&
        std::any_of(libraries.begin(), libraries.end(), [pass](const auto& code) {
            return code->spatial_fragment_depth && links_shader_fragment(*code, pass);
        }))
        source += "#define DOMIRO_GODOT_FRAGMENT_DEPTH\n";
    source += godot_gl_uniforms;
    source+="uniform vec4 godotModel[4];\n";
    if (pass!=ShaderFragmentPass::color) source+="uniform vec4 authoredCamera[5];\n";
    source += spatial_varying_interface(libraries, "in");
    if (std::any_of(libraries.begin(),libraries.end(),[pass](const auto& code) {
        return (code->spatial_color.flags & SpatialColorPolicy::Hash) && links_shader_fragment(*code,pass);
    })) source+="in vec3 godotAlphaHashPosition;\n";
    if (pass==ShaderFragmentPass::color && std::any_of(libraries.begin(),libraries.end(),
        [](const auto& code){return code->spatial_vertex_lighting;}))
        source+="in vec4 godotVertexDiffuse, godotVertexSpecular;\n";
    if (std::any_of(libraries.begin(),libraries.end(),[pass](const auto& code) {
        return (code->vertex_channels&1) && links_shader_fragment(*code,pass);
    })) source+="in vec4 godotColor;\n";
    std::size_t sampler_count=0;
    for (const auto& code : libraries) if (links_shader_fragment(*code, pass))
        sampler_count=std::max(sampler_count,code->spatial_samplers.size());
    for (std::size_t i=0;i<sampler_count;++i)
        source+="uniform sampler2D "+spatial_sampler_name(i)+";\n";
    const bool view = pass == ShaderFragmentPass::color &&
        std::any_of(libraries.begin(), libraries.end(), [](const auto& code) { return code->spatial_view; });
    if (view || std::any_of(libraries.begin(), libraries.end(), [pass](const auto& code) {
            return code->reads_depth() && links_shader_fragment(*code,pass);
        })) {
        source += R"GLSL(
mat4 godotProjectionMatrix() {
    float p = authoredCamera[3].w;
    return mat4(vec4(1.0/authoredCamera[1].w,0,0,0), vec4(0,1.0/authoredCamera[2].w,0,0),
                vec4(0,0,-(authoredCamera[4].x+p)*0.5,-p),
                vec4(0,0,(authoredCamera[4].y+1.0-p)*0.5,1.0-p));
}
)GLSL";
    }
    if (view) {
        source += R"GLSL(
#define DOMIRO_GODOT_SPATIAL_VIEW1
int godotLightSlot(int i) {
    for (int slot=0;slot<lightCount;++slot) if (lightEnergy[slot].w>0.0 && i--==0) return slot;
    return 0;
}
int domiroSceneLightCount() {
    int count=0;
    for (int i=0;i<lightCount;++i) if (lightEnergy[i].w>0.0) ++count;
    return count;
}
bool domiroSceneLightIsDirectional(int i) { return lightDirection[godotLightSlot(i)].w == 0.0; }
vec4 domiroSceneLightSample(int i,vec3 positionView) {
    int slot=godotLightSlot(i);
    return lightDirection[slot].w == 0.0 ? vec4(mat3(godotViewMatrix()) * lightDirection[slot].xyz, 1.0)
        : sceneLocalLightSample(slot,positionView);
}
vec4 domiroSceneLightSample(int i) { return domiroSceneLightSample(i,authoredViewPosition); }
vec3 domiroSceneLightEnergy(int i) { return lightEnergy[godotLightSlot(i)].xyz; }
float domiroSceneShadow(int i) { return sceneShadowVisibility(godotLightSlot(i)); }
float domiroSceneShadowSeparation(int i) { return sceneShadowSeparation(godotLightSlot(i)); }
float domiroSceneShadow(int i,vec3 positionView) { return sceneShadowVisibility(godotLightSlot(i),positionView); }
float domiroSceneShadowSeparation(int i,vec3 positionView) { return sceneShadowSeparation(godotLightSlot(i),positionView); }
)GLSL";
    }
    std::string dispatch = "vec4 godotFragment(int id, vec2 baseUv, vec2 bakeUv, bool front) {\nswitch (id) {\n";
    for (std::size_t i=0;i<libraries.size();++i) {
        const auto& code=libraries[i];
        if (!links_shader_fragment(*code, pass)) continue;
        const auto prefix="ds"+std::to_string(i)+"_";
        source+=prefixed_shader_library(code->find_stage(ShaderBackend::Gl,"fragment")->glsl,prefix);
        dispatch+="case "+std::to_string(i+1)+": ";
        if (code->spatial_view) {
            dispatch+="{ mat4 v=godotViewMatrix(); return "+prefix+
                "domiro_godot_view_fragment(baseUv,bakeUv,front,authoredViewPosition,mat3(v)*normal,v,godotProjectionMatrix()); }\n";
        } else dispatch+="return "+prefix+"domiro_godot_fragment(baseUv,bakeUv,front);\n";
    }
    return source+dispatch+"default: return vec4(0.0);\n}\n}\n";
}

struct ShaderValueLocations { GLint continuous=-1,discrete=-1,unsigned_values=-1,instance_custom=-1; };
ShaderValueLocations shader_value_locations(const Gl& gl,GLuint program) {
    return {gl.GetUniformLocation(program,"godotValues[0]"),
            gl.GetUniformLocation(program,"domiroUniformInts[0]"),
            gl.GetUniformLocation(program,"domiroUniformUInts[0]"),
            gl.GetUniformLocation(program,"godotInstanceCustom")};
}

void bind_shader_values(const Gl& gl,const ShaderLibraries& libraries,const ShaderProgram* shader,
                        const std::vector<ShaderUniform>& globals,GLint id,ShaderValueLocations uniform) {
    if (!shader) {
        if (id>=0) gl.Uniform1i(id,0);
        return;
    }
    const auto found=std::find(libraries.begin(),libraries.end(),shader->code);
    if (found==libraries.end()) throw std::invalid_argument("authored shader program changed during OpenGL session");
    const auto values=pack_shader_values(*shader,&globals);
    gl.Uniform1i(id,static_cast<GLint>(found-libraries.begin()+1));
    const auto count=static_cast<GLsizei>(shader_slot_offset(shader->uniforms,shader->uniforms.size()));
    std::array<GLfloat,max_shader_uniforms*4> continuous{};
    std::array<GLint,max_shader_uniforms*4> discrete{};
    std::array<GLuint,max_shader_uniforms*4> unsigned_lanes{};
    std::size_t slot=0;
    for(const auto& u:shader->uniforms){
        for(unsigned col=0;col<u.columns;++col,++slot)for(unsigned row=0;row<u.components;++row){
            const auto index=4*slot+row;
            switch(u.scalar){
            case ShaderScalar::Float:
                if(uniform.continuous>=0)continuous[index]=values[slot].real(row);
                break;
            case ShaderScalar::Bool:
            case ShaderScalar::Int:
                if(uniform.discrete>=0)discrete[index]=values[slot].integer(row);
                break;
            case ShaderScalar::UInt:
                if(uniform.unsigned_values>=0)unsigned_lanes[index]=values[slot].unsigned_integer(row);
                break;
            }
        }
    }
    if(uniform.continuous>=0)gl.Uniform4fv(uniform.continuous,count,continuous.data());
    if(uniform.discrete>=0)gl.Uniform4iv(uniform.discrete,count,discrete.data());
    if(uniform.unsigned_values>=0)gl.Uniform4uiv(uniform.unsigned_values,count,unsigned_lanes.data());
}

void set_authored_camera(const Gl& gl,GLint location,const CameraView::ProjectionRows& rows) {
    if (location<0) return;
    std::array<float,std::tuple_size_v<CameraView::ProjectionRows>> values{};
    for (std::size_t i=0;i<rows.size();++i) {
        if (!(std::abs(rows[i])<=std::numeric_limits<float>::max()))
            throw std::invalid_argument("authored camera transform exceeds OpenGL float range");
        values[i]=static_cast<float>(rows[i]);
    }
    gl.Uniform4fv(location,5,values.data());
}

void set_authored_frame(const Gl& gl,GLint location,Viewport viewport,float time) {
    if (location<0) return;
    if (!std::isfinite(time)) throw std::invalid_argument("non-finite spatial shader TIME");
    const float values[]{float(viewport.width),float(viewport.height),time,0.f};
    gl.Uniform4fv(location,1,values);
}

void set_authored_camera_layers(const Gl& gl, GLint location, std::uint32_t mask) {
    if (location<0) return;
    const GLuint lanes[]{mask,0,0,0};
    gl.Uniform4uiv(location,1,lanes);
}

void bind_shader_model(const Gl& gl, const RenderScene& scene,const ShaderLibraries& libraries,
                       std::size_t first, GLint id, GLint model, ShaderValueLocations values, bool pick) {
    if (id<0 && model<0 && values.instance_custom<0) return;
    const auto& tri=scene.triangles[first];
    const auto& m=scene.materials[tri.material];
    if (id>=0) {
        if (!uses_shader_vertex(m)) gl.Uniform1i(id,0);
        else if (pick) bind_shader_values(gl,libraries,&*m.shader,scene.shader_globals,id,values);
        else {
            const auto found=std::find(libraries.begin(),libraries.end(),m.shader->code);
            if (found==libraries.end()) throw std::invalid_argument("authored vertex program changed during OpenGL session");
            gl.Uniform1i(id,static_cast<GLint>(found-libraries.begin()+1));
        }
    }
    if ((model<0 && values.instance_custom<0) || !uses_shader_model(m)) return;
    const auto& occurrence=shader_scene_model(scene,tri);
    if (model>=0) {
        const auto matrix=shader_model_matrix(occurrence);
        gl.Uniform4fv(model,4,matrix.data());
    }
    if (values.instance_custom>=0 && m.shader->code->spatial_instance_custom)
        gl.Uniform4fv(values.instance_custom,1,occurrence.instance_custom.data());
}

struct SceneDraw {
    GLuint vao = 0, buffer = 0;
    std::array<GLuint,mesh_channel_count> channel_buffers{};
    unsigned mesh_channels=0;
    std::size_t capacity = 0;
    CameraUniforms camera;
    GLint light_count, light_direction, light_energy, light_position_range, light_shape;
    GLint base, has_base, has_bake, blend_pass;
    GLint vertex_color_as_albedo;
    GLint surface_style, surface_flow_coat;
    GLint transmission_tint, transmission_params;
    GLint alpha_cutoff;
    GLint toon_count, toon_bands;
    GLint fragment_count, fragment_rows;
    GLint godot_shader_id;
    GLint godot_alpha_depth_prepass = -1;
    GLint godot_spatial_blend = -1;
    GLint godot_streaming_row=-1;
    const StreamingFeedbackRows* feedback_rows=nullptr;
    ShaderValueLocations godot_values;
    GLint godot_vertex_id, godot_model;
    GLint authored_camera, authored_frame, authored_camera_layers;
    ShaderLibraries libraries;
    GLint outline_style, outline_delta;
    GLuint ink_buffer = 0;
    std::size_t ink_capacity = 0;
    GLint ink_style;
    bool ink_attribute_enabled = false;
    std::vector<interior_ink::InkVertex> ink_vertices;
    std::vector<LitVertex> vertices;
    std::vector<SceneUv> uv;
    GLuint local_buffer = 0;
    std::size_t local_capacity = 0;
    std::vector<ShaderLocalVertex> local;
    std::vector<PosedTriangle> input;
    std::vector<MaterialRun> runs, view_runs;
    bool camera_texture_capture = false;
    CameraView::ProjectionRows projection{};
    std::uint32_t camera_layers = UINT32_MAX;
    float captured_shader_time = 0;
    bool geometry_valid = false, world_projection = false;
    bool has_outline = false, has_ink = false;
    std::vector<SortedTriangle> transparent;
    TextureCache base_textures, bake_textures;
    SamplerCache base_samplers;
    GLuint bound_base_sampler = 0;

    SceneDraw(const Gl& gl, GLuint shader, ShaderLibraries custom) : camera(gl, shader), libraries(std::move(custom)) {
        const auto loc = [&](const char* name) { return gl.GetUniformLocation(shader, name); };
        light_count = loc("lightCount");
        light_direction = loc("lightDirection[0]");
        light_energy = loc("lightEnergy[0]");
        light_position_range = loc("lightPositionRange[0]");
        light_shape = loc("lightShape[0]");
        base = loc("baseFactor");
        vertex_color_as_albedo = loc("vertexColorAsAlbedo");
        has_base = loc("hasBase");
        has_bake = loc("hasBake");
        surface_style = loc("surfaceStyle");
        surface_flow_coat = loc("surfaceFlowCoat");
        transmission_tint=loc("transmissionTint");
        transmission_params=loc("transmissionParams");
        blend_pass = loc("blendPass");
        alpha_cutoff = loc("alphaCutoff");
        toon_count = loc("toonCount");
        toon_bands = loc("toonBands[0]");
        fragment_count = loc("fragmentCount");
        fragment_rows = loc("fragmentRows[0]");
        godot_shader_id = loc("godotShaderId");
        godot_alpha_depth_prepass = loc("godotAlphaDepthPrepass");
        godot_spatial_blend = loc("godotSpatialBlend");
        godot_streaming_row=loc("godotStreamingRow");
        godot_values = shader_value_locations(gl,shader);
        godot_vertex_id=loc("godotVertexId");
        godot_model=loc("godotModel[0]");
        authored_camera = loc("authoredCamera[0]");
        authored_frame = loc("godotFrame");
        authored_camera_layers = loc("godotCameraLayers");
        outline_style = loc("outlineStyle");
        outline_delta = loc("outlineDelta[0]");
        ink_style = loc("inkStyle");
        gl.UseProgram(shader);
        gl.Uniform1i(loc("baseMap"), 0);
        gl.Uniform1i(loc("bakeMap"), 1);
        gl.Uniform1i(loc("sceneNormalMap"), normal_sampler_unit);
        set_spatial_sampler_units(gl,shader);
        gl.GenVertexArrays(1, &vao);
        gl.BindVertexArray(vao);
        gl.GenBuffers(1, &buffer);
        for (const auto& code:libraries) mesh_channels|=code->vertex_channels;
    }

    void prepare_geometry(const Gl& gl, const RenderScene& scene, const CameraView& view,
                          bool allow_world, RenderSessionStats& stats);

    void bind_base_sampler(const Gl& gl, GLuint sampler) {
        if (bound_base_sampler == sampler) return;
        gl.BindSampler(0, sampler);
        bound_base_sampler = sampler;
    }

    void invalidate_textures(RenderSessionStats& stats) {
        base_textures.invalidate();
        bake_textures.invalidate();
        stats.resident_texture_backings = stats.resident_texture_bytes = 0;
    }
};

bool zero_normal(Vec3 n) { return n.x == 0 && n.y == 0 && n.z == 0; }

void SceneDraw::prepare_geometry(const Gl& gl, const RenderScene& scene, const CameraView& view,
                                 bool allow_world, RenderSessionStats& stats) {
    const auto count = scene.triangles.size(), vertex_count = count * 3;
    const bool rebuild = !geometry_valid || input.size() != count;
    if (rebuild && mesh_channels) {
        gl.BindVertexArray(vao);
        for (unsigned lane=0;lane<mesh_channel_count;++lane) if (mesh_channels&(1u<<lane)) {
            const auto data=scene.mesh_channel(lane);
            if (!data.count) {
                gl.DisableVertexAttribArray(9+lane);
                if (lane==bone_indices_lane) {
                    constexpr GLuint zero[4]{};
                    gl.VertexAttribI4uiv(9+lane,zero);
                } else {
                    const auto value=mesh_channel_default(lane);
                    gl.VertexAttrib4fv(9+lane,value.data());
                }
                continue;
            }
            if (data.count!=vertex_count) throw std::invalid_argument("invalid scene vertex channel length");
            auto& stream=channel_buffers[lane];
            if (!stream) gl.GenBuffers(1,&stream);
            gl.BindBuffer(array_buffer,stream);
            const auto stride=static_cast<GLsizei>(mesh_channel_stride(lane));
            gl.BufferData(array_buffer,data.count*stride,data.values,0x88E4 /* GL_STATIC_DRAW */);
            if (lane==bone_indices_lane) gl.VertexAttribIPointer(9+lane,4,GL_UNSIGNED_SHORT,stride,nullptr);
            else if (lane==bone_weights_lane) gl.VertexAttribPointer(9+lane,4,GL_UNSIGNED_SHORT,GL_TRUE,stride,nullptr);
            else gl.VertexAttribPointer(9+lane,4,GL_FLOAT,GL_FALSE,stride,nullptr);
            gl.EnableVertexAttribArray(9+lane);
        }
        check_error("could not prepare OpenGL scene vertex channels");
    }
    const bool previously_world = world_projection;
    const auto rows = view.projection_rows();
    camera_layers = view.cull_mask();
    captured_shader_time = scene.shader_time;
    const bool camera_changed = rebuild || rows != projection;
    const bool facing_changed = camera_changed && (rebuild || view.perspective() || projection[15] != rows[15] ||
        projection[12] != rows[12] || projection[13] != rows[13] || projection[14] != rows[14]);
    allow_world = allow_world && shader_camera_safe(rows);
    // A partial scan or upload must not validate a later frame or MASK read.
    geometry_valid = false;
    if (rebuild) {
        vertices.resize(vertex_count);
        uv.resize(vertex_count);
        input.resize(count);
    }

    const auto ortho_toward = view.perspective() ? Vec3{} : view.to_camera({});
    DirtyRange pose_dirty, uv_dirty;
    DirtyRange local_dirty;
    const bool model_local=std::any_of(libraries.begin(),libraries.end(),[](const auto& code) { return code->uses_vertex; });
    if (model_local) {
        if (local.size()<vertex_count) local_dirty.include(local.size(),vertex_count-local.size());
        local.resize(vertex_count);
    }
    bool topology_changed = rebuild, all_safe = true, outlined = false;
    has_outline = has_ink = false;
    std::size_t material = scene.materials.size();
    for (std::size_t i = 0; i < count; ++i) {
        const auto& triangle = scene.triangles[i];
        if (model_local && triangle.material<scene.materials.size() && uses_shader_vertex(scene.materials[triangle.material]) &&
            shader_scene_model(scene,triangle).visible) {
            ShaderLocalVertex corners[3];
            shader_local_triangle(scene,triangle,corners);
            if (std::memcmp(local.data()+i*3,corners,sizeof(corners))!=0) {
                std::copy_n(corners,3,local.data()+i*3);
                local_dirty.include(i*3,3);
            }
        }
        auto& cached = input[i];
        if (i == 0 || triangle.material != material) {
            material = triangle.material;
            if (material >= scene.materials.size()) throw std::invalid_argument("invalid triangle material");
            outlined = scene.materials[material].toon_outline.has_value();
            has_outline |= outlined;
            has_ink |= scene.materials[material].toon_interior_ink.has_value();
        }
        topology_changed |= cached.material != material || cached.point_count != triangle.point_count;
        cached.material = material;
        cached.point_count = triangle.point_count;
        const auto& corners = triangle.vertices;
        const auto first = i * 3;
        for (std::size_t j = 0; j < 3; ++j) {
            const SceneUv coords{corners[j].uv, corners[j].uv2};
            auto& old = uv[first+j];
            if (!rebuild && std::memcmp(&old, &coords, sizeof(coords)) == 0) continue;
            if (!std::isfinite(coords.base.u) || !std::isfinite(coords.base.v) ||
                !std::isfinite(coords.bake.u) || !std::isfinite(coords.bake.v))
                throw std::invalid_argument("non-finite scene UV");
            old = coords;
            uv_dirty.include(first+j, 1);
        }
        const Triangle world{corners[0].position, corners[1].position, corners[2].position};
        const Triangle authored{corners[0].normal, corners[1].normal, corners[2].normal};
        const bool moved = rebuild || std::memcmp(&world, &cached.positions, sizeof(world)) != 0;
        const bool relit = rebuild || std::memcmp(&authored, &cached.normals, sizeof(authored)) != 0;
        if (moved) {
            cached.positions = world;
            cached.safe_for_gpu = shader_position_safe(world[0]) && shader_position_safe(world[1]) &&
                                  shader_position_safe(world[2]);
        }
        all_safe &= cached.safe_for_gpu;
        if (!(moved || relit || cached.outlined != outlined || (cached.needs_facing && facing_changed)))
            continue;
        cached.outlined = outlined;
        cached.normals = authored;
        cached.needs_facing = outlined || zero_normal(authored[0]) || zero_normal(authored[1]) ||
                              zero_normal(authored[2]);
        float winding = 0;
        const auto face = cached.needs_facing
            ? unit_normal(world, view.perspective() ? view.to_camera(world[0]) : ortho_toward, outlined ? &winding : nullptr)
            : Vec3{};
        for (std::size_t j = 0; j < 3; ++j) {
            auto& v = vertices[first+j];
            const auto p = world[j];
            if (allow_world && moved) v.position = {p.x, p.y, p.z, 1};
            const auto n = zero_normal(authored[j]) ? face : normalize_or(authored[j], face);
            const std::array<float, 4> normal{n.x, n.y, n.z,
                winding != 0 && !zero_normal(authored[j]) ? 1.0f : winding};
            if (moved || std::memcmp(&v.normal, &normal, sizeof(normal)) != 0) {
                v.normal = normal;
                pose_dirty.include(first+j, 1);
            }
        }
    }

    // Keep original consecutive runs (do not reorder co-depth or transparent
    // triangles). The non-indexed vertex ordinals also encode MASK ownership.
    if (topology_changed || !scene.models.empty()) {
        runs.clear();
        for (std::size_t first=0; first<count;) {
            const auto slot=input[first].material;
            const bool authored=uses_shader_model(scene.materials[slot]);
            const auto& tri=scene.triangles[first];
            if (authored && !shader_scene_model(scene,tri).visible) { ++first; continue; }
            auto end=first+1;
            while (end<count && input[end].material==slot && (!authored || scene.triangles[end].model==tri.model) &&
                (input[end].point_count!=0)==(tri.point_count!=0) &&
                (!tri.point_count || input[end-1].point_count==3)) ++end;
            runs.push_back({slot,first,end-first});
            first=end;
        }
    }
    // Ink derives screen-space barycentrics from clip coordinates; TAA derives
    // motion from them too. Both retain the known CPU projection/alignment.
    world_projection = allow_world && all_safe && !has_ink;
    if (previously_world != world_projection || (!world_projection && camera_changed)) {
        if (vertex_count) pose_dirty.include(0, vertex_count);
    }
    if (!world_projection || !previously_world) {
        for (auto j = pose_dirty.begin; j < pose_dirty.end; ++j) {
            const auto p = input[j/3].positions[j%3];
            vertices[j].position = world_projection ? std::array<float, 4>{p.x, p.y, p.z, 1}
                                                    : narrow_clip(view.clip(p));
        }
    }
    projection = rows;

    if (pose_dirty.any() || uv_dirty.any()) {
        gl.BindBuffer(array_buffer, buffer);
        if (vertex_count > capacity) {
            // Two independently updated streams share one VAO and allocation.
            // The UV offset is tied to storage capacity, not the live size.
            const auto uv_offset = vertex_count * sizeof(LitVertex);
            gl.BufferData(array_buffer, static_cast<std::ptrdiff_t>(uv_offset + vertex_count * sizeof(SceneUv)),
                          nullptr, dynamic_draw);
            gl.BindVertexArray(vao);
            const auto attribute = [&](GLuint index, GLint size, GLsizei stride, std::size_t offset) {
                gl.VertexAttribPointer(index, size, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offset));
                gl.EnableVertexAttribArray(index);
            };
            attribute(0, 4, sizeof(LitVertex), offsetof(LitVertex, position));
            attribute(1, 4, sizeof(LitVertex), offsetof(LitVertex, normal));
            attribute(2, 2, sizeof(SceneUv), uv_offset + offsetof(SceneUv, base));
            attribute(3, 2, sizeof(SceneUv), uv_offset + offsetof(SceneUv, bake));
            check_error("could not allocate scene vertex buffer");
            capacity = vertex_count;
            ++stats.vertex_buffer_reallocations;
            pose_dirty.include(0, vertex_count);
            uv_dirty.include(0, vertex_count);
        }
        const auto upload = [&](const auto& stream, DirtyRange dirty, std::size_t base, std::uint64_t& counter) {
            if (!dirty.any()) return;
            const auto stride = sizeof(stream.front());
            gl.BufferSubData(array_buffer, static_cast<std::ptrdiff_t>(base + dirty.begin * stride),
                static_cast<std::ptrdiff_t>((dirty.end - dirty.begin) * stride), stream.data() + dirty.begin);
            check_error("could not update scene vertex buffer");
            ++counter;
        };
        upload(vertices, pose_dirty, 0, stats.scene_pose_uploads);
        upload(uv, uv_dirty, capacity * sizeof(LitVertex), stats.scene_uv_uploads);
    }
    if (local_dirty.any()) {
        if (!local_buffer) gl.GenBuffers(1,&local_buffer);
        gl.BindBuffer(array_buffer,local_buffer);
        if (local_capacity<local.size()) {
            gl.BufferData(array_buffer,static_cast<std::ptrdiff_t>(local.size()*sizeof(ShaderLocalVertex)),local.data(),dynamic_draw);
            check_error("could not allocate authored vertex buffer");
            local_capacity=local.size();
            gl.BindVertexArray(vao);
            gl.VertexAttribPointer(7,3,GL_FLOAT,GL_FALSE,sizeof(ShaderLocalVertex),nullptr);
            gl.VertexAttribPointer(8,3,GL_FLOAT,GL_FALSE,sizeof(ShaderLocalVertex),
                reinterpret_cast<const void*>(offsetof(ShaderLocalVertex,normal)));
            gl.EnableVertexAttribArray(7);
            gl.EnableVertexAttribArray(8);
        } else {
            gl.BufferSubData(array_buffer,static_cast<std::ptrdiff_t>(local_dirty.begin*sizeof(ShaderLocalVertex)),
                static_cast<std::ptrdiff_t>((local_dirty.end-local_dirty.begin)*sizeof(ShaderLocalVertex)),local.data()+local_dirty.begin);
            check_error("could not update authored vertex buffer");
        }
    }
    geometry_valid = true;
}

void sort_scene_transparency(SceneDraw& state, const RenderScene& scene, const CameraView& view,
                             const std::vector<Vec3>& captured) {
    auto& sorted = state.transparent;
    sorted.clear();
    for (const auto& run : state.view_runs) {
        if (!scene.materials[run.material].blend) continue;
        for (auto i = run.first; i < run.first + run.count; ++i)
            sorted.push_back({i, scene_effects::transparent_depth(scene,view,captured,i)});
    }
    std::sort(sorted.begin(), sorted.end(), [](auto a, auto b) {
        return a.depth != b.depth ? a.depth > b.depth : a.index < b.index;
    });
}

void clear_scene_stencil() {
    // Clear respects the view's existing scissor, like its color/depth clear.
    glDisable(GL_STENCIL_TEST);
    glStencilMask(0xff);
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
}

class StencilReaderState {
    bool enabled = false;
public:
    ~StencilReaderState() { reset(); }

    void material(const SceneMaterial& material) {
        const auto mask = scene_stencil::state(material);
        if (mask.op != SpatialStencilOp::Read) {
            reset();
            return;
        }
        if (!enabled) {
            glEnable(GL_STENCIL_TEST);
            glStencilMask(0);
            glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
            enabled = true;
        }
        glStencilFunc(mask.compare == SpatialStencilCompare::Equal ? GL_EQUAL : GL_NOTEQUAL,
                      mask.reference, mask.mask);
    }

    void reset() {
        if (!enabled) return;
        glDisable(GL_STENCIL_TEST);
        enabled = false;
    }
};

struct StencilStampPass {
    const GLuint shader;
    const CameraUniforms camera;
    const GLint vertex_id, model, authored_camera, authored_frame, camera_layers;
    const ShaderValueLocations values;

    StencilStampPass(const Gl& gl, bool fp64, const ShaderLibraries& libraries)
        : shader(program(gl, scene_vertex_prefix(fp64) + linked_vertex_libraries(libraries) + std::string(mask_pick_vertex),
                         "#version 330 core\nvoid main() {}")),
          camera(gl, shader), vertex_id(gl.GetUniformLocation(shader, "godotVertexId")),
          model(gl.GetUniformLocation(shader, "godotModel[0]")),
          authored_camera(gl.GetUniformLocation(shader, "authoredCamera[0]")),
          authored_frame(gl.GetUniformLocation(shader, "godotFrame")),
          camera_layers(gl.GetUniformLocation(shader, "godotCameraLayers")), values(shader_value_locations(gl, shader)) {}

    void render(const Gl& gl, const SceneDraw& draw, const RenderScene& scene, Viewport viewport,
                float shader_time, GLuint resume_shader) const {
        // Both callers have a single color output with color/depth writes
        // enabled here. Writers replay coverage without evaluating ALPHA.
        struct Restore {
            const Gl& gl;
            GLuint shader;
            ~Restore() {
                glDisable(GL_STENCIL_TEST);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glDepthMask(GL_TRUE);
                gl.UseProgram(shader);
            }
        } restore{gl, resume_shader};
        gl.UseProgram(shader);
        camera.set(gl, draw.world_projection ? &draw.projection : nullptr);
        set_authored_camera(gl, authored_camera, draw.projection);
        set_authored_frame(gl, authored_frame, viewport, shader_time);
        set_authored_camera_layers(gl, camera_layers, draw.camera_layers);
        glEnable(GL_STENCIL_TEST);
        glStencilMask(0xff);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glDepthMask(GL_FALSE);
        ShaderFaceCull culling;
        for (const auto& run : draw.view_runs) {
            const auto& material = scene.materials[run.material];
            const auto mask = scene_stencil::state(material);
            if (!scene_stencil::writer(mask.op)) continue;
            const bool failed=mask.op==SpatialStencilOp::WriteDepthFail;
            glStencilOp(GL_KEEP, failed?GL_REPLACE:GL_KEEP, failed?GL_KEEP:GL_REPLACE);
            glStencilMask(mask.mask);
            glStencilFunc(GL_ALWAYS, mask.reference, mask.mask);
            culling.material(material);
            bind_shader_model(gl, scene, draw.libraries, run.first, vertex_id, model, values, true);
            glDrawArrays(GL_TRIANGLES, static_cast<GLint>(run.first * 3), static_cast<GLsizei>(run.count * 3));
        }
    }
};


// Resolve geometry ownership at the physical pixel center. Do not use the
// composited alpha to decide whether a cutout occludes the triangle behind it.
// In particular, the resolved image can be opaque on both sides of the cutout.
struct MaskPickPass {
    DrawTarget target;
    GLuint shader;
    CameraUniforms camera;
    GLint has_base, base_alpha, cutoff, vertex_color_as_albedo, alpha_blend_pick;
    GLint godot_shader_id;
    ShaderValueLocations godot_values;
    GLint godot_vertex_id, godot_model, authored_camera, authored_frame, authored_camera_layers;
    int width = 0, height = 0;

    MaskPickPass(const Gl& gl, bool fp64, const ShaderLibraries& libraries)
        : shader(program(gl, scene_vertex_prefix(fp64) + linked_vertex_libraries(libraries) + std::string(mask_pick_vertex),
                         std::string(scene_fragment_header) + std::string(mask_cutout_glsl) +
                         linked_shader_libraries(libraries, ShaderFragmentPass::pick) + std::string(mask_pick_fragment))), camera(gl, shader) {
        gl.UseProgram(shader);
        gl.Uniform1i(gl.GetUniformLocation(shader, "baseMap"), 0);
        set_spatial_sampler_units(gl,shader);
        has_base = gl.GetUniformLocation(shader, "hasBase");
        base_alpha = gl.GetUniformLocation(shader, "baseAlpha");
        cutoff = gl.GetUniformLocation(shader, "alphaCutoff");
        vertex_color_as_albedo = gl.GetUniformLocation(shader, "vertexColorAsAlbedo");
        alpha_blend_pick = gl.GetUniformLocation(shader, "alphaBlendPick");
        godot_shader_id=gl.GetUniformLocation(shader,"godotShaderId");
        godot_vertex_id=gl.GetUniformLocation(shader,"godotVertexId");
        godot_model=gl.GetUniformLocation(shader,"godotModel[0]");
        authored_camera=gl.GetUniformLocation(shader,"authoredCamera[0]");
        authored_frame=gl.GetUniformLocation(shader,"godotFrame");
        authored_camera_layers=gl.GetUniformLocation(shader,"godotCameraLayers");
        godot_values=shader_value_locations(gl,shader);
    }

    void render(const Gl& gl, SceneDraw& draw, const RenderScene& scene, int w, int h,
                TextureFilter filter, RenderSessionStats& stats, std::vector<std::uint32_t>& owners,
                ViewportTextures viewport_textures, const StencilStampPass* stencil) {
        if (w != width || h != height) {
            width = height = 0;
            setup_single_target(gl, w, h, r32ui, target, true, stencil != nullptr);
            width = w;
            height = h;
        } else gl.BindFramebuffer(framebuffer, target.framebuffer);

        glViewport(0, 0, width, height);
        glDisable(framebuffer_srgb);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_GEQUAL);
        glClearDepth(0.0);
        glClear(GL_DEPTH_BUFFER_BIT);
        if (stencil) clear_scene_stencil();
        const GLuint clear[4]{};
        gl.ClearBufferuiv(GL_COLOR, 0, clear);

        if (!scene.triangles.empty()) {
            gl.UseProgram(shader);
            // Jitter is applied in the color vertex shader, not the shared buffer.
            camera.set(gl, draw.world_projection ? &draw.projection : nullptr);
            set_authored_camera(gl,authored_camera,draw.projection);
            set_authored_frame(gl,authored_frame,{width,height},draw.captured_shader_time);
            set_authored_camera_layers(gl,authored_camera_layers,draw.camera_layers);
            gl.BindVertexArray(draw.vao);
            gl.ActiveTexture(texture0);
            ShaderFaceCull culling;
            SpatialSamplerUnits authored_samplers{gl};
            const auto submit = [&](const auto& run, const SceneMaterial& m) {
                if (scene_stencil::visual_only(m)) return;
                culling.material(m);
                const auto* coverage = m.shader && links_shader_fragment(*m.shader->code, ShaderFragmentPass::pick)
                    ? &*m.shader : nullptr;
                bind_shader_values(gl, draw.libraries, coverage, scene.shader_globals, godot_shader_id, godot_values);
                if (coverage) authored_samplers.bind(scene, *coverage, filter, draw.base_textures,
                                                     draw.bake_textures, draw.base_samplers, stats, viewport_textures);
                // Fragment and vertex share uniforms when the coverage wrapper is bound.
                bind_shader_model(gl, scene, draw.libraries, run.first, godot_vertex_id,
                                  godot_model, godot_values, !coverage);
                const bool blend_pick = m.vertex_color_as_albedo && m.blend;
                const auto base = (m.alpha_cutoff || blend_pick) ? m.base_texture : -1;
                gl.Uniform1i(vertex_color_as_albedo, m.vertex_color_as_albedo);
                gl.Uniform1i(alpha_blend_pick, blend_pick);
                gl.Uniform1f(cutoff, m.alpha_cutoff.value_or(-1.f));
                gl.Uniform1f(base_alpha, m.base_color[3]);
                gl.Uniform1i(has_base, base >= 0);
                if (base >= 0) {
                    const bool mips = m.base_sampler ? uses_mipmaps(m.base_sampler->min_filter)
                                                    : filter == TextureFilter::LinearMipmap;
                    bind_scene_texture(gl, scene, base, true, filter, mips, draw.base_textures, stats);
                    draw.bind_base_sampler(gl, draw.base_samplers.get(gl, m.base_sampler, stats));
                }
                const bool points=scene.triangles[run.first].point_count!=0;
                const bool wireframe=m.shader && m.shader->code->spatial_wireframe;
                if (wireframe) glPolygonMode(GL_FRONT_AND_BACK,GL_LINE);
                if (points) glEnable(0x8642 /* GL_PROGRAM_POINT_SIZE */);
                glDrawArrays(points?GL_POINTS:GL_TRIANGLES, static_cast<GLint>(run.first * 3),
                             static_cast<GLsizei>(draw_vertex_count(scene.triangles,run.first,run.count)));
                if (points) glDisable(0x8642 /* GL_PROGRAM_POINT_SIZE */);
                if (wireframe) glPolygonMode(GL_FRONT_AND_BACK,GL_FILL);
            };
            if (stencil) {
                for (const auto& run : draw.view_runs) {
                    const auto& material = scene.materials[run.material];
                    if (!material.blend) submit(run, material);
                }
                culling.reset();
                stencil->render(gl, draw, scene, {w,h}, draw.captured_shader_time, shader);
                StencilReaderState reader;
                for (const auto& run : draw.view_runs) {
                    const auto& material = scene.materials[run.material];
                    if (!material.blend) continue;
                    reader.material(material);
                    submit(run, material);
                }
            } else {
                for (const auto& run : draw.view_runs) submit(run, scene.materials[run.material]);
            }
            draw.bind_base_sampler(gl, 0);
        }
        owners.resize(static_cast<std::size_t>(width) * height);
        glReadPixels(0, 0, width, height, red_integer, GL_UNSIGNED_INT, owners.data());
        check_error("OpenGL MASK pick readback failed");
        for (int y = 0; y < height / 2; ++y) {
            auto start = owners.begin() + y * width;
            std::swap_ranges(start, start + width, owners.begin() + (height - 1 - y) * width);
        }
    }
};

#include "directional_shadow_pass.hpp"
#include "gl_vertex_shadow_capture.hpp"
#include "local_shadow_gl_pass.hpp"

void set_lights(const Gl& gl, const RenderScene& scene, const SceneDraw& draw,
                const CameraView::ProjectionRows& projection) {
    if (scene.additional_lights.size() >= max_scene_lights) throw std::invalid_argument("too many scene lights");
    const auto count = scene.additional_lights.size() + 1;
    using Bank = std::array<std::array<float, 4>, max_scene_lights>;
    Bank directions, energy, position_range, shape;
    for (std::size_t i = 0; i < count; ++i) {
        const auto data = pack_scene_light(i == 0 ? scene.light : scene.additional_lights[i - 1], projection);
        directions[i] = data.direction;
        energy[i] = data.energy;
        position_range[i] = data.position_range;
        shape[i] = data.shape;
    }
    gl.Uniform1i(draw.light_count, static_cast<GLint>(count));
    const auto upload = [&](GLint location, const Bank& bank) {
        gl.Uniform4fv(location, static_cast<GLsizei>(count), bank.front().data());
    };
    upload(draw.light_direction, directions);
    upload(draw.light_energy, energy);
    upload(draw.light_position_range, position_range);
    upload(draw.light_shape, shape);
}

// Keep projection and derivatives in the full viewport. Only opaque geometry
// and its flipped depth snapshot need the local shading neighborhood.
class GlPatchScissor {
    GLint previous[4]{};
    const GLboolean enabled = glIsEnabled(GL_SCISSOR_TEST);
    const int height;
    const RenderRect region;
    RenderRect opaque;

    void set(RenderRect area) const {
        glScissor(area.x, gl_bottom(height, area), area.width, area.height);
    }
public:
    GlPatchScissor(int w, int h, RenderRect patch, bool reads_depth)
        : height(h), region(patch), opaque(patch) {
        if (reads_depth) {
            opaque.x = std::max(0, region.x - 2);
            opaque.y = std::max(0, region.y - 2);
            opaque.width = std::min(w, region.x + region.width + 2) - opaque.x;
            opaque.height = std::min(h, region.y + region.height + 2) - opaque.y;
        }
        glGetIntegerv(GL_SCISSOR_BOX, previous);
        glEnable(GL_SCISSOR_TEST);
        set(opaque);
    }
    GlPatchScissor(const GlPatchScissor&) = delete;
    GlPatchScissor& operator=(const GlPatchScissor&) = delete;
    ~GlPatchScissor() {
        glScissor(previous[0], previous[1], previous[2], previous[3]);
        if (!enabled) glDisable(GL_SCISSOR_TEST);
    }
    void snapshot() const { glScissor(opaque.x, opaque.y, opaque.width, opaque.height); }
    void resume() const { set(region); }
};

ViewportTextures draw_scene(const Gl& gl, SceneDraw& state, const RenderScene& scene, const CameraView& view,
                            TextureFilter filter, RenderSessionStats& stats, directional_shadow::Pass* shadow,
                            const local_shadow_gl::Pass* local_shadow_pass,
                            scene_effects::ShadowPositions positions, bool temporal,
                            GlScreenSnapshot& screen_snapshot, GlDepthSnapshot* depth_snapshot,
                            GLuint scene_framebuffer, GLuint scene_depth, bool multisampled,
                            const StencilStampPass* stencil, GLuint scene_shader,
                            GlOpaqueSurface* opaque_surface, GLint capture_opaque_surface,
                            const std::optional<GlPatchScissor>& scissor) {
    const auto& projection = view.projection_rows();
    set_lights(gl, scene, state, projection);
    set_authored_camera(gl,state.authored_camera,projection);
    set_authored_frame(gl,state.authored_frame,view.viewport(),scene.shader_time);
    set_authored_camera_layers(gl,state.authored_camera_layers,view.cull_mask());
    bool receiving_local_shadow = false;
    if (local_shadow_pass) local_shadow_pass->set_receiver(gl, false);
    const auto set_local_receiver = [&](bool receives) {
        if (local_shadow_pass && receives != receiving_local_shadow) {
            local_shadow_pass->set_receiver(gl, receives);
            receiving_local_shadow = receives;
        }
    };
    if (state.vertices.empty()) return {};
    gl.BindVertexArray(state.vao);
    if (state.has_ink) {
        interior_ink::build_vertices(scene, view.viewport(), [&](std::size_t triangle, unsigned corner) -> const auto& {
            return state.vertices[triangle*3 + corner].position;
        }, state.ink_vertices);
    } else {
        state.ink_vertices.clear();
    }
    const bool active_ink = !state.ink_vertices.empty();
    if (active_ink) {
        if (!state.ink_buffer) gl.GenBuffers(1, &state.ink_buffer);
        gl.BindBuffer(array_buffer, state.ink_buffer);
        const auto ink_bytes = state.ink_vertices.size() * sizeof(interior_ink::InkVertex);
        if (ink_bytes > state.ink_capacity) {
            gl.BufferData(array_buffer, static_cast<std::ptrdiff_t>(ink_bytes), state.ink_vertices.data(), dynamic_draw);
            check_error("could not allocate toon interior ink vertex buffer");
            state.ink_capacity = ink_bytes;
            gl.VertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(interior_ink::InkVertex), nullptr);
        } else {
            gl.BufferSubData(array_buffer, 0, static_cast<std::ptrdiff_t>(ink_bytes), state.ink_vertices.data());
            check_error("could not update toon interior ink vertex buffer");
        }
        if (!state.ink_attribute_enabled) gl.EnableVertexAttribArray(4);
    } else if (state.ink_attribute_enabled) {
        gl.DisableVertexAttribArray(4);
        const GLfloat disabled[4]{};
        gl.Uniform4fv(state.ink_style, 1, disabled);
    }
    state.ink_attribute_enabled = active_ink;
    state.base_textures.handles.resize(scene.textures.size());
    state.bake_textures.handles.resize(scene.textures.size());
    if (shadow) shadow->render(gl,state,scene,view,filter,stats,positions);
    const bool default_mips = filter == TextureFilter::LinearMipmap;
    auto current_material = scene.materials.size();
    ShaderFaceCull culling;
    StencilReaderState stencil_reader;
    bool stencil_readers = false;
    SpatialSamplerUnits authored_samplers{gl};
    ViewportTextures viewport_textures;
    const auto draw = [&](std::size_t index, std::size_t count) {
        const auto material_id = scene.triangles[index].material;
        if (current_material != material_id) {
            current_material = material_id;
            const auto& m = scene.materials[material_id];
            culling.material(m);
            if (stencil_readers) stencil_reader.material(m);
            bind_shader_values(gl,state.libraries,m.shader?&*m.shader:nullptr,scene.shader_globals,state.godot_shader_id,state.godot_values);
            if (state.feedback_rows) {
                const auto row=state.feedback_rows->row(material_id);
                gl.Uniform1i(state.godot_streaming_row,row==StreamingFeedbackRows::absent?-1:static_cast<GLint>(row));
            }
            if (m.shader) authored_samplers.bind(scene,*m.shader,filter,state.base_textures,state.bake_textures,
                                                state.base_samplers,stats,viewport_textures);
            if (active_ink) {
                GLfloat ink[4]{};
                if (const auto& style = m.toon_interior_ink) {
                    ink[0] = style->color.x; ink[1] = style->color.y; ink[2] = style->color.z; ink[3] = style->width_px;
                }
                gl.Uniform4fv(state.ink_style, 1, ink);
            }
            gl.Uniform4fv(state.base, 1, m.base_color.data());
            gl.Uniform1i(state.vertex_color_as_albedo, m.vertex_color_as_albedo);
            gl.Uniform1f(state.alpha_cutoff, m.alpha_cutoff.value_or(-1.f));
            gl.Uniform1i(state.toon_count, static_cast<GLint>(m.toon_ramp.size()));
            if (!m.toon_ramp.empty()) {
                std::array<float, 4 * max_toon_bands> rows;
                std::size_t offset = 0;
                for (const auto& band : m.toon_ramp) {
                    rows[offset++] = band.min_dot;
                    rows[offset++] = band.color.x;
                    rows[offset++] = band.color.y;
                    rows[offset++] = band.color.z;
                }
                gl.Uniform4fv(state.toon_bands, static_cast<GLsizei>(m.toon_ramp.size()), rows.data());
            }
            gl.Uniform1i(state.fragment_count, static_cast<GLint>(m.fragment.size()));
            if (!m.fragment.empty()) {
                std::array<float, 4 * max_fragment_nodes> rows;
                std::size_t offset = 0;
                for (const auto& node : m.fragment) {
                    rows[offset++] = static_cast<float>(node.op);
                    if (node.op == FragmentOp::constant) {
                        rows[offset++] = node.literal.x;
                        rows[offset++] = node.literal.y;
                        rows[offset++] = node.literal.z;
                    } else {
                        const int arity = fragment_arity(node.op);
                        for (int i = 0; i < 3; ++i) rows[offset++] = i < arity ? static_cast<float>(node.refs[i]) : 0.0f;
                    }
                }
                gl.Uniform4fv(state.fragment_rows, static_cast<GLsizei>(m.fragment.size()), rows.data());
            }
            gl.Uniform1i(state.has_base, m.base_texture >= 0);
            gl.Uniform1i(state.has_bake, m.lightmap >= 0);
            gl.ActiveTexture(texture0);
            const bool base_mips = m.base_sampler ? uses_mipmaps(m.base_sampler->min_filter) : default_mips;
            bind_scene_texture(gl, scene, m.base_texture, true, filter, base_mips, state.base_textures, stats);
            state.bind_base_sampler(gl, state.base_samplers.get(gl, m.base_sampler, stats));
            gl.ActiveTexture(texture0 + 1);
            bind_scene_texture(gl, scene, m.lightmap, false, filter, default_mips, state.bake_textures, stats);
            const GLfloat surface[]{m.normal_texture>=0 ? m.normal_scale : 0.f, m.anisotropy, m.roughness, m.clearcoat};
            const GLfloat flow[]{m.anisotropy_flow[0], m.anisotropy_flow[1], m.clearcoat_roughness, 0};
            gl.Uniform4fv(state.surface_style, 1, surface);
            gl.Uniform4fv(state.surface_flow_coat, 1, flow);
            const GLfloat transmission[]{m.transmission_depth,m.transmission_boost,0,0};
            gl.Uniform4fv(state.transmission_tint,1,m.transmission_tint.data());
            gl.Uniform4fv(state.transmission_params,1,transmission);
            if (m.normal_texture>=0 && m.normal_scale>0.f) {
                gl.ActiveTexture(texture0 + normal_sampler_unit);
                bind_scene_texture(gl, scene, m.normal_texture, false, filter, default_mips, state.bake_textures, stats);
            }
        }
        bind_shader_model(gl,scene,state.libraries,index,state.godot_vertex_id,state.godot_model,state.godot_values,false);
        const bool points=scene.triangles[index].point_count!=0;
        const auto& shader=scene.materials[material_id].shader;
        const bool wireframe=shader && shader->code->spatial_wireframe;
        if (wireframe) glPolygonMode(GL_FRONT_AND_BACK,GL_LINE);
        if (points) glEnable(0x8642 /* GL_PROGRAM_POINT_SIZE */);
        const auto submit = [&](std::size_t first, std::size_t size) {
            glDrawArrays(points ? GL_POINTS : GL_TRIANGLES, static_cast<GLint>(first * 3),
                         static_cast<GLsizei>(draw_vertex_count(scene.triangles, first, size)));
        };
        if (local_shadow_pass) {
            local_shadow::receiver_spans(scene, index, count, [&](auto first, auto size, bool receives) {
                set_local_receiver(receives);
                submit(first, size);
            });
        } else {
            submit(index, count);
        }
        if (points) glDisable(0x8642 /* GL_PROGRAM_POINT_SIZE */);
        if (wireframe) glPolygonMode(GL_FRONT_AND_BACK,GL_FILL);
    };
    const auto material_runs = [&](auto&& submit_run) {
        for (const auto& run : state.view_runs)
            submit_run(scene.materials[run.material], run.first, run.count);
    };
    gl.Uniform1i(state.blend_pass, 0);
    std::optional<GlOpaqueSurface::OpaqueDraw> surface_mrt;
    if (opaque_surface) {
        const auto viewport = view.viewport();
        surface_mrt.emplace(*opaque_surface, scene_framebuffer, capture_opaque_surface,
                            viewport.width, viewport.height, stats);
    }
    bool reads_screen = false, screen_mips = false, reads_depth = false;
    material_runs([&](const auto& material, std::size_t i, std::size_t count) {
        if (!material.blend) draw(i, count);
        else if (material.shader && (!screen_mips || (!reads_depth && depth_snapshot))) {
            for (const auto& policy : material.shader->code->spatial_samplers) {
                reads_depth |= policy.depth;
                if (policy.screen) {
                    reads_screen = true;
                    screen_mips |= uses_mipmaps(spatial_sampler_state(policy).min_filter);
                }
            }
        }
    });
    culling.reset();
    if (surface_mrt) viewport_textures.normal_roughness = surface_mrt->capture(scene_depth, stats);
    if (state.has_outline) {
        set_local_receiver(false);
        if (state.godot_vertex_id>=0) gl.Uniform1i(state.godot_vertex_id,0);
        const std::array<Vec3, 3> axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        std::array<float, 12> clip_delta;
        for (std::size_t i = 0; i < axes.size(); ++i) {
            const auto d = narrow_clip(view.clip_direction(axes[i]));
            std::copy(d.begin(), d.end(), clip_delta.data() + i * 4);
        }
        gl.Uniform4fv(state.outline_delta, 3, clip_delta.data());
        // Reverse Z: test against all opaque surfaces, rejecting coincident
        // depth. Shell depth also occludes subsequent transparent geometry.
        glDepthFunc(GL_GREATER);
        glFrontFace(GL_CCW);
        glCullFace(GL_FRONT);
        glEnable(GL_CULL_FACE);
        material_runs([&](const auto& material, std::size_t i, std::size_t count) {
            if (const auto& outline = material.toon_outline) {
                const GLfloat style[]{outline->color.x, outline->color.y, outline->color.z, outline->thickness};
                gl.Uniform4fv(state.outline_style, 1, style);
                glDrawArrays(GL_TRIANGLES, static_cast<GLint>(i * 3), static_cast<GLsizei>(count * 3));
            }
        });
        const GLfloat disabled[4]{};
        gl.Uniform4fv(state.outline_style, 1, disabled);
        glDisable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glDepthFunc(GL_GEQUAL);
    }
    if (state.transparent.empty()) return {};
    const auto viewport = view.viewport();
    if (stencil) {
        stencil->render(gl, state, scene, viewport, scene.shader_time, scene_shader);
        stencil_readers = true;
    }
    if (reads_screen)
        viewport_textures.screen = screen_snapshot.capture(scene_framebuffer, viewport.width, viewport.height,
                                                           multisampled, true, screen_mips);
    if (reads_depth) {
        if (!depth_snapshot) throw std::logic_error("OpenGL lit session lacks sampleable scene depth");
        if (scissor) scissor->snapshot();
        viewport_textures.depth = depth_snapshot->capture(scene_framebuffer, scene_depth, viewport.width, viewport.height);
        if (scissor) scissor->resume();
    }
    gl.Uniform1i(state.blend_pass, 1);
    if (state.godot_alpha_depth_prepass>=0) {
        struct RestoreAlphaDepth {
            const Gl& gl;
            GLint location;
            ~RestoreAlphaDepth() {
                gl.Uniform1i(location,0);
                glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
            }
        } restore{gl,state.godot_alpha_depth_prepass};
        gl.Uniform1i(state.godot_alpha_depth_prepass,1);
        glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE);
        for (const auto& run:state.view_runs)
            if (scene_stencil::alpha_prepass(scene.materials[run.material])) draw(run.first,run.count);
    }
    glEnable(GL_BLEND);
    if (temporal) gl.Disablei(GL_BLEND, 1); // Metadata records the top layer without RGB blending.
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    // Depth-disabled material still participates in the 3D sorted alpha queue.
    // MASK renders separately with the ordinary depth test.
    bool depth_disabled = false, inverted_depth = false;
    SpatialColorPolicy active_color{};
    const auto blend_mode=[&](SpatialColorPolicy mode) {
        if(mode.blend==active_color.blend && mode.samples==active_color.samples && mode.flags==active_color.flags)return;
        active_color=mode;
        const bool coverage=mode.sample_coverage();
        gl.Uniform1i(state.godot_spatial_blend,coverage?5:static_cast<GLint>(mode.blend));
        gl.BlendEquation(mode.blend==SpatialBlend::Subtract?0x800B /* GL_FUNC_REVERSE_SUBTRACT */:0x8006 /* GL_FUNC_ADD */);
        if (coverage) gl.BlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ZERO);
        else if(mode.blend==SpatialBlend::Add || mode.blend==SpatialBlend::Subtract) glBlendFunc(GL_SRC_ALPHA,GL_ONE);
        else if(mode.blend==SpatialBlend::Multiply) gl.BlendFuncSeparate(GL_DST_COLOR,GL_ZERO,GL_DST_ALPHA,GL_ZERO);
        else glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
        constexpr GLenum alpha_to_coverage=0x809E, alpha_to_one=0x809F;
        if (coverage) glEnable(alpha_to_coverage); else glDisable(alpha_to_coverage);
        if (mode.samples==SpatialAlphaToCoverage::CoverageAndOne) glEnable(alpha_to_one); else glDisable(alpha_to_one);
        glDepthMask(coverage && mode.cutout() ? GL_TRUE : GL_FALSE);
    };
    try {
        for (const auto& item : state.transparent) {
            const auto& shader = scene.materials[scene.triangles[item.index].material].shader;
            const bool invert = shader && shader->code->spatial_depth_test_inverted;
            if (invert!=inverted_depth) {
                glDepthFunc(invert?GL_LESS:GL_GEQUAL);
                inverted_depth=invert;
            }
            const bool disable_depth = shader && shader->code->spatial_depth_test_disabled;
            if (disable_depth != depth_disabled) {
                if (disable_depth) glDisable(GL_DEPTH_TEST);
                else glEnable(GL_DEPTH_TEST);
                depth_disabled = disable_depth;
            }
            blend_mode(shader?shader->code->spatial_color:SpatialColorPolicy{});
            draw(item.index, 1);
        }
    } catch (...) {
        blend_mode({});
        if (depth_disabled) glEnable(GL_DEPTH_TEST);
        if (inverted_depth) glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        throw;
    }
    blend_mode({});
    if (depth_disabled) glEnable(GL_DEPTH_TEST);
    if (inverted_depth) glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    return viewport_textures;
}


void require_gl_device(const RenderDevice& info, bool allow_software) {
    if (info.known_software && !allow_software) {
        throw std::runtime_error("OpenGL driver is software (" + info.renderer + "); use --allow-software-gl only for intentional software GL");
    }
}

void clear_target(int width, int height, GLenum depth_func) {
    glViewport(0, 0, width, height);
    glDisable(GL_DITHER);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(depth_func);
    glClearDepth(0.0);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

#include "gpu_canvas_item.inc"

} // namespace

#ifdef DOMIRO_RENDER_OPENGL
std::unique_ptr<canvas_gpu::Backend> canvas_gpu::make_opengl(const RenderOptions& options) {
    return std::make_unique<GlCanvas>(options);
}
#endif

RenderDevice query_gl_device() {
    const GlContext context;
    const GlContext::Current current(context);
    return device(context);
}

Frame render_gl(const std::vector<Triangle>& triangles, int width, int height, const RenderOptions& options,
                RenderDevice* actual) {
    GlRenderSession session(triangles, options, true);
    auto frame = session.render_final(width, height, Camera{});
    if (actual) *actual = session.device();
    return frame;
}
Frame render_gl(const std::vector<Triangle>& triangles, int width, int height, const RenderOptions& options,
                const Camera& camera, RenderDevice* actual) {
    GlRenderSession session(triangles, options, false);
    auto frame = session.render_final(width, height, camera);
    if (actual) *actual = session.device();
    return frame;
}

namespace {
struct GlStreamingFeedback {
    StreamingFeedbackRows rows;
    GLuint buffer=0, texture=0;
    static constexpr GLenum texture_buffer=0x8c2a, red_u32=0x8236;
    using TextureBuffer=void(APIENTRY*)(GLenum,GLenum,GLuint);
    using BindImage=void(APIENTRY*)(GLuint,GLuint,GLint,GLboolean,GLint,GLenum,GLenum);
    using Barrier=void(APIENTRY*)(GLbitfield);
    using ReadBuffer=void(APIENTRY*)(GLenum,std::ptrdiff_t,std::ptrdiff_t,void*);
    BindImage bind_image;
    Barrier barrier;
    ReadBuffer read_buffer;
    GLsizei bytes;

    GlStreamingFeedback(const Gl& gl,const RenderScene& scene)
        : rows(scene), bind_image(gl_proc<BindImage>(gl.context,"glBindImageTexture")),
          barrier(gl_proc<Barrier>(gl.context,"glMemoryBarrier")),
          read_buffer(gl_proc<ReadBuffer>(gl.context,"glGetBufferSubData")),
          bytes(static_cast<GLsizei>(rows.count()*sizeof(std::uint32_t))) {
        if (!bytes) throw std::invalid_argument("STREAMING_LOD has no writer materials");
        gl.GenBuffers(1,&buffer);
        gl.BindBuffer(texture_buffer,buffer);
        gl.BufferData(texture_buffer,bytes,nullptr,0x88e9 /* GL_DYNAMIC_READ */);
        glGenTextures(1,&texture);
        glBindTexture(texture_buffer,texture);
        gl_proc<TextureBuffer>(gl.context,"glTexBuffer")(texture_buffer,red_u32,buffer);
        check_error("OpenGL STREAMING_LOD allocation failed");
    }
    void clear(const Gl& gl) const {
        const std::array<std::uint32_t,StreamingFeedbackRows::limit> empty{};
        barrier(0x0200 /* GL_BUFFER_UPDATE_BARRIER_BIT */);
        gl.BindBuffer(texture_buffer,buffer);
        gl.BufferSubData(texture_buffer,0,bytes,empty.data());
        bind_image(0,texture,0,GL_FALSE,0,0x88ba /* GL_READ_WRITE */,red_u32);
    }
    void publish(const Gl& gl,const RenderScene& scene,TextureResidencyFrame& plan) const {
        std::array<std::uint32_t,StreamingFeedbackRows::limit> values{};
        barrier(0x0200 /* GL_BUFFER_UPDATE_BARRIER_BIT */);
        gl.BindBuffer(texture_buffer,buffer);
        read_buffer(texture_buffer,0,bytes,values.data());
        check_error("OpenGL STREAMING_LOD feedback read failed");
        for (unsigned i=0;i<rows.count();++i) rows.publish(scene,plan,i,values[i]);
    }
};
}

struct GlRenderSession::Impl {
    const RenderScene& scene;
    const int samples;
    const TextureFilter filter;
    const RenderReadbackObserver readback_observer;
    TextureResidencyFrame* const texture_residency;
    const std::thread::id owner = std::this_thread::get_id();
    GlContext context;
    RenderDevice info{};
    RenderSessionStats counters{};
    std::optional<Gl> gl;
    GlViewportCanvas canvas;
    std::optional<GlStreamingFeedback> streaming;
    std::optional<SceneDraw> draw;
    std::optional<MaskPickPass> mask_pick;
    std::optional<StencilStampPass> stencil;
    std::optional<MsaaPass> msaa;
    std::optional<TemporalPass> temporal;
    GLint temporal_jitter = -1, temporal_moved = -1;
    std::optional<SceneDisplayPass> display;
    std::optional<directional_shadow::Pass> directional_shadows;
    const bool local_shadows_requested;
    local_shadow::Plan local_shadow_plan;
    std::optional<local_shadow_gl::Pass> local_shadows;
    std::optional<GlVertexShadowCapture> shadow_capture;
    std::vector<Vec3> captured_camera_positions, captured_caster_positions;
    std::vector<MaterialRun> shadow_caster_runs;
    std::optional<std::uint64_t> camera_capture_key, caster_capture_key;
    bool shadow_vertex_branches = false;
    GLuint shader = 0;
    bool fp64 = false, rendered_geometry = false;
    SceneLinearTarget target;
    std::optional<GlScreenSnapshot> screen_snapshot;
    std::optional<GlDepthSnapshot> depth_snapshot;
    std::optional<GlOpaqueSurface> opaque_surface;
    std::optional<GlMsaaOwners> sample_owners;
    bool has_sample_coverage=false, rendered_sample_owners=false;
    GLint capture_opaque_surface = -1;
    ViewportTextures rendered_viewport_textures;
    int width = 0, height = 0;

    Impl(const RenderScene& source, const RenderOptions& options)
        : scene(source), samples(options.msaa_samples), filter(options.texture_filter),
          readback_observer(options.readback_observer), texture_residency(options.texture_residency),
          canvas(options), local_shadows_requested(local_shadow::requested(scene)) {
        validate_fragment_depth_scene(scene, options.temporal_aa);
        validate_spatial_color_scene(scene,samples,options.temporal_aa);
        scene_stencil::validate_occlusion(scene);
        scene_stencil::validate_occlusion_quality(scene,options.temporal_aa);
        const bool use_stencil = scene_stencil::enabled(scene);
        scene_stencil::validate_quality(use_stencil, samples, options.temporal_aa, options.directional_shadows);
        if (use_stencil) scene_stencil::validate(scene);
        if (options.directional_shadows) validate_displaced_shadow_programs(scene);
        const GlContext::Current current(context);
        info = domiro::device(context);
        require_gl_device(info, options.allow_software);
        counters.context_creations = 1;
        gl.emplace(Gl{context});
        if (spatial_streaming_enabled(scene)) {
            GLint extension_count=0;
            glGetIntegerv(0x821d /* GL_NUM_EXTENSIONS */,&extension_count);
            bool image_atomics=false;
            for (GLint i=0;i<extension_count&&!image_atomics;++i) {
                const auto name=reinterpret_cast<const char*>(gl->GetStringi(GL_EXTENSIONS,i));
                image_atomics=name && std::string_view(name)=="GL_ARB_shader_image_load_store";
            }
            if (!image_atomics) throw std::invalid_argument("OpenGL STREAMING_LOD requires GL_ARB_shader_image_load_store");
            // The linked color program uses early tests. Do not change late
            // depth/coverage semantics of another program in the scene.
            if (std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
                return m.blend || m.alpha_cutoff || (m.shader && (m.shader->code->uses_discard ||
                    m.shader->code->spatial_fragment_depth || m.shader->code->spatial_color.nondefault()));
            })) throw std::invalid_argument("OpenGL STREAMING_LOD requires opaque-only scene coverage");
            streaming.emplace(*gl,scene);
        }
        screen_snapshot.emplace(*gl);
        // TAA intentionally shares the CPU clip stream with its motion analysis.
        fp64 = !options.temporal_aa && scene_shader_fp64(*gl);
        auto libraries=scene_shader_libraries(scene);
        shadow_vertex_branches = std::any_of(libraries.begin(), libraries.end(),
            [](const auto& code) { return code->spatial_shadow_vertex; });
        if (has_spatial_varyings(libraries)) {
            // This context is session-owned. Use Vulkan's first-corner rule
            // for flat data in the color, ownership, and shadow passes.
            using ProvokingVertex = void (APIENTRY*)(GLenum);
            gl_proc<ProvokingVertex>(context, "glProvokingVertex")(first_vertex_convention);
        }
        const bool spatial_view=std::any_of(libraries.begin(),libraries.end(),[](const auto& code) { return code->spatial_view; });
        has_sample_coverage=std::any_of(libraries.begin(),libraries.end(),[](const auto& code) {
            return code->spatial_color.sample_coverage();
        });
        const std::string owner_def=has_sample_coverage?"#define DOMIRO_MSAA_OWNERS\n":"";
        const auto vertex = scene_vertex_prefix(fp64) + (spatial_view ? "#define DOMIRO_GODOT_SPATIAL_VIEW1\n" : "") +
            owner_def +
            (options.temporal_aa ? std::string(temporal_scene_vertex) : std::string()) +
            linked_vertex_libraries(libraries,true) + std::string(scene_vertex);
        const auto custom=linked_shader_libraries(libraries);
        const bool read_opaque_surface = std::any_of(libraries.begin(), libraries.end(),
            [](const auto& code) { return code->reads_normal_roughness(); });
        if (read_opaque_surface && options.temporal_aa)
            throw std::invalid_argument("OpenGL spatial normal/roughness does not support TAA");
        const auto opaque_output = read_opaque_surface
            ? "#define DOMIRO_OPAQUE_SURFACE\nlayout(location=2) out vec4 godotOpaqueSurface;\n"
              "uniform bool godotCaptureOpaqueSurface;\n" + std::string(detail::scene_opaque_surface_glsl)
            : std::string();
        const std::string owner_output=has_sample_coverage
            ? owner_def+"flat in uint sceneOwner;\nlayout(location=1) out uvec2 sampleOwner;\n" : std::string();
        const auto fragment = std::string(scene_fragment_header) + (streaming ? std::string(streaming_glsl) : std::string()) +
            (scene_stencil::has_alpha_prepass(scene)?"#define DOMIRO_ALPHA_DEPTH_PREPASS\n":"") +
            opaque_output + owner_output +
            (local_shadows_requested ? "#define DOMIRO_LOCAL_SHADOWS\n" + std::string(detail::local_shadow_glsl) : std::string()) +
            (options.temporal_aa ? std::string(temporal_scene_fragment) : std::string()) +
            std::string(mask_cutout_glsl) + std::string(interior_ink::fragment_shader) + std::string(scene_fragment_lights) +
            std::string(detail::scene_surface_glsl) + custom + std::string(scene_fragment);
        shader = options.directional_shadows
            ? program(*gl, detail::directional_shadow_scene_source(vertex, false),
                      detail::directional_shadow_scene_source(fragment, true))
            : program(*gl, vertex, fragment);
        ++counters.program_links;
        if (read_opaque_surface)
            capture_opaque_surface = gl->GetUniformLocation(shader, "godotCaptureOpaqueSurface");
        gl->UseProgram(shader);
        gl->Uniform1i(gl->GetUniformLocation(shader, "sceneRadiance"), options.agx);
        if (local_shadows_requested)
            gl->Uniform1i(gl->GetUniformLocation(shader, "domiroLocalShadowAtlas"), local_shadow_gl::texture_unit);
        display.emplace(*gl, options.temporal_aa ? 1 : samples, options.agx);
        ++counters.program_links;
        const bool read_depth = std::any_of(libraries.begin(), libraries.end(), [](const auto& code) { return code->reads_depth(); });
        if (samples > 1) msaa.emplace(*gl, samples, false, read_depth);
        if (read_depth) {
            depth_snapshot.emplace(*gl, samples);
            ++counters.program_links;
        }
        if (use_stencil) {
            stencil.emplace(*gl, fp64, libraries);
            ++counters.program_links;
        }
        draw.emplace(*gl, shader, std::move(libraries));
        for (const auto& m : scene.materials) draw->mesh_channels |= material_mesh_channels(m);
        if (streaming) draw->feedback_rows=&streaming->rows;
        draw->camera_texture_capture=options.camera_texture_capture;
        draw->base_textures.frames=options.camera_texture_frames;
        draw->base_textures.web_frames=draw->bake_textures.web_frames=options.web_texture_frames;
        if (options.directional_shadows)
            directional_shadows.emplace(*gl, shader, draw->vao, draw->libraries, counters);
        if (std::any_of(scene.materials.begin(),scene.materials.end(),[&](const auto& m) {
            return capture_shader_positions(m, options.directional_shadows);
        })) {
            shadow_capture.emplace(*gl,draw->libraries);
            ++counters.program_links;
        }
        if (options.temporal_aa) {
            temporal.emplace(*gl, samples);
            temporal_jitter = gl->GetUniformLocation(shader, "temporalJitter");
            temporal_moved = gl->GetUniformLocation(shader, "temporalMoved");
            ++counters.program_links;
        }
    }

    void check_thread() const {
        if (owner != std::this_thread::get_id()) throw std::logic_error("OpenGL render session called from a foreign thread");
    }
};

struct GlRenderSession::FlatImpl {
    const std::vector<Triangle>& triangles;
    const int samples;
    const bool auto_frame, custom;
    const RenderReadbackObserver readback_observer;
    const std::thread::id owner = std::this_thread::get_id();
    GlContext context;
    RenderDevice info;
    RenderSessionStats counters{};
    std::optional<Gl> gl;
    GlViewportCanvas canvas;
    GLuint shader = 0, vao = 0, buffer = 0;
    std::size_t vertex_capacity = 0;
    DrawTarget target;
    std::optional<MsaaPass> msaa;
    int width = 0, height = 0;

    FlatImpl(const std::vector<Triangle>& source, const RenderOptions& options, bool fit)
        : triangles(source), samples(options.msaa_samples), auto_frame(fit),
          custom(!options.vertex_shader.empty()), readback_observer(options.readback_observer), canvas(options) {
        const GlContext::Current current(context);
        info = domiro::device(context);
        require_gl_device(info, options.allow_software);
        counters.context_creations = 1;
        gl.emplace(Gl{context});
        shader = custom ? program(*gl, read_shader(options.vertex_shader), read_shader(options.fragment_shader))
                        : program(*gl, default_vertex, default_fragment);
        counters.program_links = 1;
        if (samples > 1) {
            msaa.emplace(*gl, samples, true);
            ++counters.program_links;
        }
        gl->GenVertexArrays(1, &vao);
        gl->BindVertexArray(vao);
        gl->GenBuffers(1, &buffer);
        gl->BindBuffer(array_buffer, buffer);
        gl->VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
        gl->VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                            reinterpret_cast<const void*>(offsetof(Vertex, normal)));
        gl->VertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                            reinterpret_cast<const void*>(offsetof(Vertex, clip)));
        gl->EnableVertexAttribArray(0);
        gl->EnableVertexAttribArray(1);
        gl->EnableVertexAttribArray(2);
        check_error("could not initialize OpenGL triangle stream");
    }

    void check_thread() const {
        if (owner != std::this_thread::get_id()) throw std::logic_error("OpenGL render session called from a foreign thread");
    }

    Frame render(int w, int h, const Camera& camera, RenderRect region) {
        check_thread();
        check_frame_size(w, h, samples);
        if (triangles.size() > static_cast<std::size_t>(std::numeric_limits<GLsizei>::max() / 3)) {
            throw std::runtime_error("too many vertices for the OpenGL draw call");
        }
        const auto vertices = auto_frame ? pack(triangles, w, h, custom) : pack(triangles, CameraView(camera, {w, h}));
        const GlContext::Current current(context);
        if (w != width || h != height) {
            width = height = 0;
            if (msaa) msaa->resize(*gl, w, h);
            else setup_single_target(*gl, w, h, rgba8, target, true);
            width = w;
            height = h;
            ++counters.framebuffer_reallocations;
        }
        if (msaa) msaa->begin(*gl);
        else gl->BindFramebuffer(framebuffer, target.framebuffer);
        gl->UseProgram(shader);
        clear_target(w, h, auto_frame ? GL_GREATER : GL_GEQUAL);
        if (!vertices.empty()) {
            gl->BindVertexArray(vao);
            gl->BindBuffer(array_buffer, buffer);
            const auto bytes = static_cast<std::ptrdiff_t>(vertices.size() * sizeof(Vertex));
            if (vertices.size() > vertex_capacity) {
                gl->BufferData(array_buffer, bytes, vertices.data(), dynamic_draw);
                check_error("could not allocate OpenGL triangle stream");
                vertex_capacity = vertices.size();
                ++counters.vertex_buffer_reallocations;
            } else {
                gl->BufferSubData(array_buffer, 0, bytes, vertices.data());
            }
            glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size()));
        }
        check_error("OpenGL draw failed");
        if (msaa) msaa->resolve(*gl);
        canvas.compose(*gl,w,h,msaa?msaa->output.framebuffer:target.framebuffer);
        auto frame = read_frame(h, region, readback_observer);
        ++counters.frames_rendered;
        return frame;
    }
};

GlRenderSession::GlRenderSession(const std::vector<Triangle>& triangles, const RenderOptions& options, bool auto_frame) {
    check_sampling_options(options);
    if (options.temporal_aa || options.directional_shadows || options.agx || options.texture_filter != TextureFilter::Nearest)
        throw std::invalid_argument("requested GPU effects require a lit scene");
    if (options.vertex_shader.empty() != options.fragment_shader.empty())
        throw std::invalid_argument("trusted shaders must be supplied as a pair");
    flat_ = std::make_unique<FlatImpl>(triangles, options, auto_frame);
}

GlRenderSession::GlRenderSession(const RenderScene& scene, const RenderOptions& options) {
    check_sampling_options(options);
    if (!options.vertex_shader.empty() || !options.fragment_shader.empty()) {
        throw std::invalid_argument("lit scenes do not accept custom shaders");
    }
    if (!options.texture_residency && has_camera_resident_textures(scene))
        throw std::invalid_argument("camera-resident textures require a neutral RenderSession");
    impl_ = std::make_unique<Impl>(scene, options);
}

GlRenderSession::~GlRenderSession() = default;

const RenderDevice& GlRenderSession::device() const {
    if (flat_) { flat_->check_thread(); return flat_->info; }
    impl_->check_thread();
    return impl_->info;
}
const RenderSessionStats& GlRenderSession::stats() const {
    if (flat_) { flat_->check_thread(); return flat_->counters; }
    impl_->check_thread();
    return impl_->counters;
}

void GlRenderSession::read_mask_pick(std::vector<std::uint32_t>& owners) {
    if (flat_) { flat_->check_thread(); throw std::logic_error("MASK picking requires a lit scene"); }
    auto& session = *impl_;
    session.check_thread();
    if (!session.rendered_geometry || session.draw->input.size() != session.scene.triangles.size()) {
        throw std::logic_error("MASK pick requires a rendered scene");
    }
    if (session.rendered_viewport_textures.screen && !session.screen_snapshot->has_extent(session.width, session.height))
        throw std::logic_error("MASK pick requires a screen snapshot at the rendered extent");
    if (session.rendered_viewport_textures.depth && !session.depth_snapshot->has_extent(session.width, session.height))
        throw std::logic_error("MASK pick requires a depth snapshot at the rendered extent");
    if (session.rendered_viewport_textures.normal_roughness && !session.opaque_surface->has_extent(session.width, session.height))
        throw std::logic_error("MASK pick requires a normal/roughness snapshot at the rendered extent");
    const GlContext::Current current(session.context);
    if (session.rendered_sample_owners) {
        session.sample_owners->read(owners,session.counters);
        return;
    }
    if (!session.mask_pick) {
        session.mask_pick.emplace(*session.gl, session.fp64, session.draw->libraries);
        ++session.counters.program_links;
    }
    session.mask_pick->render(*session.gl, *session.draw, session.scene, session.width, session.height,
        session.filter, session.counters, owners, session.rendered_viewport_textures,
        session.stencil ? &*session.stencil : nullptr);
}

void GlRenderSession::invalidate_textures() {
    if (flat_) { flat_->check_thread(); return; }
    auto& session = *impl_;
    session.check_thread();
    const GlContext::Current current(session.context);
    session.draw->invalidate_textures(session.counters);
    reset_temporal_history();
}

bool GlRenderSession::temporal_pending() const {
    if (flat_) { flat_->check_thread(); return false; }
    impl_->check_thread();
    return impl_->temporal && impl_->temporal->remaining > 0;
}

void GlRenderSession::reset_temporal_history() {
    if (flat_) { flat_->check_thread(); return; }
    impl_->check_thread();
    if (impl_->temporal) impl_->temporal->reset();
}

Frame GlRenderSession::render(int width, int height, const Camera& camera) {
    return render_frame(width, height, camera, false, {0, 0, width, height});
}

Frame GlRenderSession::render_patch(int width, int height, const Camera& camera, RenderRect region) {
    if (region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0 ||
        std::int64_t(region.x) + region.width > width || std::int64_t(region.y) + region.height > height)
        throw std::invalid_argument("OpenGL readback region is outside the frame");
    return render_frame(width, height, camera, false, region);
}

Frame GlRenderSession::render_final(int width, int height, const Camera& camera) {
    return render_frame(width, height, camera, true, {0, 0, width, height});
}

Frame GlRenderSession::render_frame(int width, int height, const Camera& camera, bool final, RenderRect region) {
    if (flat_) return flat_->render(width, height, camera, region);
    auto& session = *impl_;
    session.check_thread();
    session.rendered_geometry = false;
    session.rendered_viewport_textures = {};
    session.rendered_sample_owners=false;
    check_frame_size(width, height, session.samples);
    if (session.temporal) session.temporal->check_size(width, height);
    const CameraView view(camera, {width, height});
    validate_scene(session.scene,session.draw->base_textures.web_frames);
    const GlContext::Current current(session.context);
    const auto prepare_targets = [&](bool wants_surface) {
        const bool sampled_depth = session.depth_snapshot.has_value() || wants_surface;
        if (width == session.width && height == session.height) {
            if (session.msaa) session.msaa->set_depth_texture(*session.gl, width, height, sampled_depth);
            return;
        }
        // On failed reallocation the previous dimensions no longer describe both attachments.
        session.width = session.height = 0;
        if (session.msaa) session.msaa->resize(*session.gl, width, height, sampled_depth);
        else session.target.resize(*session.gl, width, height, session.depth_snapshot.has_value(), session.stencil.has_value());
        session.display->resize(*session.gl, width, height);
        if (session.temporal) session.temporal->resize(*session.gl, width, height,
            session.msaa ? session.msaa->framebuffer_id : session.target.framebuffer);
        session.width = width;
        session.height = height;
        ++session.counters.framebuffer_reallocations;
    };
    if (session.capture_opaque_surface < 0) prepare_targets(false);
    auto& gl = *session.gl;
    auto& temporal = session.temporal;
    GLuint color = 0;
    ViewportTextures viewport_textures;
    Frame frame;
    bool capture_sample_owners=false;
    try {
        auto& draw = *session.draw;
        if (session.texture_residency)
            draw.base_textures.prepare_resident(gl, session.scene, *session.texture_residency, session.filter, session.counters);
        draw.prepare_geometry(gl, session.scene, view, session.fp64, session.counters);
        draw.view_runs.clear();
        for (const auto& run : draw.runs) {
            if (draw.camera_texture_capture && samples_camera_texture(session.scene,session.scene.materials[run.material])) continue;
            visible_triangle_spans(session.scene,view.cull_mask(),run.first,run.count,[&](auto first, auto count) {
                draw.view_runs.push_back({run.material,first,count});
            });
        }
        if (session.has_sample_coverage) {
            capture_sample_owners=std::any_of(draw.view_runs.begin(),draw.view_runs.end(),[&](const auto& run) {
                const auto& shader=session.scene.materials[run.material].shader;
                return shader && shader->code->spatial_color.sample_coverage();
            });
            constexpr auto max_msaa_bytes=256ull*1024*1024;
            if (capture_sample_owners && std::uint64_t(width)*height*(20*session.samples+8)>max_msaa_bytes)
                throw std::runtime_error("OpenGL per-sample color/ownership exceeds the MSAA attachment budget");
            if (capture_sample_owners && !session.sample_owners) session.sample_owners.emplace(gl,session.samples);
            else if (!capture_sample_owners) session.sample_owners.reset();
        }
        bool wants_surface = false;
        if (session.capture_opaque_surface >= 0) {
            wants_surface = std::any_of(draw.view_runs.begin(), draw.view_runs.end(), [&](const auto& run) {
                const auto& m = session.scene.materials[run.material];
                return m.shader && m.shader->code->reads_normal_roughness();
            });
            prepare_targets(wants_surface);
            if (wants_surface && !session.opaque_surface)
                session.opaque_surface.emplace(gl, session.samples, session.counters);
            else if (!wants_surface && session.opaque_surface)
                session.opaque_surface->release(session.counters);
        }
        const auto scene_color = session.msaa ? session.msaa->color : session.target.color;
        color = scene_color;
        const bool local_eligible = session.local_shadows_requested &&
            local_shadow::eligible(session.scene, view, draw.camera_texture_capture);
        if (local_eligible) local_shadow::validate_programs(session.scene, draw.camera_texture_capture);
        const bool directional_positions = session.directional_shadows &&
            scene_effects::directional_shadow_requested(session.scene, view, draw.camera_texture_capture);
        const auto captures = [&](const auto& run) {
            const auto& material = session.scene.materials[run.material];
            if (draw.camera_texture_capture && samples_camera_texture(session.scene, material)) return false;
            if (capture_shader_positions(material, directional_positions)) return true;
            if (!local_eligible || !uses_shader_vertex(material)) return false;
            const auto begin = session.scene.triangles.begin() + run.first;
            return std::any_of(begin, begin + run.count, [&](const auto& triangle) {
                return local_shadow::casts(session.scene, triangle, draw.camera_texture_capture) ||
                    (triangle.receives_shadow && (triangle.render_layers & view.cull_mask()) &&
                     local_shadow::visible(session.scene, triangle, draw.camera_texture_capture));
            });
        };
        const auto camera_spans = [&](auto&& visit) {
            for (const auto& run : draw.runs) if (captures(run)) visit(run.first, run.count);
        };
        auto& caster_runs = session.shadow_caster_runs;
        caster_runs.clear();
        if (session.shadow_vertex_branches && (directional_positions || local_eligible)) {
            for (const auto& run : draw.runs) {
                const auto& material = session.scene.materials[run.material];
                if (!material.shader || !material.shader->code->spatial_shadow_vertex) continue;
                // These are scene runs, not camera-filtered runs. Offscreen
                // and off-layer geometry can cast into the active view.
                local_shadow::spans(run.first, run.count, [&](std::size_t index) {
                    const auto& triangle = session.scene.triangles[index];
                    return (directional_positions && scene_effects::casts_shadow(session.scene, triangle, draw.camera_texture_capture)) ||
                           (local_eligible && local_shadow::casts(session.scene, triangle, draw.camera_texture_capture));
                }, [&](std::size_t first, std::size_t count, bool casts) {
                    if (casts) caster_runs.push_back({run.material, first, count});
                });
            }
        }
        const auto caster_spans = [&](auto&& visit) {
            for (const auto& run : caster_runs) visit(run.first, run.count);
        };
        std::optional<std::uint64_t> capture_inputs;
        const auto capture_positions = [&](const auto& visit_spans, bool casting, auto& cached_key, auto& vertices) {
            scene_effects::TemporalFingerprint spans;
            bool any_capture = false;
            visit_spans([&](auto first, auto count) {
                spans.add(first);
                spans.add(count);
                any_capture = true;
            });
            if (!any_capture) return;
            if (!capture_inputs)
                capture_inputs = scene_effects::authored_vertex_capture_key(session.scene, view, directional_positions || local_eligible);
            spans.add(*capture_inputs);
            spans.add(casting);
            if (cached_key == spans.value) return;
            cached_key.reset();
            if (draw.vertices.size()>scene_effects::max_authored_capture_vertices)
                throw std::invalid_argument("scene exceeds authored vertex capture limit");
            if (!session.shadow_capture) {
                session.shadow_capture.emplace(gl, draw.libraries);
                ++session.counters.program_links;
            }
            vertices.resize(draw.vertices.size());
            session.shadow_capture->capture(gl, draw, session.scene, view.viewport(), visit_spans, casting, vertices);
            cached_key = spans.value;
        };
        capture_positions(camera_spans, false, session.camera_capture_key, session.captured_camera_positions);
        if (!caster_runs.empty())
            capture_positions(caster_spans, true, session.caster_capture_key, session.captured_caster_positions);
        const std::vector<Vec3> no_caster_positions;
        const scene_effects::ShadowPositions positions{session.captured_camera_positions,
            caster_runs.empty() ? no_caster_positions : session.captured_caster_positions};
        sort_scene_transparency(draw, session.scene, view, positions.camera);
        gl.UseProgram(session.shader);
        if (local_eligible)
            session.local_shadow_plan.prepare(session.scene, view, positions, draw.camera_texture_capture);
        const bool local_active = local_eligible && session.local_shadow_plan.active();
        if (session.local_shadows && !local_active) session.local_shadows->set_receiver(gl, false);
        draw.camera.set(gl, draw.world_projection ? &draw.projection : nullptr);
        if (temporal) {
            if (final) temporal->reset();
            else temporal->begin(session.scene, view, camera,
                                 session.directional_shadows.has_value() || session.local_shadows_requested);
            temporal->upload_motion(gl, session.draw->vao);
        }
        const int passes = temporal && final ? TemporalPass::phases : 1;
        const auto scene_framebuffer = session.msaa ? session.msaa->framebuffer_id : session.target.framebuffer;
        std::optional<GlPatchScissor> scissor;
        if ((region.width != width || region.height != height) && !session.canvas.active() &&
            !temporal && !draw.camera_texture_capture && !session.directional_shadows && !local_active &&
            !wants_surface && !capture_sample_owners && !session.streaming) {
            bool screen = false, depth = false;
            for (const auto& run : draw.view_runs) {
                const auto& shader = session.scene.materials[run.material].shader;
                if (!shader) continue;
                if (shader->code->reads_screen()) { screen = true; break; }
                depth |= shader->code->reads_depth();
            }
            if (!screen) scissor.emplace(width, height, region, depth);
        }
        for (int i = 0; i < passes; ++i) {
            if (session.streaming) session.streaming->clear(gl);
            if (session.msaa) session.msaa->begin(gl);
            else {
                gl.BindFramebuffer(framebuffer, scene_framebuffer);
                glDisable(framebuffer_srgb);
            }
            gl.UseProgram(session.shader);
            if (temporal) {
                const auto jitter = temporal->jitter(view.viewport());
                gl.Uniform4fv(session.temporal_jitter, 1, jitter.data());
                gl.Uniform1i(session.temporal_moved, temporal->motion_stream);
            }
            clear_target(width, height, GL_GEQUAL);
            if (session.stencil) clear_scene_stencil();
            if (i == 0 && local_active) {
                if (!session.local_shadows)
                    session.local_shadows.emplace(gl, session.shader, draw.libraries, session.counters);
                draw.base_textures.handles.resize(session.scene.textures.size());
                draw.bake_textures.handles.resize(session.scene.textures.size());
                session.local_shadows->render(gl, draw, session.scene, view, session.local_shadow_plan,
                                              positions, session.filter, session.counters, scene_framebuffer);
            }
            std::optional<GlMsaaOwners::Draw> owner_draw;
            if (capture_sample_owners) owner_draw.emplace(*session.sample_owners,scene_framebuffer,width,height);
            viewport_textures = draw_scene(gl, *session.draw, session.scene, view, session.filter, session.counters,
                                           session.directional_shadows ? &*session.directional_shadows : nullptr,
                                           local_active ? &*session.local_shadows : nullptr,
                                           positions, temporal.has_value(), *session.screen_snapshot,
                                           session.depth_snapshot ? &*session.depth_snapshot : nullptr,
                                           scene_framebuffer,
                                           session.msaa ? session.msaa->depth : session.target.depth, session.msaa.has_value(),
                                           session.stencil ? &*session.stencil : nullptr, session.shader,
                                           wants_surface ? &*session.opaque_surface : nullptr, session.capture_opaque_surface,
                                           scissor);
            owner_draw.reset();
            check_error("OpenGL scene draw failed");
            session.draw->bind_base_sampler(gl, 0);
            if (temporal) color = temporal->accumulate(gl, scene_color, view.viewport());
        }
        session.display->resolve(gl, color);
        session.canvas.compose(gl,width,height,session.display->output.framebuffer);
        frame = read_frame(height, region, session.readback_observer);
        if (session.streaming) session.streaming->publish(gl,session.scene,*session.texture_residency);
    } catch (...) {
        if (temporal) temporal->reset();
        throw;
    }
    if (temporal && final) temporal->reset();
    // Picking reuses the opaque input to the last completed color pass,
    // including when the preceding color frame accumulated temporal phases.
    session.rendered_viewport_textures = viewport_textures;
    session.rendered_sample_owners=capture_sample_owners;
    session.rendered_geometry = true;
    if (session.draw->world_projection && !session.draw->vertices.empty())
        ++session.counters.scene_gpu_projection_frames;
    ++session.counters.frames_rendered;
    return frame;
}

Frame render_gl(const RenderScene& scene, int width, int height, const RenderOptions& options, const Camera& camera) {
    return GlRenderSession(scene, options).render_final(width, height, camera);
}

} // namespace domiro
