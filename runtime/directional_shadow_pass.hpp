// SPDX-License-Identifier: MIT
#pragma once

// Private to gpu.cpp. Include after SceneDraw and the scene texture helpers;
// the shadow pass shares their VAO, textures and authored sampler cache.
namespace directional_shadow {

constexpr GLuint attribute = 5;
constexpr GLint texture_unit = 2;
constexpr GLint raw_texture_unit = 8;
constexpr GLenum draw_framebuffer = 0x8CA9, draw_framebuffer_binding = 0x8CA6;
constexpr GLenum read_framebuffer = 0x8CA8, read_framebuffer_binding = 0x8CAA;
constexpr GLenum compare_mode = 0x884C, compare_func = 0x884D, compare_ref_to_texture = 0x884E;
using scene_effects::Clip;
using scene_effects::LightFit;
using scene_effects::map_size;

// Draw on the already-uploaded scene VAO, before any of its camera draw runs.
struct Pass {
    GLuint buffer = 0, target = 0, depth = 0, depth_shader;
    GLuint raw_sampler = 0;
    const GLuint scene_shader;
    void (APIENTRY* const disable_attribute)(GLuint);
    GLint caster_mask, caster_has_base, receiver_light;
    GLint depth_span;
    GLint godot_shader_id, godot_vertex_id, godot_model, authored_camera;
    GLint authored_frame;
    ShaderValueLocations godot_values;
    std::vector<Clip> stream;
    GLuint caster_buffer = 0;
    std::vector<Clip> caster_stream;
    std::size_t caster_capacity = 0;
    std::size_t capacity = 0;

    Pass(const Gl& gl, GLuint shader, GLuint vao, const ShaderLibraries& libraries, RenderSessionStats& stats)
        : scene_shader(shader),
          disable_attribute(gl_proc<decltype(disable_attribute)>(gl.context, "glDisableVertexAttribArray")) {
        std::string fragment = "#version 330 core\n";
        fragment += mask_cutout_glsl;
        fragment += linked_shader_libraries(libraries, ShaderFragmentPass::shadow);
        fragment += detail::directional_shadow_depth_body;
        std::string vertex = "#version 330 core\n";
        if (std::any_of(libraries.begin(), libraries.end(),
                [](const auto& code) { return code->uses_discard && code->uses_vertex; }))
            vertex += linked_vertex_libraries(libraries);
        else vertex += mesh_color_input;
        vertex += detail::directional_shadow_depth_vertex;
        depth_shader = program(gl, vertex, fragment);
        ++stats.program_links;
        caster_mask = gl.GetUniformLocation(depth_shader, "casterMask");
        caster_has_base = gl.GetUniformLocation(depth_shader, "casterHasBase");
        gl.UseProgram(depth_shader);
        gl.Uniform1i(gl.GetUniformLocation(depth_shader, "casterBaseMap"), 0);
        gl.Uniform1i(gl.GetUniformLocation(depth_shader, "godotShadowPass"), 1);
        set_spatial_sampler_units(gl, depth_shader);
        godot_shader_id = gl.GetUniformLocation(depth_shader, "godotShaderId");
        godot_vertex_id = gl.GetUniformLocation(depth_shader, "godotVertexId");
        godot_model = gl.GetUniformLocation(depth_shader, "godotModel[0]");
        godot_values = shader_value_locations(gl, depth_shader);
        authored_camera = gl.GetUniformLocation(depth_shader, "authoredCamera[0]");
        authored_frame = gl.GetUniformLocation(depth_shader, "godotFrame");
        receiver_light = gl.GetUniformLocation(scene_shader, "directionalShadowLight");
        depth_span = gl.GetUniformLocation(scene_shader, "shadowDepthSpan");
        gl.UseProgram(scene_shader);
        gl.Uniform1i(gl.GetUniformLocation(scene_shader, "directionalShadowMap"), texture_unit);
        gl.Uniform1i(gl.GetUniformLocation(scene_shader, "directionalShadowRaw"), raw_texture_unit);
        gl.Uniform1i(receiver_light, -1);

        gl.GenBuffers(1, &buffer);
        gl.BindVertexArray(vao);
        gl.BindBuffer(array_buffer, buffer);
        gl.VertexAttribPointer(attribute, 4, GL_FLOAT, GL_FALSE, sizeof(Clip), nullptr);
        // Enable only after a stream exists; draws without casters need not upload anything.
    }

