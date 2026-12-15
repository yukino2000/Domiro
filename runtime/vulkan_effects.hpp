// SPDX-License-Identifier: MIT
#pragma once

#include "scene_effects.hpp"
#include "vulkan_device.hpp"
#include <memory>

namespace domiro::vk {

// Owns sampled shadow/history and straight-sRGB readback targets. The caller
// owns scene color and motion attachments and must fence each phase before
// starting the next one, resizing, or destroying referenced resources.
class Effects {
public:
    using TemporalTriangleClip = scene_effects::TemporalTriangleClip;
    static constexpr int temporal_phases = scene_effects::TemporalState::phases;
    Effects(Device&, VkSampleCountFlagBits, bool taa, bool shadows, bool agx,
            VkPipelineLayout shadowLayout, const VkPipelineVertexInputStateCreateInfo& shadowInput,
            bool authored_cull = false,bool painted_color = false);
    ~Effects();

    VkDescriptorSetLayout scene_layout() const;
    VkDescriptorSet scene_set() const;
    void check_size(VkExtent2D) const; // Reject over-budget motion attachments before scene allocation.
    void resize(VkExtent2D, VkImageView sceneColor, VkImageView sceneMotion);
    void begin_frame(const RenderScene&, const CameraView&, const Camera&, bool final,
                     scene_effects::ShadowPositions, bool camera_capture = false);
    const std::vector<scene_effects::Clip>& shadow_vertices() const;
    const std::vector<scene_effects::Clip>& shadow_caster_vertices() const;
    const std::vector<TemporalTriangleClip>& previous_clip() const;
    void begin_phase(VkCommandBuffer);
    // Call begin/end in pairs; only the first successful phase of a frame
    // records the shadow pass. True means to record non-BLEND draws inside it.
    bool begin_shadow(VkCommandBuffer);
    VkPipeline make_cutout_shadow_pipeline(VkPipelineLayout, const VkPipelineVertexInputStateCreateInfo&,
        const ShaderStageArtifact& vertex, const ShaderStageArtifact& fragment, ShaderCullMode);
    void shadow_bind(VkCommandBuffer, ShaderCullMode mode, VkPipeline cutout = VK_NULL_HANDLE);
    void end_shadow(VkCommandBuffer);
    void accumulate(VkCommandBuffer);
    VkImage display(VkCommandBuffer, VkRect2D area, float exposure);
    VkImage display_alpha(VkCommandBuffer, VkRect2D area);
    void phase_complete();
    void reset_temporal_history();
    bool temporal_pending() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace domiro::vk
