cmake_minimum_required(VERSION 3.21)
project(DomiroJsHost LANGUAGES C CXX)

option(DOMIRO_BUILD_WEB_COMPONENT "Build the stock CEF WebSurface helper and adapter (Windows or Linux x64)" OFF)
if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "The Domiro behavior compiler and runtime support Windows and Linux.")
endif()

set(qjs_dir "${CMAKE_CURRENT_SOURCE_DIR}/vendor/quickjs-ng")
set(qjs_sources "${CMAKE_CURRENT_SOURCE_DIR}/quickjs_runtime.c" "${qjs_dir}/dtoa.c"
    "${qjs_dir}/libregexp.c" "${qjs_dir}/libunicode.c")
find_package(Threads REQUIRED)
add_library(domiro_quickjs STATIC ${qjs_sources})
target_include_directories(domiro_quickjs PUBLIC "${qjs_dir}")
target_compile_definitions(domiro_quickjs PRIVATE QUICKJS_NG_BUILD _GNU_SOURCE)
target_link_libraries(domiro_quickjs PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
if(WIN32)
    target_compile_definitions(domiro_quickjs PRIVATE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0601 _CRT_SECURE_NO_WARNINGS)
else()
    target_link_libraries(domiro_quickjs PRIVATE m)
endif()
if(MSVC)
    target_compile_options(domiro_quickjs PRIVATE /J
        $<$<C_COMPILER_ID:MSVC>:/experimental:c11atomics>)
else()
    target_compile_options(domiro_quickjs PRIVATE -funsigned-char)
endif()

add_library(domiro_js_host STATIC js_host.c)
target_include_directories(domiro_js_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(domiro_js_host PRIVATE domiro_quickjs)
set_target_properties(domiro_quickjs domiro_js_host PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES)

# A cache pairing is versioned by the actual core and behavior source inputs.
# Do not hash absolute checkout paths, or include CEF in the JS cache format.
file(GLOB qjs_headers CONFIGURE_DEPENDS "${qjs_dir}/*.h")
file(GLOB host_inputs CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/js_host*.h" "${CMAKE_CURRENT_SOURCE_DIR}/js_host*.inc"
    "${CMAKE_CURRENT_SOURCE_DIR}/behavior_*.hpp")
set(fingerprint_inputs ${qjs_sources} "${qjs_dir}/quickjs.c" ${qjs_headers} ${host_inputs}
    "${CMAKE_CURRENT_SOURCE_DIR}/js_host.c" "${CMAKE_CURRENT_SOURCE_DIR}/behavior_run.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/behavior_component.h" "${CMAKE_CURRENT_LIST_FILE}")
list(SORT fingerprint_inputs)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${fingerprint_inputs})
set(identity "${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}/${CMAKE_C_COMPILER_ARCHITECTURE_ID}/${CMAKE_SIZEOF_VOID_P}/${CMAKE_C_BYTE_ORDER}/${CMAKE_C_COMPILER_ID}/${CMAKE_C_COMPILER_VERSION}")
foreach(path IN LISTS fingerprint_inputs)
    file(RELATIVE_PATH relative "${CMAKE_CURRENT_SOURCE_DIR}" "${path}")
    file(SHA256 "${path}" digest)
    string(APPEND identity "\n${relative} ${digest}")
endforeach()
string(SHA256 digest "${identity}")

add_library(domiro_behavior_run STATIC behavior_run.cpp)
target_compile_features(domiro_behavior_run PUBLIC cxx_std_17)
target_compile_definitions(domiro_behavior_run PRIVATE
    "DOMIRO_BEHAVIOR_FINGERPRINT=\"qjs-ng-0.18.0/${digest}/$<CONFIG>\"")
target_link_libraries(domiro_behavior_run PUBLIC domiro_js_host)

add_executable(domiro-behavior behavior_main.cpp)
target_include_directories(domiro-behavior PRIVATE ../runtime-host/vendor)
target_link_libraries(domiro-behavior PRIVATE domiro_behavior_run)
add_library(domiro-behavior-runtime SHARED behavior_component.cpp)
target_link_libraries(domiro-behavior-runtime PRIVATE domiro_behavior_run)
set_target_properties(domiro_quickjs domiro_js_host domiro_behavior_run PROPERTIES POSITION_INDEPENDENT_CODE YES)
set_target_properties(domiro_quickjs domiro_js_host PROPERTIES C_VISIBILITY_PRESET hidden)
set_target_properties(domiro_behavior_run domiro-behavior-runtime PROPERTIES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
if(MSVC)
    set_property(TARGET domiro_quickjs domiro_js_host domiro_behavior_run domiro-behavior domiro-behavior-runtime
        PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
if(MINGW)
    target_link_options(domiro-behavior PRIVATE -static)
    target_link_options(domiro-behavior-runtime PRIVATE -static)
endif()

if(DOMIRO_BUILD_WEB_COMPONENT)
    add_subdirectory(engine/cef)
endif()

if(NOT PROJECT_IS_TOP_LEVEL)
    return()
endif()
install(TARGETS domiro-behavior domiro-behavior-runtime RUNTIME DESTINATION . LIBRARY DESTINATION .)
install(FILES "${qjs_dir}/LICENSE" DESTINATION licenses/domiro-behavior RENAME QuickJS-ng.LICENSE)
install(FILES vendor/ORIGIN.txt DESTINATION licenses/domiro-behavior RENAME QuickJS-ng.ORIGIN)
install(FILES ../runtime-host/vendor/nlohmann-json.LICENSE DESTINATION licenses/domiro-behavior)

include(CTest)
if(BUILD_TESTING OR DOMIRO_BUILD_BEHAVIOR_COST OR DOMIRO_BUILD_BEHAVIOR_GAME_PARITY OR DOMIRO_NATIVE_MOTION_TESTS)
    add_subdirectory(../behavior-session behavior-session)
endif()

if(BUILD_TESTING)
    add_executable(domiro_js_host_test js_host_test.c)
    set_target_properties(domiro_js_host_test PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES)
    target_link_libraries(domiro_js_host_test PRIVATE domiro_js_host)
    if(MSVC)
        set_property(TARGET domiro_js_host_test PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_test(NAME domiro_js_host.behavior COMMAND domiro_js_host_test)
    set_tests_properties(domiro_js_host.behavior PROPERTIES TIMEOUT 10)
    add_test(NAME domiro_behavior.protocol
        COMMAND "${CMAKE_COMMAND}" "-DDRIVER=$<TARGET_FILE:domiro-behavior>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/behavior_protocol_test.cmake")
    set_tests_properties(domiro_behavior.protocol PROPERTIES TIMEOUT 15)

    add_executable(domiro_behavior_component_test behavior_component_test.cpp)
    add_executable(domiro_named_remount_test ../animation/t03_named_remount_test.cpp)
    foreach(t IN ITEMS domiro_behavior_component_test domiro_named_remount_test)
        target_compile_features(${t} PRIVATE cxx_std_17)
        target_link_libraries(${t} PRIVATE domiro_package_verification ${CMAKE_DL_LIBS})
    endforeach()
    add_dependencies(domiro_behavior_component_test domiro-behavior domiro-behavior-runtime)
    target_include_directories(domiro_behavior_component_test PRIVATE ../runtime-host/vendor)
    target_include_directories(domiro_named_remount_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME domiro_behavior.component
        COMMAND "${CMAKE_COMMAND}" "-DDRIVER=$<TARGET_FILE:domiro-behavior>"
            "-DCOMPONENT=$<TARGET_FILE:domiro-behavior-runtime>"
            "-DCLIENT=$<TARGET_FILE:domiro_behavior_component_test>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/behavior_component_test.cmake")
    set_tests_properties(domiro_behavior.component PROPERTIES TIMEOUT 20)
    # Both project targets are already in the same per-configuration output
    # directory; do not copy the library onto itself.
    add_dependencies(domiro_named_remount_test domiro-behavior-runtime)
    add_test(NAME domiro_behavior.named_remount COMMAND domiro_named_remount_test)
    set_tests_properties(domiro_behavior.named_remount PROPERTIES TIMEOUT 10)
endif()
