#include "vulkan_device.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace domiro::vk {
namespace {
using Reason = VulkanUnavailableReason;
constexpr auto sampled_color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
constexpr auto depth_attachment = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
constexpr auto transfer_color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr auto texture_usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

template<class F, class P> F address(P raw) {
    static_assert(sizeof(F) == sizeof(P));
    F fn;
    std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

template<class T, class Enumerate> std::vector<T> enumerate(Enumerate&& get, const char* label) {
    VkResult status;
    std::vector<T> values;
    do {
        uint32_t n = 0;
        check(get(&n, nullptr), label);
        values.resize(n);
        if (!n) break;
        status = get(&n, values.data());
        if (status == VK_INCOMPLETE) continue;
        check(status, label);
        values.resize(n);
    } while (status == VK_INCOMPLETE);
    return values;
}

bool has(const std::vector<VkExtensionProperties>& exts, const char* name) {
    return std::any_of(exts.begin(), exts.end(), [&](const auto& ext) { return std::strcmp(ext.extensionName, name) == 0; });
}

bool software(const VkPhysicalDeviceProperties& p) {
    const std::string_view name(p.deviceName);
    return p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || name.find("llvmpipe") != name.npos ||
           name.find("lavapipe") != name.npos || name.find("SwiftShader") != name.npos ||
           name.find("Software") != name.npos;
}

std::string vendor(uint32_t id) {
    switch (id) {
    case 0x1002: return "AMD";
    case 0x106b: return "Apple";
    case 0x10de: return "NVIDIA";
    case 0x13b5: return "Arm";
    case 0x5143: return "Qualcomm";
    case 0x8086: return "Intel";
    case 0x10005: return "Mesa";
    default: return "Vulkan vendor " + std::to_string(id);
    }
}

VkImageCreateInfo image_info(VkExtent3D extent, VkFormat format, VkImageUsageFlags usage,
                             VkSampleCountFlagBits samples, uint32_t levels, VkImageType type) {
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = type;
    ci.format = format;
    ci.extent = extent;
    ci.mipLevels = levels;
    ci.arrayLayers = 1;
    ci.samples = samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return ci;
}

void view_image(Image& result, const VkImageCreateInfo& ci, VkImageAspectFlags aspect) {
    auto& dev = *result.owner;
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = result.image;
    vi.viewType = ci.imageType == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ci.format;
    vi.subresourceRange = {aspect, 0, ci.mipLevels, 0, 1};
    check(dev.CreateImageView(dev.device, &vi, nullptr, &result.view), "create image view");
}

Image make_image(Device& dev, const VkImageCreateInfo& ci, VkImageAspectFlags aspect) {
    Image result;
    result.owner = &dev;
    check(dev.CreateImage(dev.device, &ci, nullptr, &result.image), "create image");
    VkMemoryRequirements req{};
    dev.GetImageMemoryRequirements(dev.device, result.image, &req);
    const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size,
                                  dev.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    check(dev.AllocateMemory(dev.device, &ai, nullptr, &result.memory), "allocate image memory");
    check(dev.BindImageMemory(dev.device, result.image, result.memory, 0), "bind image memory");
    view_image(result, ci, aspect);
    return result;
}
} // namespace

void check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) throw std::runtime_error(std::string("Vulkan: ") + operation + " (VkResult " + std::to_string(result) + ")");
}

VkSampleCountFlagBits sample_count(int value) {
    switch (value) {
    case 1: return VK_SAMPLE_COUNT_1_BIT;
    case 2: return VK_SAMPLE_COUNT_2_BIT;
    case 4: return VK_SAMPLE_COUNT_4_BIT;
    case 8: return VK_SAMPLE_COUNT_8_BIT;
    default: throw std::invalid_argument("Vulkan MSAA requires 1 (off), 2, 4 or 8 samples");
    }
}

