cmake_minimum_required(VERSION 3.16)
file(MAKE_DIRECTORY "${WORK}")
set(mesh "${WORK}/mesh.txt")
set(output "${WORK}/frame.tga")
set(vs "${WORK}/custom.vert")
set(fs "${WORK}/custom.frag")
set(magic "DOMIRO_TRIANGLES 1\n")
set(flat "-1 -1 0 1 -1 0 0 1 0\n")
set(tilt "-1 -1 6 1 -1 -6 0 1 0\n")

# The query's software opt-in only exposes the available driver; the draw below
# independently verifies that rendering without opt-in is rejected.
execute_process(COMMAND "${RENDERER}" --gpu-info --gpu-backend opengl --allow-software-gl
    RESULT_VARIABLE rc OUTPUT_VARIABLE device ERROR_VARIABLE error TIMEOUT 20)
if(NOT rc STREQUAL "0" OR NOT device MATCHES "backend=opengl\ninterface=(WGL|EGL[^\n]*)\nvendor=[^\n]+\nrenderer=[^\n]+\nversion=[^\n]+\nknown_software=(yes|no)")
    message(FATAL_ERROR "OpenGL device query failed: ${rc} ${device} ${error}")
endif()
message(STATUS "OpenGL integration device:\n${device}")
set(flags --gpu --gpu-backend opengl)
if(device MATCHES "known_software=yes")
    file(WRITE "${mesh}" "${magic}${flat}")
    file(REMOVE "${output}")
    execute_process(COMMAND "${RENDERER}" ${flags} "${mesh}" "${output}" 64 48
        RESULT_VARIABLE rc ERROR_VARIABLE error TIMEOUT 20)
    if(NOT rc STREQUAL "1" OR NOT error MATCHES "driver is software" OR EXISTS "${output}")
        message(FATAL_ERROR "explicit GPU silently accepted software GL: ${rc}: ${error}")
    endif()
endif()
if(ALLOW_SOFTWARE)
    list(APPEND flags --allow-software-gl)
endif()

function(run geometry)
    file(WRITE "${mesh}" "${magic}${geometry}")
    file(REMOVE "${output}")
    execute_process(COMMAND "${RENDERER}" ${flags} ${ARGN} "${mesh}" "${output}" 64 48
        RESULT_VARIABLE rc ERROR_VARIABLE error TIMEOUT 20)
    if(NOT rc STREQUAL "0")
        message(FATAL_ERROR "OpenGL readback failed: ${rc} ${error}")
    endif()
    file(READ "${output}" actual HEX)
    string(SUBSTRING "${actual}" 0 36 header)
    string(LENGTH "${actual}" length)
    if(NOT header STREQUAL "000002000000000000000000400030002028" OR NOT length EQUAL 24612)
        message(FATAL_ERROR "unexpected RGBA framebuffer export")
    endif()
    set(image "${actual}" PARENT_SCOPE)
endfunction()

function(pixel x y expected)
    math(EXPR offset "2 * (18 + (${y} * 64 + ${x}) * 4)")
    string(SUBSTRING "${image}" ${offset} 8 got)
    if(NOT got MATCHES "^${expected}$")
        message(FATAL_ERROR "OpenGL pixel ${x},${y}: expected ${expected}, got ${got}")
    endif()
endfunction()

run("${flat}${tilt}")
pixel(0 0 "00000000")
pixel(24 32 "6f4625ff")
pixel(40 32 "f0c064ff")
pixel(32 8 "f0c064ff")
pixel(24 8 "00000000")
set(front "${image}")
run("${tilt}${flat}")
if(NOT front STREQUAL image)
    message(FATAL_ERROR "crossing geometry failed order-independent depth testing")
endif()
run("")
string(SUBSTRING "${image}" 36 -1 pixels)
if(pixels MATCHES "[^0]")
    message(FATAL_ERROR "empty framebuffer must be transparent black")
endif()

# Move vertices off their CPU-reference positions and emit non-premultiplied RGBA.
file(WRITE "${vs}" [=[#version 330 core
layout(location = 0) in vec3 position;
void main() { gl_Position = vec4(position * 0.5 + vec3(0.5, 0.0, 0.0), 1.0); }
]=])
file(WRITE "${fs}" [=[#version 330 core
layout(location = 0) out vec4 outColor;
void main() { outColor = vec4(1.0, 0.25, 0.0, 0.5); }
]=])
run("${flat}" --trusted-shaders "${vs}" "${fs}")
# Normalized 8-bit stores can round exactly half-way alpha in either direction.
pixel(48 25 "0040ff(7f|80)")
pixel(29 25 "00000000")

file(WRITE "${fs}" "#version 330 core\nthis_is_not_valid_glsl\n")
file(REMOVE "${output}")
execute_process(COMMAND "${RENDERER}" ${flags} --trusted-shaders "${vs}" "${fs}" "${mesh}" "${output}" 64 48
    RESULT_VARIABLE rc ERROR_VARIABLE error TIMEOUT 20)
if(NOT rc STREQUAL "1" OR NOT error MATCHES "fragment GLSL compilation failed" OR EXISTS "${output}")
    message(FATAL_ERROR "invalid shader silently fell back or wrote a frame: ${rc}: ${error}")
endif()
