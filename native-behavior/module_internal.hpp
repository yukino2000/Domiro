#ifndef DOMIRO_FRAME_MODULE_INTERNAL_HPP
#define DOMIRO_FRAME_MODULE_INTERNAL_HPP

#include "domiro_native_scene.hpp"

namespace domiro::native_frame::detail {
struct LoadedModule {
    LoadedModule() = default;
    ~LoadedModule();
    LoadedModule(const LoadedModule&) = delete;
    LoadedModule& operator=(const LoadedModule&) = delete;
    void* library = nullptr;
#if defined(__linux__)
    int image = -1;
#endif
    DomiroFrameModuleApi api{};
};
} // namespace domiro::native_frame::detail
#endif
