// SPDX-License-Identifier: MIT
// Included inside gpu.cpp. The scene and standalone renderer each keep one
// pass in their own context. Only the standalone renderer owns a CPU backdrop.
struct GlCanvasPass {
    explicit GlCanvasPass(const Gl& api) : gl(&api) {
        const auto& context=gl->context;
        get_block=gl_proc<decltype(get_block)>(context,"glGetUniformBlockIndex");
        bind_block=gl_proc<decltype(bind_block)>(context,"glUniformBlockBinding");
        bind_base=gl_proc<decltype(bind_base)>(context,"glBindBufferBase");
        gl->GenVertexArrays(1,&vao);
        gl->BindVertexArray(vao);
        gl->GenBuffers(1,&quad);
        gl->BindBuffer(element_buffer,quad);
        gl->BufferData(element_buffer,sizeof(canvas_gpu::quad_indices),canvas_gpu::quad_indices,0x88E4 /* GL_STATIC_DRAW */);
        gl->GenBuffers(1,&ubo);
        gl->BindBuffer(uniform_buffer,ubo);
        gl->BufferData(uniform_buffer,sizeof(canvas_gpu::Uniforms),nullptr,dynamic_draw);
        gl->ActiveTexture(texture0);
        const Pixel white_pixel{255,255,255,255};
        white=upload(1,1,&white_pixel);
        const Pixel normal_pixel{255,128,128,255};
        flat_normal=upload(1,1,&normal_pixel);
        check_error("initialize OpenGL canvas draw");
    }