Device::Device(const RenderOptions& options, TextureMipRequirements authored_mips, bool fog_depth_input,
               bool spatial_streaming, bool require_alpha_to_one, bool spatial_coverage) {
    const auto samples = sample_count(options.msaa_samples);
    try {
#ifdef _WIN32
        const char* library = "vulkan-1.dll";
        loader_ = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (loader_) proc_ = address<PFN_vkGetInstanceProcAddr>(GetProcAddress(static_cast<HMODULE>(loader_), "vkGetInstanceProcAddr"));
#elif defined(__APPLE__)
        const char* library = "libvulkan.1.dylib";
        loader_ = dlopen(library, RTLD_NOW | RTLD_LOCAL);
        if (!loader_) { library = "libMoltenVK.dylib"; loader_ = dlopen(library, RTLD_NOW | RTLD_LOCAL); }
        if (loader_) proc_ = address<PFN_vkGetInstanceProcAddr>(dlsym(loader_, "vkGetInstanceProcAddr"));
#else
        const char* library = "libvulkan.so.1";
        loader_ = dlopen(library, RTLD_NOW | RTLD_LOCAL);
        if (loader_) proc_ = address<PFN_vkGetInstanceProcAddr>(dlsym(loader_, "vkGetInstanceProcAddr"));
#endif
        if (!proc_) throw VulkanUnavailable(Reason::Platform, "Vulkan loader is unavailable");
        const auto create_instance = address<PFN_vkCreateInstance>(proc_(nullptr, "vkCreateInstance"));
        const auto enum_inst_ext = address<PFN_vkEnumerateInstanceExtensionProperties>(proc_(nullptr, "vkEnumerateInstanceExtensionProperties"));
        if (!create_instance || !enum_inst_ext) throw VulkanUnavailable(Reason::Platform, "Vulkan loader has no instance entry points");
        const auto enum_version = address<PFN_vkEnumerateInstanceVersion>(proc_(nullptr, "vkEnumerateInstanceVersion"));
        uint32_t version = VK_API_VERSION_1_0;
        if (enum_version) check(enum_version(&version), "get instance version");
        const auto requested = std::min(version, uint32_t(VK_API_VERSION_1_1));
        const auto ie = enumerate<VkExtensionProperties>([&](auto n, auto p) { return enum_inst_ext(nullptr, n, p); }, "list instance extensions");
        std::vector<const char*> instance_exts;
        VkInstanceCreateFlags instance_flags = 0;
        if (has(ie, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
            instance_exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
            instance_flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        }
        const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "Domiro", 0, "Domiro", 0, requested};
        const VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, instance_flags, &app,
            0, nullptr, static_cast<uint32_t>(instance_exts.size()), instance_exts.data()};
        const auto instance_result = create_instance(&ici, nullptr, &instance);
        if (instance_result == VK_ERROR_INCOMPATIBLE_DRIVER) throw VulkanUnavailable(Reason::Platform, "Vulkan loader found no compatible driver");
        check(instance_result, "create instance");
#define DOMIRO_VK_LOAD(name) name = address<PFN_vk##name>(proc_(instance, "vk" #name)); \
    if (!name) throw std::runtime_error("Vulkan loader omitted vk" #name);
        DOMIRO_VK_INSTANCE_FUNCTIONS(DOMIRO_VK_LOAD)
#undef DOMIRO_VK_LOAD
        const auto available = enumerate<VkPhysicalDevice>([&](auto n, auto p) { return EnumeratePhysicalDevices(instance, n, p); }, "list physical devices");
        std::vector<VkExtensionProperties> device_extensions;
        int best = -1;
        bool allowed_device = false;
        std::string missing;
        for (const auto candidate : available) {
            VkPhysicalDeviceProperties props{};
            GetPhysicalDeviceProperties(candidate, &props);
            const bool cpu = software(props);
            if (cpu && !(options.backend == RenderBackend::Vulkan && options.allow_software_vulkan)) continue;
            allowed_device = true;
            uint32_t families_count = 0;
            GetPhysicalDeviceQueueFamilyProperties(candidate, &families_count, nullptr);
            std::vector<VkQueueFamilyProperties> families(families_count);
            GetPhysicalDeviceQueueFamilyProperties(candidate, &families_count, families.data());
            const auto graphics = std::find_if(families.begin(), families.end(), [](auto f) { return f.queueCount && (f.queueFlags & VK_QUEUE_GRAPHICS_BIT); });
            if (graphics == families.end()) { missing = "no graphics queue"; continue; }
            const auto supports = [&](VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits count, VkImageType type = VK_IMAGE_TYPE_2D) {
                VkImageFormatProperties limits{};
                const auto r = GetPhysicalDeviceImageFormatProperties(candidate, format, type, VK_IMAGE_TILING_OPTIMAL, usage, 0, &limits);
                if (r == VK_ERROR_FORMAT_NOT_SUPPORTED) return false;
                check(r, "query image format support");
                return (limits.sampleCounts & count) != 0;
            };
            if (!supports(scene_color, sampled_color, samples) || !supports(scene_depth, depth_attachment, samples)) {
                missing = "required linear color/depth formats or exact " + std::to_string(options.msaa_samples) + "x MSAA not supported"; continue;
            }
            const auto mip_supported = [&](VkFormat format) {
                VkFormatProperties support{};
                GetPhysicalDeviceFormatProperties(candidate, format, &support);
                constexpr auto bits = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
                return (support.optimalTilingFeatures & bits) == bits;
            };
            const bool all_mips = options.texture_filter == TextureFilter::LinearMipmap;
            if (((all_mips || authored_mips.srgb) && !mip_supported(VK_FORMAT_B8G8R8A8_SRGB)) ||
                ((all_mips || authored_mips.data) && !mip_supported(VK_FORMAT_B8G8R8A8_UNORM))) {
                missing = "required linear mipmap blits are not supported"; continue;
            }
            if (!supports(readback_color, transfer_color, VK_SAMPLE_COUNT_1_BIT) ||
                !supports(VK_FORMAT_R32_UINT, transfer_color, VK_SAMPLE_COUNT_1_BIT) ||
                !supports(VK_FORMAT_R8_UNORM, transfer_color, VK_SAMPLE_COUNT_1_BIT) ||
                !supports(VK_FORMAT_B8G8R8A8_SRGB, texture_usage, VK_SAMPLE_COUNT_1_BIT) ||
                !supports(VK_FORMAT_B8G8R8A8_UNORM, texture_usage, VK_SAMPLE_COUNT_1_BIT)) {
                missing = "required display, picking or texture formats not supported"; continue;
            }
            VkPhysicalDeviceFeatures features{};
            GetPhysicalDeviceFeatures(candidate, &features);
            if (require_alpha_to_one && !features.alphaToOne) {
                missing = "alpha_to_coverage_and_one needs Vulkan alphaToOne"; continue;
            }
            if (spatial_coverage && (!features.independentBlend ||
                !supports(VK_FORMAT_R32G32_UINT,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,samples))) {
                missing = "alpha-to-coverage ownership needs independentBlend and sampled multisampled R32G32_UINT"; continue;
            }
            if (spatial_streaming && !features.fragmentStoresAndAtomics) {
                missing = "STREAMING_LOD needs Vulkan fragmentStoresAndAtomics"; continue;
            }
            if (fog_depth_input && (!supports(scene_depth,depth_attachment|VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,samples) ||
                (samples!=VK_SAMPLE_COUNT_1_BIT && !features.sampleRateShading))) {
                missing = "fog needs depth input attachments and per-sample shading for the requested MSAA count"; continue;
            }
            if (options.temporal_aa && (!features.independentBlend || !supports(scene_motion, sampled_color, samples) ||
                !supports(VK_FORMAT_R32G32_SFLOAT, sampled_color, VK_SAMPLE_COUNT_1_BIT))) {
                missing = "temporal motion/history attachments or independent blending not supported"; continue;
            }
            if (options.directional_shadows && !supports(scene_depth, depth_attachment | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT)) {
                missing = "sampled directional shadow depth not supported"; continue;
            }
            if (options.agx && !supports(VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TYPE_3D)) {
                missing = "sampled 3D AgX LUT format not supported"; continue;
            }
            const int rank = cpu ? 0 : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 :
                props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
            if (rank <= best) continue;
            best = rank;
            physical = candidate;
            properties = props;
            queue_family = static_cast<uint32_t>(graphics - families.begin());
            queue_flags = graphics->queueFlags;
        }
        if (!physical) throw VulkanUnavailable(allowed_device ? Reason::Capability : Reason::NoHardware,
            allowed_device ? "Vulkan device capability unavailable: " + missing : "no eligible Vulkan hardware device");
        GetPhysicalDeviceMemoryProperties(physical, &memory_properties);
        device_extensions = enumerate<VkExtensionProperties>([&](auto n, auto p) {
            return EnumerateDeviceExtensionProperties(physical, nullptr, n, p);
        }, "list device extensions");
        std::vector<const char*> exts;
        const char* portability_subset = "VK_KHR_portability_subset"; // Required when advertised.
        if (has(device_extensions, portability_subset)) exts.push_back(portability_subset);
        const float priority = 1;
        const VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, queue_family, 1, &priority};
        VkPhysicalDeviceFeatures enabled{};
        GetPhysicalDeviceFeatures(physical, &enabled);
        large_points = enabled.largePoints && properties.limits.pointSizeRange[1]>=64.f;
        fill_mode_non_solid = enabled.fillModeNonSolid != VK_FALSE;
        alpha_to_one = require_alpha_to_one && enabled.alphaToOne;
        enabled = {};
        enabled.largePoints = large_points;
        enabled.fillModeNonSolid = fill_mode_non_solid;
        enabled.independentBlend = options.temporal_aa || spatial_coverage ? VK_TRUE : VK_FALSE;
        enabled.sampleRateShading = fog_depth_input && samples!=VK_SAMPLE_COUNT_1_BIT ? VK_TRUE : VK_FALSE;
        enabled.fragmentStoresAndAtomics = spatial_streaming ? VK_TRUE : VK_FALSE;
        enabled.alphaToOne = alpha_to_one;
        const VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &qi, 0, nullptr,
            static_cast<uint32_t>(exts.size()), exts.data(), &enabled};
        check(CreateDevice(physical, &dci, nullptr, &device), "create logical device");
