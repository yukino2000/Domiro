// SPDX-License-Identifier: MIT
#pragma once
#include "scene.hpp"
#include "vulkan_device.hpp"
#include <cmath>
#include <cstring>

namespace domiro::vk {
// Environment set 2: global diffuse/specular sky, selected local specular atlas, and local selection.
class RoomEnvironment {
public:
    explicit RoomEnvironment(Device& device) : d(device) {}
    ~RoomEnvironment() {
        if (pool) d.DestroyDescriptorPool(d.device,pool,nullptr);
        if (layout) d.DestroyDescriptorSetLayout(d.device,layout,nullptr);
        if (sampler) d.DestroySampler(d.device,sampler,nullptr);
    }
    RoomEnvironment(const RoomEnvironment&)=delete;
    RoomEnvironment& operator=(const RoomEnvironment&)=delete;
    void init(const RenderScene& scene,VkImageView sky) {
        const auto probes=scene.reflection_probes.size();
        if (probes>max_room_reflections || (!sky && !probes)) throw std::logic_error("invalid room environment setup");
        const VkDescriptorSetLayoutBinding bindings[]{
            {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {2,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
        const VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
        check(d.CreateDescriptorSetLayout(d.device,&li,nullptr,&layout),"create scene environment layout");
        const auto count=std::uint32_t(probes+1);
        const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,count*2},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,count}};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,count,2,sizes};
        check(d.CreateDescriptorPool(d.device,&pi,nullptr,&pool),"create scene environment descriptors");
        std::array<VkDescriptorSetLayout,max_room_reflections+1> layouts;
        layouts.fill(layout);
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,count,layouts.data()};
        check(d.AllocateDescriptorSets(d.device,&ai,sets.data()),"allocate scene environment descriptors");
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.minFilter=si.magFilter=VK_FILTER_LINEAR;
        si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(d.CreateSampler(d.device,&si,nullptr,&sampler),"create scene environment sampler");
        const auto aligned=std::max<VkDeviceSize>(16,d.properties.limits.minUniformBufferOffsetAlignment);
        state=d.buffer(aligned*(probes?2:1),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        const std::array<float,4> disabled{}, enabled{1,0,0,0};
        std::memcpy(state.mapped,disabled.data(),16);
        if (probes) std::memcpy(static_cast<char*>(state.mapped)+aligned,enabled.data(),16);
        state.flush();
        images.reserve(probes);
        if (probes) {
            VkFormatProperties format{};
            d.GetPhysicalDeviceFormatProperties(d.physical,scene_color,&format);
            if (!(format.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
                throw std::runtime_error("room reflections require linearly sampled FP16 radiance");
            uploads.reserve(probes);
            constexpr auto count_texels=std::size_t(extent.width)*extent.height;
            for (const auto& probe:scene.reflection_probes) {
                const auto& t=scene.textures.at(probe.texture);
                if (t.width!=extent.width || t.height!=extent.height || t.pixels.size()!=count_texels || t.drawable || t.camera_capture || t.camera_resident)
                    throw std::invalid_argument("room reflection atlas must be immutable 64 x 512 RGBE");
                images.emplace_back(d.image(extent,scene_color,VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,VK_IMAGE_ASPECT_COLOR_BIT));
                auto& upload=uploads.emplace_back(d.buffer(count_texels*8,VK_BUFFER_USAGE_TRANSFER_SRC_BIT));
                auto* words=static_cast<std::uint16_t*>(upload.mapped);
                for (const auto p:t.pixels) {
                    const float scale=p.a?std::ldexp(1.f,int(p.a)-136):0.f;
                    *words++=half(p.r*scale); *words++=half(p.g*scale); *words++=half(p.b*scale); *words++=0x3c00;
                }
                upload.flush();
            }
        }
        // Without a sky, slot zero has a valid descriptor but no sky amount and no local selection.
        const auto global=sky?sky:images.front().view;
        for (std::uint32_t i=0;i<count;++i) {
            const VkDescriptorImageInfo hdr[]{ {sampler,global,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {sampler,i?images[i-1].view:global,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL} };
            const VkDescriptorBufferInfo params{state.buffer,i?aligned:0,16};
            const VkWriteDescriptorSet writes[]{
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[i],0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&hdr[0]},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[i],1,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&hdr[1]},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[i],2,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&params}};
            d.UpdateDescriptorSets(d.device,3,writes,0,nullptr);
        }
    }
    void record(VkCommandBuffer cmd) {
        for (std::size_t i=0;i<uploads.size();++i) {
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,0,VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,
                images[i].image,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
            d.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
            const VkBufferImageCopy copy{0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0,0,0},{extent.width,extent.height,1}};
            d.CmdCopyBufferToImage(cmd,uploads[i].buffer,images[i].image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
            barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
            barrier.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            d.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
        }
    }
    std::size_t submitted() {
        const auto count=uploads.size();
        uploads.clear();
        return count;
    }
    void bind(VkCommandBuffer cmd,VkPipelineLayout target,std::size_t room=0) const {
        d.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,target,2,1,&sets[room],0,nullptr);
    }
    VkDescriptorSetLayout layout{};
private:
    static std::uint16_t half(float v) {
        if (!(v>0.f)) return 0;
        if (v>=65504.f) return 0x7bff;
        int e;
        const auto f=std::frexp(v,&e);
        if (e < -13) return static_cast<std::uint16_t>(std::lround(std::ldexp(v,24)));
        return static_cast<std::uint16_t>((e+14)*1024 + std::lround((f*2-1)*1024));
    }
    static constexpr VkExtent2D extent{room_reflection_tile,room_reflection_tile*room_reflection_levels};
    Device& d;
    VkDescriptorPool pool{};
    VkSampler sampler{};
    Buffer state;
    std::array<VkDescriptorSet,max_room_reflections+1> sets{};
    std::vector<Image> images;
    std::vector<Buffer> uploads;
};
}
