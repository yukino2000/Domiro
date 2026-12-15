cmake_minimum_required(VERSION 3.16)
project(DomiroKernelTests LANGUAGES CXX)
include(CTest)
set(ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)
if(KERNEL STREQUAL "dynamics")
  set(SOURCES ${ROOT}/dynamics/local_skeleton.cpp ${ROOT}/dynamics/joint_chain.cpp
    ${ROOT}/animation/skeleton_animation.cpp ${ROOT}/dynamics/local_skeleton_tests.cpp)
  add_executable(domiro-rig-check ${ROOT}/dynamics/rig_joints.cpp ${ROOT}/dynamics/animated_rig.cpp ${ROOT}/dynamics/rig_joints_tests.cpp ${ROOT}/animation/skeleton_animation.cpp)
  target_compile_features(domiro-rig-check PRIVATE cxx_std_17)
  add_test(NAME rig-joint-constraints COMMAND domiro-rig-check)
  add_executable(domiro-grip-check
    ${ROOT}/dynamics/interactive_rig_tests.cpp ${ROOT}/dynamics/interactive_rig.cpp
    ${ROOT}/dynamics/rig_joints.cpp ${ROOT}/dynamics/animated_rig.cpp
    ${ROOT}/dynamics/joint_chain.cpp ${ROOT}/dynamics/local_skeleton.cpp
    ${ROOT}/animation/skeleton_animation.cpp ${ROOT}/animation/pose_assets.cpp
    ${ROOT}/animation/two_bone_ik.cpp ${ROOT}/runtime/render.cpp)
  target_include_directories(domiro-grip-check PRIVATE ${ROOT}/runtime ${ROOT}/runtime-host ${ROOT}/runtime-host/vendor ${ROOT}/animation)
  target_compile_features(domiro-grip-check PRIVATE cxx_std_17)
  add_test(NAME interactive-grip-composition COMMAND domiro-grip-check)
elseif(KERNEL STREQUAL "runtime-actions")
  set(SOURCES ${ROOT}/runtime-actions/action_engine.cpp ${ROOT}/runtime-actions/action_engine_test.cpp)
else()
  message(FATAL_ERROR "Specify -DKERNEL=dynamics or runtime-actions")
endif()
add_executable(domiro-kernel-check ${SOURCES})
target_compile_features(domiro-kernel-check PRIVATE cxx_std_17)
add_test(NAME ${KERNEL} COMMAND domiro-kernel-check)
