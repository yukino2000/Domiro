// SPDX-License-Identifier: MIT
#pragma once
#include "vulkan_device.hpp"
#include <algorithm>
#include <stdexcept>

namespace domiro::vk {
// Owned by exactly one renderer/viewport. This image is never attached for
// drawing, imported from the compositor, or reachable as an authored asset.
class ScreenSnapshot {
public:
    explicit ScreenSnapshot(Device& gpu) : d(gpu) {}
    VkImageView view() const { return image.view; }
    void resize(VkExtent2D size,VkFormat format,bool mips) {
        std::uint32_t n=1;
        if (mips) for (auto size_max=std::max(size.width,size.height);size_max>1;size_max/=2) ++n;
        if (image.image && size.width==extent.width && size.height==extent.height && n==levels && format==kind) return;
        VkFormatProperties properties{};
        d.GetPhysicalDeviceFormatProperties(d.physical,format,&properties);
        constexpr auto filter=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        const VkFormatFeatureFlags needed=filter | (n>1 ? VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT : 0);
        if ((properties.optimalTilingFeatures & needed)!=needed)
            throw std::runtime_error("Vulkan does not support the owned viewport screen texture format or mip filtering");
        const VkImageUsageFlags usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            (n>1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
        image=d.image(size,format,usage,VK_IMAGE_ASPECT_COLOR_BIT,VK_SAMPLE_COUNT_1_BIT,n);
        extent=size;
        levels=n;
        kind=format;
    }
    void record_copy(VkCommandBuffer cmd,VkImage source,VkImageLayout before,VkImageLayout after,
                     VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT) {
        if (!image.image || !source || source==image.image) throw std::logic_error("invalid owned Vulkan screen snapshot");
        constexpr auto src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        constexpr auto readable=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto frag=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr auto read=VK_ACCESS_TRANSFER_READ_BIT, write=VK_ACCESS_TRANSFER_WRITE_BIT;
        constexpr auto shader_read=VK_ACCESS_SHADER_READ_BIT;
        const auto barrier=[&](VkImage tex,VkImageLayout from,VkImageLayout to,VkPipelineStageFlags a,VkPipelineStageFlags b,
                VkAccessFlags access_a,VkAccessFlags access_b,std::uint32_t base=0,std::uint32_t count=1) {
            const VkImageMemoryBarrier change{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,access_a,access_b,from,to,
                VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,tex,{VK_IMAGE_ASPECT_COLOR_BIT,base,count,0,1}};
            d.CmdPipelineBarrier(cmd,a,b,0,0,nullptr,0,nullptr,1,&change);
        };
        // The caller has finished writing the current source attachment. The
        // previous snapshot, if any, is discarded, but its readers must finish.
        barrier(source,before,src,all,transfer,VK_ACCESS_MEMORY_WRITE_BIT,read);
        barrier(image.image,VK_IMAGE_LAYOUT_UNDEFINED,dst,frag,transfer,0,write,0,levels);
        constexpr VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        const VkExtent3D size{extent.width,extent.height,1};
        if (samples==VK_SAMPLE_COUNT_1_BIT) {
            const VkImageCopy bounds{layer,{},layer,{},size};
            d.CmdCopyImage(cmd,source,src,image.image,dst,1,&bounds);
        } else {
            const VkImageResolve bounds{layer,{},layer,{},size};
            d.CmdResolveImage(cmd,source,src,image.image,dst,1,&bounds);
        }
        barrier(source,src,after,transfer,all,read,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT);
        int w=int(extent.width),h=int(extent.height);
        for (std::uint32_t mip=1;mip<levels;++mip) {
            barrier(image.image,dst,src,transfer,transfer,write,read,mip-1);
            const int nw=std::max(1,w/2),nh=std::max(1,h/2);
            const VkImageBlit area{{layer.aspectMask,mip-1,0,1},{{0,0,0},{w,h,1}},
                {layer.aspectMask,mip,0,1},{{0,0,0},{nw,nh,1}}};
            d.CmdBlitImage(cmd,image.image,src,image.image,dst,1,&area,VK_FILTER_LINEAR);
            barrier(image.image,src,readable,transfer,frag,read|write,shader_read,mip-1);
            w=nw; h=nh;
        }
        barrier(image.image,dst,readable,transfer,frag,write,shader_read,levels-1);
    }
private:
    Device& d;
    Image image;
    VkExtent2D extent{};
    VkFormat kind=VK_FORMAT_UNDEFINED;
    std::uint32_t levels=0;
};
} // namespace domiro::vk
