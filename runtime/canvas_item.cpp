// SPDX-License-Identifier: MIT
#include "canvas_item_gpu.hpp"

namespace domiro {
CanvasItemRenderer::CanvasItemRenderer(const RenderOptions& options) {
    // Callers pass the backend already selected for their base scene. A
    // separate canvas context must not independently pick a fallback.
    switch (options.backend) {
    case RenderBackend::OpenGL:
#ifdef DOMIRO_RENDER_OPENGL
        backend_=canvas_gpu::make_opengl(options);
        return;
#else
        throw std::invalid_argument("canvas_item requires an OpenGL build");
#endif
    case RenderBackend::Vulkan:
#ifdef DOMIRO_RENDER_VULKAN
        backend_=canvas_gpu::make_vulkan(options);
        return;
#else
        throw std::invalid_argument("canvas_item requires a Vulkan build");
#endif
    case RenderBackend::Auto:
        throw std::logic_error("canvas_item draw requires the selected scene backend");
    }
    throw std::invalid_argument("unknown canvas_item backend");
}
CanvasItemRenderer::~CanvasItemRenderer()=default;
Frame CanvasItemRenderer::draw(const CanvasDrawList& list) { return backend_->draw(list); }
} // namespace domiro
