// SPDX-License-Identifier: MIT
#pragma once

#include "gpu.hpp"

namespace domiro::detail {

inline const char* fallback_code(VulkanUnavailableReason reason) {
    switch (reason) {
    case VulkanUnavailableReason::Platform: return "vulkan_platform_unavailable";
    case VulkanUnavailableReason::NoHardware: return "vulkan_no_hardware";
    case VulkanUnavailableReason::Capability: return "vulkan_capability_unavailable";
    }
    throw std::logic_error("unrecognized Vulkan availability reason");
}

// Admission only, never wrap a render or presentation in this selection step.
template<class Vulkan, class Gl>
auto select_backend(RenderBackend requested, Vulkan&& use_vulkan, Gl&& use_gl) {
    switch (requested) {
    case RenderBackend::OpenGL: return use_gl("");
    case RenderBackend::Vulkan: return use_vulkan();
    case RenderBackend::Auto: break;
    default: throw std::invalid_argument("unknown GPU backend");
    }
    try {
        return use_vulkan();
    } catch (const VulkanUnavailable& error) {
        const auto* reason = fallback_code(error.reason);
        try {
            return use_gl(reason);
        } catch (const std::runtime_error& gl_error) {
            throw std::runtime_error(std::string(reason) + ": " + error.what() +
                                     "; OpenGL fallback failed: " + gl_error.what());
        }
    }
}

} // namespace domiro::detail