#define DOMIRO_VK_LOAD(name) name = address<PFN_vk##name>(GetDeviceProcAddr(device, "vk" #name)); \
    if (!name) throw std::runtime_error("Vulkan device omitted vk" #name);
        DOMIRO_VK_DEVICE_FUNCTIONS(DOMIRO_VK_LOAD)
#undef DOMIRO_VK_LOAD
        GetDeviceQueue(device, queue_family, 0, &queue);
        const auto api = properties.apiVersion;
        info = {RenderBackend::Vulkan, vendor(properties.vendorID), properties.deviceName,
            std::to_string(VK_API_VERSION_MAJOR(api)) + "." + std::to_string(VK_API_VERSION_MINOR(api)) + "." +
            std::to_string(VK_API_VERSION_PATCH(api)), software(properties), library, {}};
    } catch (...) { destroy(); throw; }
}

Device::~Device() { destroy(); }
void Device::destroy() noexcept {
    if (device && DestroyDevice) { if (DeviceWaitIdle) DeviceWaitIdle(device); DestroyDevice(device, nullptr); }
    if (instance && DestroyInstance) DestroyInstance(instance, nullptr);
    if (loader_) {
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(loader_));
#else
        dlclose(loader_);
#endif
    }
}

std::uint32_t Device::memory_type(std::uint32_t allowed, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) const {
    uint32_t fallback = std::numeric_limits<uint32_t>::max();
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
        const auto flags = memory_properties.memoryTypes[i].propertyFlags;
        if (!(allowed & (1u << i)) || (flags & required) != required) continue;
        if ((flags & preferred) == preferred) return i;
        if (fallback == std::numeric_limits<uint32_t>::max()) fallback = i;
    }
    if (fallback == std::numeric_limits<uint32_t>::max()) throw std::runtime_error("Vulkan: no compatible memory type");
    return fallback;
}

