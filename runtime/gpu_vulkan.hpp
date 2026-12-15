#pragma once

#include "gpu.hpp"

namespace domiro {

RenderDevice query_vulkan_device(const RenderOptions& options = {});
Frame render_vulkan(const std::vector<Triangle>& triangles, int width, int height, const RenderOptions& options, RenderDevice* actual = nullptr);
Frame render_vulkan(const std::vector<Triangle>& triangles, int width, int height, const RenderOptions& options, const Camera& camera, RenderDevice* actual = nullptr);
Frame render_vulkan(const RenderScene& scene, int width, int height, const RenderOptions& options, const Camera& camera, RenderDevice* actual = nullptr);

struct VulkanRenderRect { int x, y, width, height; };

// Thread-affine. The scene must remain alive at a stable address; notify the
// session after modifying texture content/size/index. Pose and materials are live.
class VulkanRenderSession {
public:
    explicit VulkanRenderSession(const RenderScene& scene, const RenderOptions& options = {});
    VulkanRenderSession(RenderScene&&, const RenderOptions& = {}) = delete;
    VulkanRenderSession(const std::vector<Triangle>& triangles, const RenderOptions& options, bool auto_frame);
    VulkanRenderSession(std::vector<Triangle>&&, const RenderOptions&, bool) = delete;
    ~VulkanRenderSession();
    VulkanRenderSession(const VulkanRenderSession&) = delete;
    VulkanRenderSession& operator=(const VulkanRenderSession&) = delete;

    Frame render(int width, int height, const Camera& camera);
    Frame render_final(int width, int height, const Camera& camera);
    Frame render_region(int width, int height, const Camera& camera, VulkanRenderRect region);
    Frame render_patch(int width, int height, const Camera& camera, VulkanRenderRect region);
    void read_alpha(VulkanRenderRect region, std::vector<std::uint8_t>& alpha);
    std::vector<std::uint16_t> bake_linear_rgba16(int side,const Camera& camera);
    // Default: unjittered single-sample ownership. In an alpha-to-coverage view,
    // resolve the latest appearance samples instead; ties keep the lowest sample index.
    void read_mask_pick(std::vector<std::uint32_t>& owners);
    void read_mask_pick_region(VulkanRenderRect region, std::vector<std::uint32_t>& owners);
    bool temporal_pending() const;
    void reset_temporal_history();
    void invalidate_textures();
    const RenderDevice& device() const;
    const RenderSessionStats& stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace domiro