    Frame standalone(const CanvasDrawList& list,RenderReadbackObserver observer) {
        canvas_gpu::validate(list,owner);
        const auto screen=canvas_gpu::screen_packet(list);
        const auto r=list.region;
        if (r.width!=width || r.height!=height) {
            width=height=0;
            setup_single_target(*gl,r.width,r.height,rgba8,target,false);
            width=r.width; height=r.height;
        } else gl->BindFramebuffer(framebuffer,target.framebuffer);
        trim(list);
        begin();
        if (list.backdrop) load_backdrop(*list.backdrop,list.attachment_rgba);
        else {
            glClearColor(0,0,0,0);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        draw_items(list,screen,target.framebuffer);
        return read_frame(height,{0,0,width,height},observer);
    }

    void compose(const ViewportLayers& layers,int w,int h,GLuint output) {
        const CanvasDrawList post{w,h,{0,0,w,h},layers.time,layers.post};
        const CanvasDrawList hud{w,h,{0,0,w,h},layers.time,layers.hud};
        canvas_gpu::validate(post,owner);
        canvas_gpu::validate(hud,owner);
        const auto effect=canvas_gpu::screen_packet(post,true);
        const auto ui=canvas_gpu::screen_packet(hud,true);
        trim(hud);
        if (!effect.visible && !ui.visible) return;
        width=w; height=h;
        begin();
        // The display pass has already encoded straight RGB. Canvas sampling
        // and destination blending both operate on those bytes, not linear RGB.
        if (effect.visible) draw_items(post,effect,output);
        if (!ui.visible) return;
        if (ui.raw) {
            draw_items(hud,ui,output);
            return;
        }
        // Keep the exact straight backdrop to recover untouched RGB even at
        // low alpha. No scene pixels leave GL between resolve and read_frame.
        prepare_mix();
        glBindTexture(GL_TEXTURE_2D,original);
        glCopyTexSubImage2D(GL_TEXTURE_2D,0,0,0,0,0,w,h);
        gl->BindFramebuffer(framebuffer,mix_fbo);
        if (ui.reads) combine(Premultiply);
        else {
            glClearColor(0,0,0,0);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        draw_items(hud,ui,mix_fbo);
        gl->BindFramebuffer(framebuffer,output);
        combine(ui.reads?RestoreStraight:Over);
        check_error("composite OpenGL viewport canvas");
    }

private:
    void begin() {
        glViewport(0,0,width,height);
        glDisable(GL_DITHER);
        glDisable(framebuffer_srgb);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        gl->BindVertexArray(vao);
        bind_base(uniform_buffer,0,ubo);
    }
    void trim(const CanvasDrawList& list) {
        if (textures.size()>canvas_gpu::retained_textures) {
            for (const auto& entry:textures) glDeleteTextures(1,&entry.second.id);
            textures.clear();
        }
        for (auto it=dynamic_textures.begin();it!=dynamic_textures.end();) {
            if (canvas_gpu::uses_frame_slot(list,it->first)) { ++it; continue; }
            glDeleteTextures(1,&it->second.id);
            it=dynamic_textures.erase(it);
        }
    }
    void draw_items(const CanvasDrawList& list,canvas_gpu::ScreenPacket screen,GLuint destination) {
        // Scene draws (and mask picking) may immediately reuse these units.
        struct Reset {
            const Gl& gl;
            bool reads;
            ~Reset() {
                glDisable(GL_SCISSOR_TEST);
                glDisable(GL_BLEND);
                gl.BlendEquation(0x8006 /* GL_FUNC_ADD */);
                if (reads) for (GLuint i=0;i<canvas_gpu::max_screen_samplers;++i)
                    gl.BindSampler(first_screen_unit+i,0);
                gl.ActiveTexture(texture0);
            }
        } reset{*gl,screen.reads};
        const auto r=list.region;
        glEnable(GL_SCISSOR_TEST);
        GLuint screen_texture=0;
        for (const auto& item:list.items) {
            const auto c=canvas_gpu::crop(list,item);
            if (!c.width || !c.height) continue;
            if (item.program && item.program->reads_screen()) {
                if (!screen_texture) {
                    if (!snapshot) snapshot.emplace(*gl);
                    screen_texture=snapshot->capture(destination,width,height,false,true,screen.mips);
                }
                const auto& policies=item.program->code->canvas_screen_samplers;
                for (std::size_t i=0;i<policies.size();++i) {
                    const auto unit=first_screen_unit+static_cast<GLuint>(i);
                    gl->ActiveTexture(texture0+unit);
                    glBindTexture(GL_TEXTURE_2D,screen_texture);
                    gl->BindSampler(unit,screen_samplers.get(*gl,spatial_sampler_state(policies[i]),sampler_stats));
                }
            }
            gl->ActiveTexture(texture0);
            const auto tex=item.frame?dynamic_texture(item):texture(item.texture);
            const auto lights=canvas_gpu::select_lights(item);
            const auto data=canvas_gpu::uniforms(list,item,lights);
            for (unsigned i=0;i<lights.count;++i) {
                gl->ActiveTexture(texture0+1+i);
                glBindTexture(GL_TEXTURE_2D,texture(lights.lights[i]->cookie));
            }
            if (item.program->indexed_quad) {
                gl->ActiveTexture(texture0+normal_unit);
                glBindTexture(GL_TEXTURE_2D,item.normal_texture?texture(item.normal_texture):flat_normal);
                gl->ActiveTexture(texture0+specular_unit);
                glBindTexture(GL_TEXTURE_2D,texture(item.specular_texture));
            }
            gl->ActiveTexture(texture0);
            gl->UseProgram(shader(item.program));
            gl->BufferSubData(uniform_buffer,0,sizeof(data),&data);
            glScissor(c.x-r.x,height-(c.y-r.y+c.height),c.width,c.height);
            glBindTexture(GL_TEXTURE_2D,tex);
            use_blend(item.program->blend);
            if (item.program->indexed_quad) glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,nullptr);
            else glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        }
        check_error("draw authored OpenGL canvas quads");
    }

    enum MixOp { Premultiply, RestoreStraight, Over };
    void prepare_mix() {
        gl->ActiveTexture(texture0);
        if (!mix_shader) {
            // Match premultiply, canvas_restore_straight and canvas_over at
            // RGBA8 precision, including their intermediate rounding steps.
            constexpr std::string_view fragment=R"GLSL(#version 330 core
uniform sampler2D backdrop;
uniform sampler2D canvas;
uniform int operation;
layout(location=0) out vec4 color;
ivec4 composite(ivec2 p) {
    ivec4 base=ivec4(texelFetch(backdrop,p,0)*255.0+0.5);
    ivec4 stored=ivec4((base.rgb*base.a+127)/255,base.a);
    if (operation==0) return stored;
    ivec4 layer=ivec4(texelFetch(canvas,p,0)*255.0+0.5);
    if (layer.a==255) return layer;
    if (operation==1) {
        if (layer==stored) return base;
        if (layer.a==0) return ivec4(0);
        return ivec4((layer.rgb*255+layer.a/2)/layer.a,layer.a);
    }
    if (layer.a==0) return base;
    int remainder=255-layer.a;
    int alpha=layer.a+(base.a*remainder+127)/255;
    ivec3 rgb=layer.rgb*255+(base.rgb*base.a*remainder+127)/255;
    return ivec4((rgb+alpha/2)/alpha,alpha);
}
void main() { color=vec4(composite(ivec2(gl_FragCoord.xy)))/255.0; }
)GLSL";
            mix_shader=program(*gl,resolve_vertex,fragment);
            gl->UseProgram(mix_shader);
            gl->Uniform1i(gl->GetUniformLocation(mix_shader,"backdrop"),0);
            gl->Uniform1i(gl->GetUniformLocation(mix_shader,"canvas"),1);
            operation=gl->GetUniformLocation(mix_shader,"operation");
        }
        if (mix_width==width && mix_height==height) return;
        mix_width=mix_height=0;
        for (auto* texture_id:{&original,&mix_texture}) {
            if (!*texture_id) *texture_id=upload(width,height,nullptr);
            else {
                glBindTexture(GL_TEXTURE_2D,*texture_id);
                glTexImage2D(GL_TEXTURE_2D,0,rgba8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
            }
        }
        // Leave the display read framebuffer bound for the GPU copy.
        constexpr GLenum draw_target=0x8CA9;
        if (!mix_fbo) gl->GenFramebuffers(1,&mix_fbo);
        gl->BindFramebuffer(draw_target,mix_fbo);
        gl->FramebufferTexture2D(draw_target,color_attachment,GL_TEXTURE_2D,mix_texture,0);
        check_error("allocate OpenGL viewport canvas");
        if (gl->CheckFramebufferStatus(draw_target)!=complete)
            throw std::runtime_error("OpenGL viewport canvas framebuffer is incomplete");
        mix_width=width; mix_height=height;
    }
    void combine(MixOp mode) {
        gl->UseProgram(mix_shader);
        gl->Uniform1i(operation,mode);
        gl->ActiveTexture(texture0+1);
        glBindTexture(GL_TEXTURE_2D,mode==Premultiply?white:mix_texture);
        gl->ActiveTexture(texture0);
        glBindTexture(GL_TEXTURE_2D,original);
        glDrawArrays(GL_TRIANGLES,0,3);
    }

    void use_blend(CanvasBlend mode) {
        if (mode==CanvasBlend::Disabled) { glDisable(GL_BLEND); return; }
        glEnable(GL_BLEND);
        constexpr GLenum add=0x8006, reverse_subtract=0x800B;
        gl->BlendEquation(mode==CanvasBlend::Sub?reverse_subtract:add);
        switch(mode) {
        case CanvasBlend::Add: case CanvasBlend::Sub: gl->BlendFuncSeparate(GL_SRC_ALPHA,GL_ONE,GL_SRC_ALPHA,GL_ONE); break;
        case CanvasBlend::Mul: gl->BlendFuncSeparate(GL_DST_COLOR,GL_ZERO,GL_DST_ALPHA,GL_ZERO); break;
        default: glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA); break;
        }
    }
    void load_backdrop(const Frame& frame,bool attachment_rgba) {
        constexpr GLenum read_target=0x8CA8, draw_target=0x8CA9;
        const auto* pixels=frame.pixels.data();
        if (!attachment_rgba&&std::any_of(frame.pixels.begin(),frame.pixels.end(),[](Pixel p) {
            return p.a!=255 && (p.b || p.g || p.r);
        })) {
            backdrop_pixels.resize(frame.pixels.size());
            std::transform(frame.pixels.begin(),frame.pixels.end(),backdrop_pixels.begin(),premultiply);
            pixels=backdrop_pixels.data();
        }
        gl->ActiveTexture(texture0);
        if (!backdrop_texture) backdrop_texture=upload(width,height,pixels);
        else {
            glBindTexture(GL_TEXTURE_2D,backdrop_texture);
            if (backdrop_width!=width || backdrop_height!=height)
                glTexImage2D(GL_TEXTURE_2D,0,rgba8,width,height,0,bgra,GL_UNSIGNED_BYTE,pixels);
            else
                glTexSubImage2D(GL_TEXTURE_2D,0,0,0,width,height,bgra,GL_UNSIGNED_BYTE,pixels);
        }
        if (!backdrop_fbo) {
            gl->GenFramebuffers(1,&backdrop_fbo);
            gl->BindFramebuffer(read_target,backdrop_fbo);
            gl->FramebufferTexture2D(read_target,color_attachment,GL_TEXTURE_2D,backdrop_texture,0);
            glReadBuffer(color_attachment);
        } else gl->BindFramebuffer(read_target,backdrop_fbo);
        gl->BindFramebuffer(draw_target,target.framebuffer);
        if (gl->CheckFramebufferStatus(read_target)!=complete)
            throw std::runtime_error("OpenGL canvas backdrop framebuffer is incomplete");
        // Texture upload puts the top CPU row at GL row zero. Reverse the rows
        // into the render target, whose first authored row is at GL's top.
        gl->BlitFramebuffer(0,0,width,height,0,height,width,0,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        gl->BindFramebuffer(framebuffer,target.framebuffer);
        check_error("load OpenGL canvas backdrop");
        backdrop_width=width; backdrop_height=height;
    }
    GLuint upload(int w,int h,const void* p,GLenum channels=bgra) {
        GLuint id=0;
        glGenTextures(1,&id);
        glBindTexture(GL_TEXTURE_2D,id);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,clamp_to_edge);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,clamp_to_edge);
        glTexImage2D(GL_TEXTURE_2D,0,rgba8,w,h,0,channels,GL_UNSIGNED_BYTE,p);
        try { check_error("upload OpenGL canvas texture"); }
        catch (...) { glDeleteTextures(1,&id); throw; }
        return id;
    }
    GLuint texture(const std::shared_ptr<const Frame>& frame) {
        if (!frame) return white;
        if (const auto it=textures.find(frame.get());it!=textures.end()) return it->second.id;
        canvas_gpu::validate_texture(*frame);
        const auto it=textures.emplace(frame.get(),Texture{frame,0}).first;
        try { it->second.id=upload(frame->width,frame->height,frame->pixels.data()); }
        catch (...) { textures.erase(it); throw; }
        return it->second.id;
    }
    GLuint dynamic_texture(const CanvasItemDraw& item) {
        const auto& frame=item.frame;
        auto& cached=dynamic_textures.try_emplace(item.frame_slot).first->second;
        if (cached.frame==frame) return cached.id;
        canvas_gpu::validate_texture(*frame);
        const auto w=static_cast<GLsizei>(frame->width), h=static_cast<GLsizei>(frame->height);
        if (cached.frame&&cached.frame->width==frame->width&&cached.frame->height==frame->height) {
            glBindTexture(GL_TEXTURE_2D,cached.id);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,frame->rgba8.data());
            check_error("refresh OpenGL canvas texture");
        } else {
            const auto replacement=upload(w,h,frame->rgba8.data(),GL_RGBA);
            if (cached.id) glDeleteTextures(1,&cached.id);
            cached.id=replacement;
        }
        cached.frame=frame;
        return cached.id;
    }
    GLuint shader(const std::shared_ptr<const CanvasProgram>& source) {
        if (const auto it=programs.find(source.get());it!=programs.end()) return it->second.id;
        const auto* vertex=source&&source->code?source->code->find_stage(ShaderBackend::Gl,"vertex"):nullptr;
        const auto* fragment=source&&source->code?source->code->find_stage(ShaderBackend::Gl,"fragment"):nullptr;
        if (!vertex||!fragment) throw std::invalid_argument("canvas_item package lacks OpenGL shader stages; rebuild it");
        const auto it=programs.emplace(source.get(),Program{source,0}).first;
        auto& id=it->second.id;
        try {
            id=program(*gl,vertex->glsl,fragment->glsl);
            const auto block=get_block(id,"CanvasUniforms");
            if (block==~GLuint{}) throw std::runtime_error("OpenGL canvas program has no CanvasUniforms block");
            bind_block(id,block,0);
            gl->UseProgram(id);
            gl->Uniform1i(gl->GetUniformLocation(id,"domiro_texture"),0);
            gl->Uniform1i(gl->GetUniformLocation(id,"domiro_normal_texture"),normal_unit);
            gl->Uniform1i(gl->GetUniformLocation(id,"domiro_specular_texture"),specular_unit);
            if (source->receives_lights) for (unsigned i=0;i<max_canvas_lights;++i) {
                const auto name="canvas_cookies["+std::to_string(i)+"]";
                gl->Uniform1i(gl->GetUniformLocation(id,name.c_str()),1+static_cast<GLint>(i));
            }
            for (std::size_t i=0;i<source->code->canvas_screen_samplers.size();++i) {
                const auto name="domiroScreen"+std::to_string(i);
                gl->Uniform1i(gl->GetUniformLocation(id,name.c_str()),static_cast<GLint>(first_screen_unit+i));
            }
            check_error("bind OpenGL canvas uniforms");
        } catch (...) {
            if (id) gl->DeleteProgram(id);
            programs.erase(it);
            throw;
        }
        return id;
    }

    // All objects live as long as the containing context.
    static constexpr GLenum uniform_buffer=0x8A11, element_buffer=0x8893;
    static constexpr GLuint first_screen_unit=1+max_canvas_lights;
    static constexpr GLuint normal_unit=first_screen_unit+canvas_gpu::max_screen_samplers, specular_unit=normal_unit+1;
    const std::thread::id owner=std::this_thread::get_id();
    const Gl* const gl;
    GLuint (APIENTRY* get_block)(GLuint,const char*)=nullptr;
    void (APIENTRY* bind_block)(GLuint,GLuint,GLuint)=nullptr;
    void (APIENTRY* bind_base)(GLenum,GLuint,GLuint)=nullptr;
    DrawTarget target;
    GLuint original=0,mix_texture=0,mix_fbo=0,mix_shader=0;
    GLint operation=-1;
    int mix_width=0,mix_height=0;
    std::optional<GlScreenSnapshot> snapshot;
    SamplerCache screen_samplers;
    RenderSessionStats sampler_stats{};
    GLuint backdrop_texture=0,backdrop_fbo=0;
    int backdrop_width=0,backdrop_height=0;
    std::vector<Pixel> backdrop_pixels;
    GLuint vao=0,quad=0,ubo=0,white=0,flat_normal=0;
    int width=0,height=0;
    struct Texture { std::shared_ptr<const Frame> frame; GLuint id; };
    struct DynamicTexture { std::shared_ptr<const CanvasRgbaFrame> frame; GLuint id=0; };
    struct Program { std::shared_ptr<const CanvasProgram> source; GLuint id; };
    std::unordered_map<const Frame*,Texture> textures;
    std::unordered_map<std::string,DynamicTexture> dynamic_textures;
    std::unordered_map<const CanvasProgram*,Program> programs;
};