Buffer Device::buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host) {
    Buffer out;
    out.owner = this;
    out.size = size;
    const VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    check(CreateBuffer(device, &bi, nullptr, &out.buffer), "create buffer");
    VkMemoryRequirements req{};
    GetBufferMemoryRequirements(device, out.buffer, &req);
    // CPU reads from write-combining or device-local BAR memory can be orders
    // of magnitude slower than normal RAM. Coherence alone is not enough.
    const auto preferred = (usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT)
        ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const auto type = memory_type(req.memoryTypeBits, host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        host ? VkMemoryPropertyFlags(preferred) : VkMemoryPropertyFlags{});
    const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, type};
    check(AllocateMemory(device, &ai, nullptr, &out.memory), "allocate buffer memory");
    check(BindBufferMemory(device, out.buffer, out.memory, 0), "bind buffer memory");
    if (host) check(MapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.mapped), "map buffer memory");
    out.coherent = (memory_properties.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    return out;
}

Image Device::image(VkExtent2D extent, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                    VkSampleCountFlagBits samples, uint32_t levels, VkImageCreateFlags flags) {
    auto info=image_info({extent.width, extent.height, 1}, format, usage, samples, levels, VK_IMAGE_TYPE_2D);
    info.flags=flags;
    return make_image(*this,info,aspect);
}
Image Device::image(VkExtent3D extent, VkFormat format, VkImageUsageFlags usage) {
    return make_image(*this, image_info(extent, format, usage, VK_SAMPLE_COUNT_1_BIT, 1, VK_IMAGE_TYPE_3D), VK_IMAGE_ASPECT_COLOR_BIT);
}
VkShaderModule Device::shader(const uint32_t* words, std::size_t bytes) const {
    const VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, bytes, words};
    VkShaderModule module = VK_NULL_HANDLE;
    check(CreateShaderModule(device, &si, nullptr, &module), "create shader module");
    return module;
}

