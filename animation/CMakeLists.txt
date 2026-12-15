# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)
project(DomiroAnimation LANGUAGES CXX)

add_library(domiro_animation STATIC skeleton_animation.cpp)
target_include_directories(domiro_animation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(domiro_animation PUBLIC cxx_std_17)
set_target_properties(domiro_animation PROPERTIES CXX_EXTENSIONS OFF)

add_library(domiro_pose_assets STATIC pose_assets.cpp two_bone_ik.cpp property_clip.cpp)
target_link_libraries(domiro_pose_assets PUBLIC domiro_animation)
set_target_properties(domiro_pose_assets PROPERTIES CXX_EXTENSIONS OFF)

add_executable(domiro-pose pose_main.cpp)
target_link_libraries(domiro-pose PRIVATE domiro_pose_assets)
# Reuse the existing MIT nlohmann/json copy and its separate license notice.
set(DOMIRO_JSON_VENDOR "${CMAKE_CURRENT_SOURCE_DIR}/../runtime-host/vendor")
target_include_directories(domiro_pose_assets SYSTEM PRIVATE "${DOMIRO_JSON_VENDOR}")
target_include_directories(domiro-pose SYSTEM PRIVATE "${DOMIRO_JSON_VENDOR}")
set_target_properties(domiro-pose PROPERTIES CXX_EXTENSIONS OFF)
if(MINGW)
    target_link_options(domiro-pose PRIVATE -municode)
endif()
install(TARGETS domiro-pose RUNTIME DESTINATION bin)
install(FILES "${DOMIRO_JSON_VENDOR}/nlohmann-json.LICENSE" DESTINATION share/licenses/domiro-pose)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(CTest)
endif()
if(BUILD_TESTING)
    add_executable(domiro_animation_tests skeleton_animation_test.cpp)
    target_link_libraries(domiro_animation_tests PRIVATE domiro_animation)
    set_target_properties(domiro_animation_tests PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME domiro_animation_tests COMMAND domiro_animation_tests)

    add_executable(domiro_pose_assets_tests pose_assets_test.cpp)
    target_link_libraries(domiro_pose_assets_tests PRIVATE domiro_pose_assets)
    set_target_properties(domiro_pose_assets_tests PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME domiro_pose_assets_tests COMMAND domiro_pose_assets_tests)

    add_executable(domiro_property_clip_tests property_clip_test.cpp)
    target_link_libraries(domiro_property_clip_tests PRIVATE domiro_pose_assets)
    set_target_properties(domiro_property_clip_tests PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME domiro_property_clip_tests COMMAND domiro_property_clip_tests)

    add_executable(domiro_animation_graph_tests animation_graph_test.cpp)
    target_link_libraries(domiro_animation_graph_tests PRIVATE domiro_pose_assets)
    set_target_properties(domiro_animation_graph_tests PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME domiro_animation_graph_tests COMMAND domiro_animation_graph_tests
             "${CMAKE_CURRENT_SOURCE_DIR}/example/graph.pose.json")

    add_executable(domiro_runtime_pose_controls_tests runtime_pose_controls_test.cpp
        ../dynamics/interactive_rig.cpp ../dynamics/rig_joints.cpp ../dynamics/animated_rig.cpp
        ../dynamics/local_skeleton.cpp ../dynamics/joint_chain.cpp ../runtime/render.cpp)
    target_include_directories(domiro_runtime_pose_controls_tests PRIVATE
        ../runtime ../runtime-host ../ui-panel ../ui-layout/include "${DOMIRO_JSON_VENDOR}")
    if(WIN32)
        target_compile_definitions(domiro_runtime_pose_controls_tests PRIVATE NOMINMAX)
    endif()
    target_link_libraries(domiro_runtime_pose_controls_tests PRIVATE domiro_pose_assets)
    set_target_properties(domiro_runtime_pose_controls_tests PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME domiro_runtime_pose_controls_tests COMMAND domiro_runtime_pose_controls_tests
             "${CMAKE_CURRENT_BINARY_DIR}/runtime-pose-controls-$<CONFIG>")
    add_test(NAME domiro_shader_host_tracks_tests COMMAND domiro_runtime_pose_controls_tests
             "${CMAKE_CURRENT_BINARY_DIR}/shader-host-tracks-$<CONFIG>" --shader-host-tracks)
endif()
