// SPDX-License-Identifier: MIT
#pragma once

// Private to gpu.cpp. The pass shares the scene VAO, textures and authored
// sampler cache, but owns an independent raw depth atlas and caster stream.
namespace local_shadow_gl {

constexpr GLuint attribute = 4; // Reuse the color pass's ink attribute, not the mesh COLOR lane.
constexpr GLint texture_unit = 9;
static_assert(texture_unit > normal_sampler_unit);
constexpr GLenum compare_mode = 0x884C;

constexpr std::string_view depth_vertex = R"GLSL(
layout(location=4) in vec3 localCasterWorld;
layout(location=2) in vec2 texCoord;
layout(location=3) in vec2 bakeCoord;
uniform vec4 localOrigin, localParams;
uniform vec4 localBasis[3];
out vec2 shadowUv, shadowUv2;
out float vertexBaseAlpha;
void main() {
    vec3 d = localCasterWorld - localOrigin.xyz;
    float w = dot(d, localBasis[2].xyz);
    // The shared projection stores reverse Z in [0,1]; OpenGL clip Z is [-w,w].
    gl_Position = vec4(localParams.w * vec2(dot(d, localBasis[0].xyz), dot(d, localBasis[1].xyz)),
                       (2.0 * localParams.z - 1.0) * w + 2.0 * localParams.y, w);
    shadowUv = texCoord;
    shadowUv2 = bakeCoord;
    vertexBaseAlpha = godotMesh0.a;
#ifdef DOMIRO_GODOT_VERTEX
    // The camera dispatcher supplies coverage UVs/varyings, not light clip position.
    vec4 unusedClip = vec4(0.0);
    vec3 unusedNormal = vec3(0.0), viewPosition, worldPosition;
    godotVertex(shadowUv, shadowUv2, unusedClip, unusedNormal, viewPosition, worldPosition);
#endif
}
)GLSL";

struct Pass {
    GLuint shader = 0, buffer = 0, target = 0, depth = 0;
    const GLuint scene_shader;
    GLint origin, params, basis;
    GLint caster_mask, caster_has_base;
    GLint godot_shader_id, godot_vertex_id, godot_model;
    GLint authored_camera, authored_frame, authored_camera_layers;
    ShaderValueLocations godot_values;
    GLint receiver, origin_view, receiver_params, axes, view_to_world;
    int atlas_width = 0, atlas_height = 0;
    std::size_t capacity = 0;
    std::vector<Vec3> stream;
    std::vector<MaterialRun> caster_runs;

