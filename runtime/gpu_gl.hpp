#pragma once

#include "gpu.hpp"

namespace domiro {

RenderDevice query_gl_device();
Frame render_gl(const std::vector<Triangle>& triangles, int width, int height,
                const RenderOptions& options, RenderDevice* actual = nullptr);
Frame render_gl(const std::vector<Triangle>& triangles, int width, int height,
                const RenderOptions& options, const Camera& camera, RenderDevice* actual = nullptr);
Frame render_gl(const RenderScene& scene, int width, int height, const RenderOptions& options, const Camera& camera);

class GlRenderSession {
public:
    explicit GlRenderSession(const RenderScene& scene, const RenderOptions& options = {});
    GlRenderSession(RenderScene&&, const RenderOptions& = {}) = delete;
    GlRenderSession(const std::vector<Triangle>& triangles, const RenderOptions& options, bool auto_frame);
    GlRenderSession(std::vector<Triangle>&&, const RenderOptions&, bool) = delete;
    ~GlRenderSession();
    GlRenderSession(const GlRenderSession&) = delete;
    GlRenderSession& operator=(const GlRenderSession&) = delete;

    Frame render(int width, int height, const Camera& camera);
    Frame render_patch(int width, int height, const Camera& camera, RenderRect region);
    void read_mask_pick(std::vector<std::uint32_t>& owners);
    Frame render_final(int width, int height, const Camera& camera);
    bool temporal_pending() const;
    void reset_temporal_history();
    void invalidate_textures();
    const RenderDevice& device() const;
    const RenderSessionStats& stats() const;

private:
    Frame render_frame(int width, int height, const Camera& camera, bool final, RenderRect region);
    struct Impl;
    std::unique_ptr<Impl> impl_;
    struct FlatImpl;
    std::unique_ptr<FlatImpl> flat_;
};

} // namespace domiro