struct GlViewportCanvas {
    explicit GlViewportCanvas(const RenderOptions& options)
        : layers(options.camera_texture_capture?nullptr:options.viewport_layers) {}
    bool active() const { return layers && (!layers->post.empty() || !layers->hud.empty()); }
    void compose(const Gl& gl,int width,int height,GLuint output) {
        if (!active()) return;
        if (!pass) pass.emplace(gl);
        pass->compose(*layers,width,height,output);
    }
private:
    const ViewportLayers* layers;
    std::optional<GlCanvasPass> pass;
};

struct GlCanvas final : canvas_gpu::Backend {
    explicit GlCanvas(const RenderOptions& options) : observer(options.readback_observer) {
        const GlContext::Current current(context);
        require_gl_device(device(context),options.allow_software);
        gl.emplace(Gl{context});
        pass.emplace(*gl);
    }
    Frame draw(const CanvasDrawList& list) override {
        if (owner!=std::this_thread::get_id()) throw std::logic_error("canvas renderer must stay on its owning thread");
        const GlContext::Current current(context);
        return pass->standalone(list,observer);
    }
private:
    const std::thread::id owner=std::this_thread::get_id();
    const RenderReadbackObserver observer;
    GlContext context;
    std::optional<Gl> gl;
    std::optional<GlCanvasPass> pass;
};
