// SPDX-License-Identifier: MIT
#include "gpu_selection.hpp"

#include <iostream>

using namespace domiro;
using domiro::detail::select_backend;

namespace {
void require(bool pred, const char* error) {
    if (!pred) throw std::logic_error(error);
}

void test_selection() {
    int vk_calls = 0, gl_calls = 0;
    const auto use_vk = [&] { ++vk_calls; return std::string("vulkan"); };
    const auto use_gl = [&](const char* reason) { ++gl_calls; return std::string("opengl:") + reason; };
    require(select_backend(RenderBackend::Auto, use_vk, use_gl) == "vulkan" && vk_calls == 1 && gl_calls == 0,
            "auto did not prefer Vulkan");
    require(select_backend(RenderBackend::OpenGL, use_vk, use_gl) == "opengl:" && vk_calls == 1 && gl_calls == 1,
            "explicit OpenGL is not independent of Vulkan");

    const auto fallback = [&](VulkanUnavailableReason why, std::string_view expected) {
        const auto unavailable = [&]() -> std::string { ++vk_calls; throw VulkanUnavailable(why, "availability failure"); };
        const auto n = gl_calls;
        require(select_backend(RenderBackend::Auto, unavailable, use_gl) == expected && gl_calls == n + 1,
                "automatic fallback did not report the admitted availability reason");
        try {
            select_backend(RenderBackend::Vulkan, unavailable, use_gl);
            throw std::logic_error("explicit Vulkan did not fail closed");
        } catch (const VulkanUnavailable& error) {
            require(error.reason == why && gl_calls == n + 1, "explicit Vulkan invoked OpenGL");
        }
    };
    fallback(VulkanUnavailableReason::Platform, "opengl:vulkan_platform_unavailable");
    fallback(VulkanUnavailableReason::NoHardware, "opengl:vulkan_no_hardware");
    fallback(VulkanUnavailableReason::Capability, "opengl:vulkan_capability_unavailable");

    const auto n = gl_calls;
    for (const auto* text : {"Vulkan capability unavailable", "Vulkan shader pipeline creation failed",
                             "Vulkan AgX implementation unavailable"}) {
        try {
            select_backend(RenderBackend::Auto, [&]() -> std::string { throw std::runtime_error(text); }, use_gl);
            throw std::logic_error("automatic selection swallowed a non-admission Vulkan error");
        } catch (const std::runtime_error& error) {
            require(error.what() == std::string_view(text) && gl_calls == n,
                    "automatic selection attempted GL after a non-admission error");
        }
    }

    try {
        select_backend(RenderBackend::Auto,
            []() -> std::string { throw VulkanUnavailable(VulkanUnavailableReason::NoHardware, "no Vulkan adapter"); },
            [&](const char*) -> std::string { ++gl_calls; throw std::runtime_error("no GL driver"); });
        throw std::logic_error("missing GPU silently succeeded");
    } catch (const std::runtime_error& error) {
        const std::string_view message = error.what();
        require(gl_calls == n + 1 && message.find("vulkan_no_hardware") != message.npos &&
                message.find("no GL driver") != message.npos, "both backend failures were not reported");
    }
}
} // namespace

int main() {
    try {
        test_selection();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
