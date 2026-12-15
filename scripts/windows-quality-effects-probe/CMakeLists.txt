# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)
project(DomiroWindowsQualityEffectsProbe LANGUAGES CXX)
if(NOT WIN32)
  message(FATAL_ERROR "Windows required")
endif()
set(BUILD_TESTING OFF CACHE BOOL "Skip production test targets in fixture build")
set(root "${CMAKE_CURRENT_LIST_DIR}/../..")
add_subdirectory("${root}/player" player EXCLUDE_FROM_ALL)
add_executable(domiro-windows-quality-effects-probe probe.cpp
  "${root}/runtime/render.cpp" "${root}/runtime/scene.cpp"
  "${root}/dynamics/interactive_rig.cpp" "${root}/dynamics/rig_joints.cpp" "${root}/dynamics/animated_rig.cpp"
  "${root}/dynamics/local_skeleton.cpp" "${root}/dynamics/joint_chain.cpp")
include("${root}/runtime/gpu_backends.cmake")
domiro_target_enable_gpu(domiro-windows-quality-effects-probe)
target_compile_features(domiro-windows-quality-effects-probe PRIVATE cxx_std_17)
target_compile_definitions(domiro-windows-quality-effects-probe PRIVATE UNICODE _UNICODE NOMINMAX)
target_include_directories(domiro-windows-quality-effects-probe PRIVATE
  "${root}/player" "${root}/runtime" "${root}/runtime-host" "${root}/runtime-host/vendor")
target_link_libraries(domiro-windows-quality-effects-probe PRIVATE domiro_run_host domiro_package_verification
  domiro_pose_assets domiro_run_registration domiro_native_motion domiro_bytecode_cache domiro_panel_win32
  user32 gdi32)
if(MINGW)
  target_link_options(domiro-windows-quality-effects-probe PRIVATE -municode)
endif()
