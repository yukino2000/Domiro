cmake_minimum_required(VERSION 3.16)
file(MAKE_DIRECTORY "${WORK}")
set(input "${WORK}/triangle.tri")
file(WRITE "${input}" "DOMIRO_TRIANGLES 1\n-1 -1 0 1 -1 0 0 1 0\n")
file(REMOVE "${WORK}/nonexistent-vulkan-icd.json")
set(gl_flags)
if(ALLOW_SOFTWARE_GL)
    list(APPEND gl_flags --allow-software-gl)
endif()
set(no_icd "${CMAKE_COMMAND}" -E env
    "VK_DRIVER_FILES=${WORK}/nonexistent-vulkan-icd.json"
    "VK_ICD_FILENAMES=${WORK}/nonexistent-vulkan-icd.json")

function(check_frame name requested expected reason)
    set(output "${WORK}/${name}.tga")
    file(REMOVE "${output}")
    execute_process(COMMAND ${ARGN} "${RENDERER}" --gpu --gpu-backend "${requested}"
        "${input}" "${output}" 64 48 RESULT_VARIABLE rc ERROR_VARIABLE report TIMEOUT 30)
    if(NOT rc STREQUAL "0" OR NOT EXISTS "${output}" OR
       NOT report MATCHES "(^|\n)backend=${expected}\n" OR
       NOT report MATCHES "(^|\n)fallback_reason=${reason}\n")
        message(FATAL_ERROR "${name}: expected ${expected}/${reason}, got ${rc}, ${report}")
    endif()
    if(expected STREQUAL "vulkan" AND NOT report MATCHES "(^|\n)known_software=no\n")
        message(FATAL_ERROR "${name} selected software Vulkan")
    endif()
    file(READ "${output}" actual HEX)
    math(EXPR center_alpha_offset "2 * (18 + (24 * 64 + 32) * 4 + 3)")
    string(SUBSTRING "${actual}" ${center_alpha_offset} 2 center_alpha)
    string(SUBSTRING "${actual}" 42 2 corner_alpha)
    if(NOT center_alpha STREQUAL "ff" OR NOT corner_alpha STREQUAL "00")
        message(FATAL_ERROR "${name} did not draw an opaque triangle over a transparent background")
    endif()
    file(SHA256 "${output}" hash)
    set("${name}_sha" "${hash}" PARENT_SCOPE)
    message(STATUS "${name}: ${report}")
endfunction()

if(VULKAN)
    check_frame(auto_hardware auto vulkan "")
    check_frame(explicit_vulkan vulkan vulkan "")
    if(NOT auto_hardware_sha STREQUAL explicit_vulkan_sha)
        message(FATAL_ERROR "automatic and pinned hardware Vulkan produced different frames")
    endif()
endif()

# Force absence of an ICD only in child processes. On GL-only builds the
# compile-time unavailability path is exercised with the same commands.
set(output "${WORK}/must-not-exist.tga")
file(REMOVE "${output}")
execute_process(COMMAND ${no_icd} "${RENDERER}" --gpu --gpu-backend vulkan
    "${input}" "${output}" 64 48 RESULT_VARIABLE rc ERROR_VARIABLE error TIMEOUT 30)
if(NOT rc STREQUAL "1" OR EXISTS "${output}" OR error MATCHES "backend=opengl")
    message(FATAL_ERROR "pinned unavailable Vulkan did not fail closed: ${rc}, ${error}")
endif()

if(OPENGL)
    set(output "${WORK}/explicit_gl.tga")
    file(REMOVE "${output}")
    execute_process(COMMAND "${RENDERER}" --gpu --gpu-backend opengl ${gl_flags} "${input}" "${output}" 64 48
        RESULT_VARIABLE rc ERROR_VARIABLE report TIMEOUT 30)
    if(NOT rc STREQUAL "0" OR NOT EXISTS "${output}" OR NOT report MATCHES "backend=opengl\n" OR
       NOT report MATCHES "fallback_reason=\n")
        message(FATAL_ERROR "pinned OpenGL failed: ${rc}, ${report}")
    endif()
    file(SHA256 "${output}" explicit_gl_sha)
    set(output "${WORK}/auto_fallback.tga")
    file(REMOVE "${output}")
    execute_process(COMMAND ${no_icd} "${RENDERER}" --gpu ${gl_flags} "${input}" "${output}" 64 48
        RESULT_VARIABLE rc ERROR_VARIABLE report TIMEOUT 30)
    if(NOT rc STREQUAL "0" OR NOT EXISTS "${output}" OR NOT report MATCHES "backend=opengl\n" OR
       NOT report MATCHES "fallback_reason=vulkan_(platform_unavailable|no_hardware)\n")
        message(FATAL_ERROR "automatic fallback did not report actual OpenGL and Vulkan unavailability: ${rc}, ${report}")
    endif()
    file(SHA256 "${output}" fallback_sha)
    if(NOT fallback_sha STREQUAL explicit_gl_sha)
        message(FATAL_ERROR "automatic fallback did not produce the pinned OpenGL frame")
    endif()
    message(STATUS "auto_fallback: ${report}")
endif()