Buffer::~Buffer() {
    if (!owner) return;
    if (mapped) owner->UnmapMemory(owner->device, memory);
    if (buffer) owner->DestroyBuffer(owner->device, buffer, nullptr);
    if (memory) owner->FreeMemory(owner->device, memory, nullptr);
}
Buffer::Buffer(Buffer&& b) noexcept { *this = std::move(b); }
Buffer& Buffer::operator=(Buffer&& b) noexcept {
    std::swap(owner, b.owner); std::swap(buffer, b.buffer); std::swap(memory, b.memory);
    std::swap(mapped, b.mapped); std::swap(size, b.size); std::swap(coherent, b.coherent);
    return *this;
}
void Buffer::flush() const {
    if (mapped && !coherent) {
        const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0, VK_WHOLE_SIZE};
        check(owner->FlushMappedMemoryRanges(owner->device, 1, &range), "flush host buffer");
    }
}
void Buffer::invalidate() const {
    if (mapped && !coherent) {
        const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0, VK_WHOLE_SIZE};
        check(owner->InvalidateMappedMemoryRanges(owner->device, 1, &range), "invalidate host buffer");
    }
}
Image::~Image() {
    if (!owner) return;
    if (view) owner->DestroyImageView(owner->device, view, nullptr);
    if (image) owner->DestroyImage(owner->device, image, nullptr);
    if (memory) owner->FreeMemory(owner->device, memory, nullptr);
}
Image::Image(Image&& i) noexcept { *this = std::move(i); }
Image& Image::operator=(Image&& i) noexcept {
    std::swap(owner, i.owner); std::swap(image, i.image); std::swap(memory, i.memory); std::swap(view, i.view);
    return *this;
}

} // namespace domiro::vk
