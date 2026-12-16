if(WIN32)
    if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8
       OR CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "[Aa][Rr][Mm]")
        message(FATAL_ERROR "The Windows WebSurface helper requires an x64 MSVC-compatible toolchain.")
    endif()
    set(cef_inputs Release/bootstrap.exe Release/libcef.lib include/cef_sandbox_win.h)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8
       AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    # Chromium uses unprivileged user namespaces. Never install chrome-sandbox.
    set(cef_assets
        Release/libvk_swiftshader.so Release/libvulkan.so.1
        Release/vk_swiftshader_icd.json Release/v8_context_snapshot.bin
        Resources/chrome_100_percent.pak Resources/chrome_200_percent.pak
        Resources/resources.pak Resources/icudtl.dat)
    set(cef_locales Resources/locales/en-US.pak Resources/locales/zh-CN.pak)
    set(cef_inputs Release/libcef.so ${cef_assets} ${cef_locales})
else()
    message(FATAL_ERROR "DOMIRO_BUILD_WEB_COMPONENT requires Windows x64 or Linux x64.")
endif()

set(CEF_ROOT "" CACHE PATH "Path to the stock CEF binary SDK for the target platform")
if(NOT CEF_ROOT AND DEFINED ENV{CEF_ROOT})
    file(TO_CMAKE_PATH "$ENV{CEF_ROOT}" CEF_ROOT)
endif()
if(NOT CEF_ROOT)
    message(FATAL_ERROR "Set CEF_ROOT to the root of the stock CEF binary SDK for the target platform.")
endif()
get_filename_component(CEF_ROOT "${CEF_ROOT}" REALPATH BASE_DIR "${CMAKE_SOURCE_DIR}")
foreach(input IN ITEMS cmake/FindCEF.cmake libcef_dll/CMakeLists.txt LICENSE.txt CREDITS.html ${cef_inputs})
    if(NOT EXISTS "${CEF_ROOT}/${input}" OR IS_DIRECTORY "${CEF_ROOT}/${input}")
        message(FATAL_ERROR "CEF_ROOT does not identify the required CEF binary SDK: missing ${input}")
    endif()
endforeach()

set(PROJECT_ARCH x86_64)
set(USE_SANDBOX ON)
set(USE_INSTALLER OFF)
set(USE_ATL OFF)
# Use the target runtime property instead of duplicate SDK /MT flags.
set(CEF_RUNTIME_LIBRARY_FLAG "")
list(PREPEND CMAKE_MODULE_PATH "${CEF_ROOT}/cmake")
find_package(CEF REQUIRED MODULE)
add_subdirectory("${CEF_LIBCEF_DLL_WRAPPER_PATH}" libcef_dll_wrapper EXCLUDE_FROM_ALL)

if(WIN32)
    # Stock bootstrap loads a same-basename client DLL beside the EXE.
    ADD_LOGICAL_TARGET(domiro_cef_import "${CEF_LIB_RELEASE}" "${CEF_LIB_RELEASE}")
    add_library(domiro_surface SHARED browser.cc resources.cc)
    SET_LIBRARY_TARGET_PROPERTIES(domiro_surface)
    set_property(TARGET libcef_dll_wrapper domiro_surface PROPERTY MSVC_RUNTIME_LIBRARY
        "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    install(PROGRAMS "${CEF_BINARY_DIR_RELEASE}/bootstrap.exe" DESTINATION . RENAME domiro_surface.exe)
else()
    # Strip only the staged copy, before packaging computes its content pin.
    if(NOT CMAKE_STRIP)
        message(FATAL_ERROR "The Linux WebSurface helper requires a target strip tool.")
    endif()
    set(cef_staged "${CMAKE_CURRENT_BINARY_DIR}/libcef.so")
    add_custom_command(OUTPUT "${cef_staged}"
        COMMAND "${CMAKE_STRIP}" --strip-unneeded -o "${cef_staged}" "${CEF_LIB_RELEASE}"
        DEPENDS "${CEF_LIB_RELEASE}" VERBATIM)
    add_custom_target(domiro_cef_linux DEPENDS "${cef_staged}")
    ADD_LOGICAL_TARGET(domiro_cef_import "${cef_staged}" "${cef_staged}")
    add_executable(domiro_surface browser.cc resources.cc)
    add_dependencies(domiro_surface domiro_cef_linux)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0>=3.24)
    target_link_libraries(domiro_surface PRIVATE PkgConfig::GTK3)

    # Do not inherit the SDK's working-directory search path. Keep its
    # --disable-new-dtags so $ORIGIN takes precedence over LD_LIBRARY_PATH.
    list(REMOVE_ITEM CEF_LINKER_FLAGS "-Wl,-rpath,.")
    list(REMOVE_ITEM CEF_CXX_COMPILER_FLAGS "-fno-exceptions")
    SET_EXECUTABLE_TARGET_PROPERTIES(domiro_surface)
    set_target_properties(domiro_surface PROPERTIES
        BUILD_WITH_INSTALL_RPATH YES INSTALL_RPATH "$ORIGIN" INSTALL_RPATH_USE_LINK_PATH NO)
    install(FILES "${cef_staged}" DESTINATION .)
    list(TRANSFORM cef_assets PREPEND "${CEF_ROOT}/")
    list(TRANSFORM cef_locales PREPEND "${CEF_ROOT}/")
    install(FILES ${cef_assets} DESTINATION .)
    install(FILES ${cef_locales} DESTINATION locales)
endif()
target_compile_features(domiro_surface PRIVATE cxx_std_20)
target_link_libraries(domiro_surface PRIVATE libcef_dll_wrapper domiro_cef_import ${CEF_STANDARD_LIBS})

# The in-process behavior component talks to the helper over IPC. It must
# not import libcef or start the browser when loading a JS-only behavior.
target_sources(domiro-behavior-runtime PRIVATE adapter.cc)
target_include_directories(domiro-behavior-runtime PRIVATE ../include)
target_compile_features(domiro-behavior-runtime PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(domiro-behavior-runtime PRIVATE user32 ole32)
else()
    target_link_libraries(domiro-behavior-runtime PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
endif()

install(TARGETS domiro_surface RUNTIME DESTINATION .)
install(FILES "${CEF_ROOT}/LICENSE.txt" DESTINATION licenses/domiro-behavior RENAME CEF.LICENSE)
install(FILES "${CEF_ROOT}/CREDITS.html" DESTINATION licenses/domiro-behavior RENAME CEF.CREDITS.html)