    Pass(const Gl& gl, GLuint scene_program, const ShaderLibraries& libraries, RenderSessionStats& stats)
        : scene_shader(scene_program) {
        std::string fragment = "#version 330 core\n";
        fragment += mask_cutout_glsl;
        fragment += linked_shader_libraries(libraries, ShaderFragmentPass::local_shadow);
        fragment += "#define main domiroLocalCoverage\n";
        fragment += detail::directional_shadow_depth_body;
        fragment += R"GLSL(
#undef main
uniform vec4 localParams;
void main() {
    domiroLocalCoverage();
    // Keep far-depth precision that the [-w,w] clip conversion would lose.
    gl_FragDepth = localParams.z + localParams.y * gl_FragCoord.w;
}
)GLSL";
        std::string vertex = "#version 330 core\n";
        vertex += linked_vertex_libraries(libraries);
        vertex += depth_vertex;
        shader = program(gl, vertex, fragment);
        ++stats.program_links;
        const auto loc = [&](const char* name) { return gl.GetUniformLocation(shader, name); };
        origin = loc("localOrigin");
        params = loc("localParams");
        basis = loc("localBasis[0]");
        caster_mask = loc("casterMask");
        caster_has_base = loc("casterHasBase");
        godot_shader_id = loc("godotShaderId");
        godot_vertex_id = loc("godotVertexId");
        godot_model = loc("godotModel[0]");
        godot_values = shader_value_locations(gl, shader);
        authored_camera = loc("authoredCamera[0]");
        authored_frame = loc("godotFrame");
        authored_camera_layers = loc("godotCameraLayers");
        const auto scene_loc = [&](const char* name) { return gl.GetUniformLocation(scene_shader, name); };
        receiver = scene_loc("domiroLocalShadowReceiver");
        origin_view = scene_loc("domiroLocalOriginView[0]");
        receiver_params = scene_loc("domiroLocalParams[0]");
        axes = scene_loc("domiroLocalAxes[0]");
        view_to_world = scene_loc("domiroLocalViewToWorld[0]");
        gl.UseProgram(shader);
        gl.Uniform1i(loc("casterBaseMap"), 0);
        gl.Uniform1i(loc("godotShadowPass"), 1);
        set_spatial_sampler_units(gl, shader);
        gl.UseProgram(scene_shader);
        gl.GenBuffers(1, &buffer);
        gl.GenFramebuffers(1, &target);
        glGenTextures(1, &depth);
    }

    void set_receiver(const Gl& gl, bool receives) const { gl.Uniform1i(receiver, receives); }

    void resize_atlas(const Gl& gl, int width, int height, RenderSessionStats& stats) {
        if (width == atlas_width && height == atlas_height) return;
        atlas_width = atlas_height = 0;
        gl.ActiveTexture(texture0 + texture_unit);
        glBindTexture(GL_TEXTURE_2D, depth);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_to_edge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_to_edge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, compare_mode, GL_NONE);
        glTexImage2D(GL_TEXTURE_2D, 0, depth32f, width, height, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        gl.FramebufferTexture2D(framebuffer, depth_attachment, GL_TEXTURE_2D, depth, 0);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
        check_error("could not allocate OpenGL local shadow atlas");
        if (gl.CheckFramebufferStatus(framebuffer) != complete)
            throw std::runtime_error("OpenGL local shadow framebuffer is incomplete");
        atlas_width = width;
        atlas_height = height;
        ++stats.framebuffer_reallocations;
    }

    void render(const Gl& gl, SceneDraw& draw, const RenderScene& scene, const CameraView& view,
                const local_shadow::Plan& plan, scene_effects::ShadowPositions positions, TextureFilter filter,
                RenderSessionStats& stats, GLuint scene_framebuffer) {
        caster_runs.clear();
        stream.resize(draw.vertices.size());
        for (const auto& run : draw.runs) {
            local_shadow::caster_spans(scene, draw.camera_texture_capture, run.first, run.count,
                [&](std::size_t first, std::size_t count) {
                    caster_runs.push_back({run.material, first, count});
                    for (auto i = first; i < first + count; ++i)
                        for (std::size_t c = 0; c < 3; ++c)
                            stream[3 * i + c] = positions.point(scene, i, c, true);
                });
        }
        gl.BindVertexArray(draw.vao);
        gl.BindBuffer(array_buffer, buffer);
        const auto bytes = stream.size() * sizeof(Vec3);
        if (bytes > capacity) {
            gl.BufferData(array_buffer, static_cast<std::ptrdiff_t>(bytes), stream.data(), dynamic_draw);
            check_error("could not allocate OpenGL local shadow vertex buffer");
            capacity = bytes;
            ++stats.vertex_buffer_reallocations;
        } else {
            gl.BufferSubData(array_buffer, 0, static_cast<std::ptrdiff_t>(bytes), stream.data());
        }
        gl.VertexAttribPointer(attribute, 3, GL_FLOAT, GL_FALSE, sizeof(Vec3), nullptr);

        // The caller already set the main viewport, reverse-Z depth state and
        // both framebuffer bindings. Restore these before its first color draw.
        const auto viewport = view.viewport();
        const auto restore = [&] {
            if (draw.ink_attribute_enabled) {
                gl.BindBuffer(array_buffer, draw.ink_buffer);
                gl.VertexAttribPointer(attribute, 4, GL_FLOAT, GL_FALSE, sizeof(interior_ink::InkVertex), nullptr);
            } else gl.DisableVertexAttribArray(attribute);
            gl.BindFramebuffer(framebuffer, scene_framebuffer);
            glViewport(0, 0, viewport.width, viewport.height);
            gl.UseProgram(scene_shader);
            gl.ActiveTexture(texture0);
        };
        gl.EnableVertexAttribArray(attribute);
        gl.BindFramebuffer(framebuffer, target);
        try {
            resize_atlas(gl, plan.width(), plan.height(), stats);
            glClear(GL_DEPTH_BUFFER_BIT);
            gl.UseProgram(shader);
            set_authored_camera(gl, authored_camera, draw.projection);
            set_authored_frame(gl, authored_frame, viewport, scene.shader_time);
            set_authored_camera_layers(gl, authored_camera_layers, view.cull_mask());
            ShaderFaceCull culling;
            SpatialSamplerUnits authored_samplers{gl};
            auto current_material = scene.materials.size();
            const auto upload = [&](GLint location, const auto& rows) {
                gl.Uniform4fv(location, static_cast<GLsizei>(rows.size()), rows.front().data());
            };
            for (std::size_t i = 0; i < plan.faces.size(); ++i) {
                const auto& face = plan.faces[i];
                glViewport(plan.tile_x(i), plan.tile_y(i), local_shadow::tile_size, local_shadow::tile_size);
                gl.Uniform4fv(origin, 1, plan.settings.origin_world[face.slot].data());
                gl.Uniform4fv(params, 1, plan.settings.params[face.slot].data());
                const std::array<local_shadow::Float4, 3> packed_basis{
                    local_shadow::pack(face.basis[0]), local_shadow::pack(face.basis[1]), local_shadow::pack(face.basis[2])};
                upload(basis, packed_basis);
                for (const auto& run : caster_runs) {
                    const auto& material = scene.materials[run.material];
                    const auto* coverage = material.shader && material.shader->code->uses_discard ? &*material.shader : nullptr;
                    const bool textured_mask = material.alpha_cutoff && material.base_texture >= 0;
                    if (run.material != current_material) {
                        current_material = run.material;
                        culling.material(material);
                        // A vertex program can move UVs even for a stock MASK.
                        const auto* values = textured_mask && material.shader ? &*material.shader : coverage;
                        bind_shader_values(gl, draw.libraries, values, scene.shader_globals,
                                           coverage ? godot_shader_id : -1, godot_values);
                        if (!coverage) gl.Uniform1i(godot_shader_id, 0);
                        else authored_samplers.bind(scene, *coverage, filter, draw.base_textures,
                                                    draw.bake_textures, draw.base_samplers, stats);
                        const GLfloat mask[]{material.alpha_cutoff.value_or(-1.f), material.base_color[3],
                            float(material.vertex_color_as_albedo), 0};
                        gl.Uniform4fv(caster_mask, 1, mask);
                        gl.Uniform1i(caster_has_base, textured_mask);
                        if (textured_mask) {
                            gl.ActiveTexture(texture0);
                            const auto mips = material.base_sampler ? uses_mipmaps(material.base_sampler->min_filter)
                                                                   : filter == TextureFilter::LinearMipmap;
                            bind_scene_texture(gl, scene, material.base_texture, true, filter, mips, draw.base_textures, stats);
                            draw.bind_base_sampler(gl, draw.base_samplers.get(gl, material.base_sampler, stats));
                        }
                    }
                    if (coverage || textured_mask) {
                        bind_shader_model(gl, scene, draw.libraries, run.first, godot_vertex_id,
                                          godot_model, godot_values, false);
                    } else {
                        gl.Uniform1i(godot_vertex_id, 0);
                    }
                    glDrawArrays(GL_TRIANGLES, static_cast<GLint>(run.first * 3), static_cast<GLsizei>(run.count * 3));
                }
            }
            check_error("OpenGL local shadow depth pass failed");
        } catch (...) {
            restore();
            throw;
        }
        restore();
        gl.ActiveTexture(texture0 + texture_unit);
        glBindTexture(GL_TEXTURE_2D, depth);
        gl.ActiveTexture(texture0);
        const auto upload = [&](GLint location, const auto& rows) {
            gl.Uniform4fv(location, static_cast<GLsizei>(rows.size()), rows.front().data());
        };
        upload(origin_view, plan.settings.origin_view);
        upload(receiver_params, plan.settings.params);
        upload(axes, plan.settings.axes);
        upload(view_to_world, plan.settings.view_to_world);
    }
};

} // namespace local_shadow_gl
