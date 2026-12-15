// SPDX-License-Identifier: MIT
// Included in gpu.cpp's GL implementation namespace.
class GlMsaaOwners {
    const Gl& gl;
    int samples, width=0, height=0;
    GLuint source=0, program_id=0, vao=0;
    DrawTarget resolved;

    void detach(GLuint target) const {
        gl.BindFramebuffer(framebuffer,target);
        glDrawBuffer(color_attachment);
        gl.FramebufferTexture2D(framebuffer,color_attachment+1,texture_2d_ms,0,0);
    }
public:
    GlMsaaOwners(const Gl& api,int count):gl(api),samples(count) {}
    ~GlMsaaOwners() {
        if (source) glDeleteTextures(1,&source);
        if (program_id) gl.DeleteProgram(program_id);
        if (vao) gl.DeleteVertexArrays(1,&vao);
        if (resolved.framebuffer) gl.DeleteFramebuffers(1,&resolved.framebuffer);
        if (resolved.attachments[0]) gl.DeleteRenderbuffers(1,resolved.attachments);
    }
    GlMsaaOwners(const GlMsaaOwners&)=delete;
    void attach(GLuint target,int w,int h) {
        gl.BindFramebuffer(framebuffer,target);
        if (!source || w!=width || h!=height) {
            constexpr GLenum max_integer_samples=0x9110, rg32ui=0x823C;
            GLint limit=0;
            glGetIntegerv(max_integer_samples,&limit);
            if (samples>limit) throw std::runtime_error("OpenGL integer MSAA ownership format cannot use the requested sample count");
            if (!source) glGenTextures(1,&source);
            width=height=0;
            gl.ActiveTexture(texture0);
            glBindTexture(texture_2d_ms,source);
            gl.TexImage2DMultisample(texture_2d_ms,samples,rg32ui,w,h,GL_TRUE);
            GLint actual=0;
            glGetTexLevelParameteriv(texture_2d_ms,0,texture_samples,&actual);
            glBindTexture(texture_2d_ms,0);
            check_error("allocating OpenGL per-sample owners");
            if (actual!=samples) throw std::runtime_error("OpenGL per-sample owner count does not match color");
            width=w; height=h;
        }
        gl.FramebufferTexture2D(framebuffer,color_attachment+1,texture_2d_ms,source,0);
        constexpr GLenum buffers[]{color_attachment,color_attachment+1};
        gl.DrawBuffers(2,buffers);
        if (gl.CheckFramebufferStatus(framebuffer)!=complete) {
            detach(target);
            throw std::runtime_error("OpenGL per-sample color/ownership framebuffer is incomplete");
        }
        constexpr GLuint empty[4]{};
        gl.ClearBufferuiv(GL_COLOR,1,empty);
    }
    struct Draw {
        const GlMsaaOwners& pass;
        GLuint target;
        Draw(GlMsaaOwners& owners,GLuint fbo,int w,int h):pass(owners),target(fbo) { owners.attach(fbo,w,h); }
        ~Draw() { pass.detach(target); }
        Draw(const Draw&)=delete;
    };
    void read(std::vector<std::uint32_t>& owners,RenderSessionStats& stats) {
        if (!program_id) {
            static constexpr std::string_view fragment=R"GLSL(#version 330 core
uniform usampler2DMS ownerSamples;
uniform int sampleCount;
layout(location=0) out uint owner;
void main() {
    ivec2 pixel=ivec2(gl_FragCoord.xy);
    uint depth=0u;
    owner=0u;
    for (int sampleIndex=0;sampleIndex<sampleCount;++sampleIndex) {
        uvec2 candidate=texelFetch(ownerSamples,pixel,sampleIndex).rg;
        if (candidate.x!=0u && (owner==0u || candidate.y>depth)) {
            owner=candidate.x; depth=candidate.y;
        }
    }
}
)GLSL";
            program_id=program(gl,resolve_vertex,fragment);
            gl.UseProgram(program_id);
            gl.Uniform1i(gl.GetUniformLocation(program_id,"ownerSamples"),0);
            gl.Uniform1i(gl.GetUniformLocation(program_id,"sampleCount"),samples);
            gl.GenVertexArrays(1,&vao);
            ++stats.program_links;
        }
        if (width!=resolved_width || height!=resolved_height) {
            setup_single_target(gl,width,height,r32ui,resolved,false);
            resolved_width=width; resolved_height=height;
        } else gl.BindFramebuffer(framebuffer,resolved.framebuffer);
        glViewport(0,0,width,height);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_SCISSOR_TEST);
        glDisable(0x809E /* GL_SAMPLE_ALPHA_TO_COVERAGE */);
        glDisable(0x809F /* GL_SAMPLE_ALPHA_TO_ONE */);
        gl.UseProgram(program_id);
        gl.BindVertexArray(vao);
        gl.ActiveTexture(texture0);
        glBindTexture(texture_2d_ms,source);
        glDrawArrays(GL_TRIANGLES,0,3);
        glBindTexture(texture_2d_ms,0);
        owners.resize(std::size_t(width)*height);
        glReadPixels(0,0,width,height,red_integer,GL_UNSIGNED_INT,owners.data());
        check_error("OpenGL per-sample owner resolve failed");
        for (int y=0;y<height/2;++y) {
            auto row=owners.begin()+y*width;
            std::swap_ranges(row,row+width,owners.begin()+(height-1-y)*width);
        }
    }
private:
    int resolved_width=0,resolved_height=0;
};