    void allocate(const Gl& gl, RenderSessionStats& stats) {
        if (target) return;
        if (depth_span>=0) {
            gl.GenSamplers(1,&raw_sampler);
            gl.SamplerParameteri(raw_sampler,GL_TEXTURE_WRAP_S,clamp_to_edge);
            gl.SamplerParameteri(raw_sampler,GL_TEXTURE_WRAP_T,clamp_to_edge);
            gl.SamplerParameteri(raw_sampler,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            gl.SamplerParameteri(raw_sampler,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            gl.SamplerParameteri(raw_sampler,compare_mode,GL_NONE);
            gl.BindSampler(raw_texture_unit,raw_sampler);
        }
        gl.GenFramebuffers(1, &target);
        glGenTextures(1, &depth);
        gl.ActiveTexture(texture0 + texture_unit);
        glBindTexture(GL_TEXTURE_2D, depth);
        glTexImage2D(GL_TEXTURE_2D, 0, depth32f, map_size, map_size, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_to_edge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_to_edge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, compare_mode, compare_ref_to_texture);
        glTexParameteri(GL_TEXTURE_2D, compare_func, GL_GEQUAL);
        GLint old_draw=0, old_read=0;
        glGetIntegerv(draw_framebuffer_binding,&old_draw);
        glGetIntegerv(read_framebuffer_binding,&old_read);
        gl.BindFramebuffer(framebuffer, target);
        gl.FramebufferTexture2D(framebuffer, depth_attachment, GL_TEXTURE_2D, depth, 0);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
        const auto status=gl.CheckFramebufferStatus(framebuffer);
        gl.BindFramebuffer(draw_framebuffer,static_cast<GLuint>(old_draw));
        gl.BindFramebuffer(read_framebuffer,static_cast<GLuint>(old_read));
        check_error("could not allocate directional shadow map");
        if (status != complete) throw std::runtime_error("OpenGL directional shadow framebuffer is incomplete");
        ++stats.framebuffer_reallocations;
    }

    void render(const Gl& gl, SceneDraw& draw, const RenderScene& scene, const CameraView& view,
                TextureFilter filter, RenderSessionStats& stats, scene_effects::ShadowPositions positions) {
        const auto viewport=view.viewport();
        const int index = scene_effects::shadow_light(scene);
        if (index < 0 || !scene_effects::shadow_receiver_present(scene,view,draw.camera_texture_capture)) {
            disable_attribute(attribute);
            gl.Uniform1i(receiver_light, -1);
            return;
        }
        const LightFit fit(scene,scene_effects::light_at(scene,index).direction,positions,draw.camera_texture_capture);
        if (fit.inv_half[0] == 0) {
            disable_attribute(attribute);
            gl.Uniform1i(receiver_light, -1);
            return;
        }
        allocate(gl,stats);
        const bool separate_caster_stream = !positions.caster.empty();
        stream.clear();
        stream.reserve(scene.triangles.size() * 3);
        if (separate_caster_stream) {
            caster_stream.clear();
            caster_stream.reserve(scene.triangles.size() * 3);
        }
        for (std::size_t tri=0;tri<scene.triangles.size();++tri) {
            const auto& triangle=scene.triangles[tri];
            const bool receives=scene_effects::receives_shadow(scene,triangle,draw.camera_texture_capture);
            const bool casts=scene_effects::casts_shadow(scene,triangle,draw.camera_texture_capture);
            for (std::size_t corner=0;corner<3;++corner) {
                stream.push_back(receives || (casts && !separate_caster_stream)
                    ? fit.clip(positions.point(scene,tri,corner,false),receives) : Clip{});
                if (separate_caster_stream)
                    caster_stream.push_back(casts ? fit.clip(positions.point(scene,tri,corner,true),false) : Clip{});
            }
        }
        const auto upload = [&](GLuint name, const auto& values, std::size_t& allocated) {
            gl.BindBuffer(array_buffer, name);
            const auto bytes = values.size() * sizeof(Clip);
            if (bytes > allocated) {
                gl.BufferData(array_buffer, static_cast<std::ptrdiff_t>(bytes), values.data(), dynamic_draw);
                check_error("could not allocate directional shadow vertex buffer");
                allocated = bytes;
                ++stats.vertex_buffer_reallocations;
            } else {
                gl.BufferSubData(array_buffer, 0, static_cast<std::ptrdiff_t>(bytes), values.data());
            }
        };
        upload(buffer, stream, capacity);
        gl.EnableVertexAttribArray(attribute);
        if (separate_caster_stream) {
            if (!caster_buffer) gl.GenBuffers(1, &caster_buffer);
            upload(caster_buffer, caster_stream, caster_capacity);
            gl.VertexAttribPointer(attribute, 4, GL_FLOAT, GL_FALSE, sizeof(Clip), nullptr);
        }

        GLint main_target = 0;
        glGetIntegerv(draw_framebuffer_binding, &main_target);
        const auto restore = [&] {
            if (separate_caster_stream) {
                gl.BindBuffer(array_buffer, buffer);
                gl.VertexAttribPointer(attribute, 4, GL_FLOAT, GL_FALSE, sizeof(Clip), nullptr);
            }
            glDisable(GL_POLYGON_OFFSET_FILL);
            gl.BindFramebuffer(draw_framebuffer, static_cast<GLuint>(main_target));
            glViewport(0, 0, viewport.width, viewport.height);
            gl.UseProgram(scene_shader);
        };
        gl.BindFramebuffer(draw_framebuffer, target); // Leave main read framebuffer untouched.
        glViewport(0, 0, map_size, map_size);
        glClear(GL_DEPTH_BUFFER_BIT);
        glEnable(GL_POLYGON_OFFSET_FILL);
        // Offset away from the light by two slopes (covers the PCF footprint)
        // plus a small constant. Keep two-sided casters, including thin cards.
        glPolygonOffset(-2.0f, -4.0f);
        gl.UseProgram(depth_shader);
        try {
            set_authored_camera(gl, authored_camera, draw.projection);
            set_authored_frame(gl,authored_frame,{map_size,map_size},scene.shader_time);
            ShaderFaceCull culling;
            SpatialSamplerUnits authored_samplers{gl};
            for (const auto& run : draw.runs) {
                const auto& material = scene.materials[run.material];
                if (!material.blend && !(draw.camera_texture_capture && samples_camera_texture(scene,material))) {
                    culling.material(material);
                    const auto* coverage = material.shader && material.shader->code->uses_discard
                        ? &*material.shader : nullptr;
                    bind_shader_values(gl, draw.libraries, coverage, scene.shader_globals, godot_shader_id, godot_values);
                    if (coverage) {
                        authored_samplers.bind(scene, *coverage, filter, draw.base_textures,
                                               draw.bake_textures, draw.base_samplers, stats);
                        bind_shader_model(gl, scene, draw.libraries, run.first, godot_vertex_id,
                                          godot_model, godot_values, false);
                    } else if (godot_vertex_id >= 0) {
                        gl.Uniform1i(godot_vertex_id, 0);
                    }
                    const GLfloat mask[]{material.alpha_cutoff.value_or(-1.0f), material.base_color[3],
                        float(material.vertex_color_as_albedo), 0};
                    gl.Uniform4fv(caster_mask, 1, mask);
                    const bool textured_mask = material.alpha_cutoff && material.base_texture >= 0;
                    gl.Uniform1i(caster_has_base, textured_mask);
                    if (textured_mask) {
                        gl.ActiveTexture(texture0);
                        const auto mips = material.base_sampler ? uses_mipmaps(material.base_sampler->min_filter)
                                                               : filter == TextureFilter::LinearMipmap;
                        bind_scene_texture(gl, scene, material.base_texture, true, filter, mips, draw.base_textures, stats);
                        draw.bind_base_sampler(gl, draw.base_samplers.get(gl, material.base_sampler, stats));
                    }
                    scene_effects::directional_caster_spans(scene,run.first,run.count,draw.camera_texture_capture,
                        [&](auto first,auto count) { glDrawArrays(GL_TRIANGLES,static_cast<GLint>(first*3),static_cast<GLsizei>(count*3)); });
                }
            }
            check_error("OpenGL directional shadow depth pass failed");
        } catch (...) {
            restore();
            throw;
        }
        restore();
        gl.ActiveTexture(texture0 + texture_unit);
        glBindTexture(GL_TEXTURE_2D, depth);
        if (depth_span>=0) {
            gl.ActiveTexture(texture0 + raw_texture_unit);
            glBindTexture(GL_TEXTURE_2D,depth);
            const GLfloat span[]{float(2.0/fit.inv_half[2]),0,0,0};
            gl.Uniform4fv(depth_span,1,span);
        }
        gl.Uniform1i(receiver_light, index);
    }
};

} // namespace directional_shadow
