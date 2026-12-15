# The application uses the OS-provided Vulkan loader at runtime. Neither
# the Vulkan SDK nor a shader compiler is required to build the application.
set_property(GLOBAL PROPERTY DOMIRO_VULKAN_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}")
function(domiro_target_enable_vulkan target)
    get_property(vulkan_dir GLOBAL PROPERTY DOMIRO_VULKAN_SOURCE_DIR)
    target_sources(${target} PRIVATE
        "${vulkan_dir}/gpu_vulkan.cpp"
        "${vulkan_dir}/vulkan_device.cpp"
        "${vulkan_dir}/vulkan_effects.cpp"
        "${vulkan_dir}/vulkan_sky.cpp"
        "${vulkan_dir}/vulkan_fog.cpp")
    target_compile_definitions(${target} PRIVATE DOMIRO_RENDER_VULKAN)
    target_include_directories(${target} SYSTEM PRIVATE "${vulkan_dir}/vendor/vulkan-headers/include")
    if(CMAKE_DL_LIBS)
        target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
    endif()
endfunction()
