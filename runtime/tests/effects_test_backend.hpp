// SPDX-License-Identifier: MIT
#pragma once

#ifdef DOMIRO_VERIFY_VK_EFFECTS
#include "gpu_vulkan.hpp"
#else
#include "gpu_gl.hpp"
#endif

namespace domiro::effects_test {
#ifdef DOMIRO_VERIFY_VK_EFFECTS
using Session = VulkanRenderSession;
inline RenderOptions options(bool allow_software) {
    RenderOptions result;
    result.backend = RenderBackend::Vulkan;
    result.allow_software_vulkan = allow_software;
    return result;
}
inline RenderDevice query(const RenderOptions& o) { return query_vulkan_device(o); }
inline Frame render_final(const RenderScene& s, int w, int h, const RenderOptions& o, const Camera& c) {
    return render_vulkan(s, w, h, o, c);
}
#else
using Session = GlRenderSession;
inline RenderOptions options(bool allow_software) {
    RenderOptions result;
    result.allow_software = allow_software;
    return result;
}
inline RenderDevice query(const RenderOptions&) { return query_gl_device(); }
inline Frame render_final(const RenderScene& s, int w, int h, const RenderOptions& o, const Camera& c) {
    return render_gl(s, w, h, o, c);
}
#endif
} // namespace domiro::effects_test
