cmake_minimum_required(VERSION 3.21)
project(domiro_behavior_session LANGUAGES C CXX)

option(DOMIRO_BUILD_BEHAVIOR_COST "Build the B03 scene-session cost harness" OFF)
option(DOMIRO_BUILD_BEHAVIOR_GAME_PARITY "Build the B02 two-pet fixed-step fixture" OFF)
if((DOMIRO_BUILD_BEHAVIOR_COST OR DOMIRO_BUILD_BEHAVIOR_GAME_PARITY) AND NOT TARGET domiro-behavior)
    # The compiler and runtime are only needed by the opt-in script fixtures.
    # Normal engine-free Host and Player builds never enter js-host here.
    add_subdirectory(../js-host js-host EXCLUDE_FROM_ALL)
endif()

if(NOT TARGET domiro_package_verification)
    add_subdirectory(../package-verification package-verification)
endif()
if(NOT TARGET domiro_native_behavior)
    add_subdirectory(../native-behavior native-behavior)
endif()

add_library(domiro_native_motion STATIC native_motion.cpp)
target_include_directories(domiro_native_motion PUBLIC . PRIVATE ../js-host)
target_compile_features(domiro_native_motion PUBLIC cxx_std_17)
target_link_libraries(domiro_native_motion PUBLIC domiro_native_behavior PRIVATE domiro_package_verification)

find_package(Threads REQUIRED)
add_library(domiro_bytecode_cache STATIC bytecode_cache.cpp)
target_include_directories(domiro_bytecode_cache PUBLIC . PRIVATE ../js-host)
target_compile_features(domiro_bytecode_cache PUBLIC cxx_std_17)
target_link_libraries(domiro_bytecode_cache PRIVATE domiro_package_verification Threads::Threads ${CMAKE_DL_LIBS})
if(WIN32)
    target_compile_definitions(domiro_bytecode_cache PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0602)
    target_link_libraries(domiro_bytecode_cache PRIVATE advapi32 bcrypt userenv)
endif()

# Install from the developer toolchain only; never copy this to an app bundle.
add_executable(domiro-prepare-behavior-cache EXCLUDE_FROM_ALL prepare_behavior_cache.cpp)
target_link_libraries(domiro-prepare-behavior-cache PRIVATE domiro_bytecode_cache)
if(MINGW)
    target_link_options(domiro-prepare-behavior-cache PRIVATE -municode)
endif()

# Keep the standalone cache fixture for explicitly supplied test binaries.
# This does not build or install a Linux engine.
set(DOMIRO_BYTECODE_TEST_INSTALL "" CACHE PATH "Prebuilt fixture compiler and runtime for the Linux disposable-account cache test")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND DOMIRO_BYTECODE_TEST_INSTALL)
    enable_testing()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(domiro-bytecode-cache-test bytecode_cache_test.cpp)
    target_link_libraries(domiro-bytecode-cache-test PRIVATE domiro_bytecode_cache ${CMAKE_DL_LIBS})
    add_dependencies(domiro-bytecode-cache-test domiro-prepare-behavior-cache)
    add_test(NAME authenticated-behavior-cache COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/bytecode_cache_test.py
        $<TARGET_FILE:domiro-bytecode-cache-test> $<TARGET_FILE:domiro-prepare-behavior-cache> "${DOMIRO_BYTECODE_TEST_INSTALL}")
    set_tests_properties(authenticated-behavior-cache PROPERTIES TIMEOUT 90)
endif()

option(DOMIRO_NATIVE_MOTION_TESTS "Build the native motion integration fixture" OFF)
set(DOMIRO_NATIVE_MOTION_TEST_RUNTIME "" CACHE FILEPATH "Optional prebuilt behavior runtime for the mixed native-motion fixture")
if(DOMIRO_NATIVE_MOTION_TESTS)
    enable_testing()
    add_library(domiro-motion-fixture MODULE native_motion_fixture.c)
    target_compile_definitions(domiro-motion-fixture PRIVATE DOMIRO_FRAME_BUILD_MODULE)
    target_include_directories(domiro-motion-fixture PRIVATE ../native-behavior/include)
    set_target_properties(domiro-motion-fixture PROPERTIES C_VISIBILITY_PRESET hidden)
    if(MSVC)
        set_property(TARGET domiro-motion-fixture PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_executable(domiro-native-motion-test native_motion_test.cpp)
    target_link_libraries(domiro-native-motion-test PRIVATE domiro_native_motion domiro_package_verification)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME native-motion-direct COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/native_motion_test.py
        $<TARGET_FILE:domiro-native-motion-test> $<TARGET_FILE:domiro-motion-fixture>)
    if(DOMIRO_NATIVE_MOTION_TEST_RUNTIME)
        get_filename_component(motion_runtime "${DOMIRO_NATIVE_MOTION_TEST_RUNTIME}" REALPATH)
        if(NOT EXISTS "${motion_runtime}" OR IS_DIRECTORY "${motion_runtime}")
            message(FATAL_ERROR "DOMIRO_NATIVE_MOTION_TEST_RUNTIME must point to the fixture's behavior runtime file.")
        endif()
    elseif(TARGET domiro-behavior-runtime)
        set(motion_runtime "$<TARGET_FILE:domiro-behavior-runtime>")
        add_dependencies(domiro-native-motion-test domiro-behavior-runtime)
    endif()
    if(motion_runtime)
        add_test(NAME native-motion-mixed COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/native_motion_test.py
            $<TARGET_FILE:domiro-native-motion-test> $<TARGET_FILE:domiro-motion-fixture> "${motion_runtime}")
    endif()
endif()

if(DOMIRO_BUILD_BEHAVIOR_COST)
    add_library(domiro-cost-c MODULE cost_native.c)
    add_library(domiro-cost-cpp MODULE cost_native_cpp.cpp)
    foreach(t IN ITEMS domiro-cost-c domiro-cost-cpp)
        target_include_directories(${t} PRIVATE ../native-behavior/include)
        target_compile_definitions(${t} PRIVATE DOMIRO_FRAME_BUILD_MODULE)
        set_target_properties(${t} PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
        if(MSVC)
            set_property(TARGET ${t} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        endif()
    endforeach()
    set(cost_dir "${CMAKE_CURRENT_BINARY_DIR}/cost/$<CONFIG>")
    add_custom_command(OUTPUT "${cost_dir}/cost_fixture.hpp"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${cost_dir}"
        COMMAND ${CMAKE_COMMAND} "-DDRIVER=$<TARGET_FILE:domiro-behavior>"
            "-DMODULE_C=$<TARGET_FILE:domiro-cost-c>" "-DMODULE_CPP=$<TARGET_FILE:domiro-cost-cpp>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/cost_workload.json"
            "-DOUTPUT=${cost_dir}/cost_fixture.hpp" -P "${CMAKE_CURRENT_SOURCE_DIR}/cost_embed.cmake"
        DEPENDS domiro-behavior domiro-cost-c domiro-cost-cpp cost_workload.json cost_embed.cmake
        VERBATIM)
    add_executable(domiro-behavior-cost behavior_cost.cpp "${cost_dir}/cost_fixture.hpp")
    target_compile_features(domiro-behavior-cost PRIVATE cxx_std_17)
    target_include_directories(domiro-behavior-cost PRIVATE "${cost_dir}" ../js-host)
    target_link_libraries(domiro-behavior-cost PRIVATE domiro_native_motion domiro_package_verification domiro_native_behavior ${CMAKE_DL_LIBS})
    set_target_properties(domiro-behavior-cost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${cost_dir}/bin")
    if(WIN32)
        target_link_libraries(domiro-behavior-cost PRIVATE psapi)
    endif()
    add_custom_target(domiro-behavior-cost-report
        COMMAND ${CMAKE_COMMAND} "-DBENCH=$<TARGET_FILE:domiro-behavior-cost>"
            "-DMODULE_C=$<TARGET_FILE:domiro-cost-c>" "-DMODULE_CPP=$<TARGET_FILE:domiro-cost-cpp>"
            "-DCOMPONENT=$<TARGET_FILE:domiro-behavior-runtime>" "-DOUTPUT=${cost_dir}/observations.json"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cost_report.cmake"
        DEPENDS domiro-behavior-cost domiro-behavior-runtime VERBATIM)
endif()

if(DOMIRO_BUILD_BEHAVIOR_GAME_PARITY)
    add_library(domiro-game-c MODULE parity_game.c)
    add_library(domiro-game-cpp MODULE parity_game_cpp.cpp)
    foreach(t IN ITEMS domiro-game-c domiro-game-cpp)
        target_include_directories(${t} PRIVATE ../native-behavior/include)
        target_compile_definitions(${t} PRIVATE DOMIRO_FRAME_BUILD_MODULE)
        set_target_properties(${t} PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
        if(MSVC)
            set_property(TARGET ${t} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        endif()
    endforeach()
    set(game_dir "${CMAKE_CURRENT_BINARY_DIR}/game/$<CONFIG>")
    add_custom_command(OUTPUT "${game_dir}/parity_game_inputs.hpp"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${game_dir}"
        COMMAND ${CMAKE_COMMAND} "-DDRIVER=$<TARGET_FILE:domiro-behavior>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/parity_game.js" "-DOUTPUT=${game_dir}/parity_game_inputs.hpp"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/parity_game_embed.cmake"
        DEPENDS domiro-behavior domiro-game-c domiro-game-cpp parity_game.js parity_game_embed.cmake VERBATIM)
    add_executable(domiro-game-parity parity_game_test.cpp "${game_dir}/parity_game_inputs.hpp")
    add_dependencies(domiro-game-parity domiro-behavior-runtime)
    target_compile_features(domiro-game-parity PRIVATE cxx_std_17)
    target_include_directories(domiro-game-parity PRIVATE "${game_dir}" ../js-host)
    target_link_libraries(domiro-game-parity PRIVATE domiro_native_behavior domiro_package_verification ${CMAKE_DL_LIBS})
    set_target_properties(domiro-game-parity PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${game_dir}/bin")
    set(parity_args "-DDRIVER=$<TARGET_FILE:domiro-game-parity>"
        "-DMODULE_C=$<TARGET_FILE:domiro-game-c>" "-DMODULE_CPP=$<TARGET_FILE:domiro-game-cpp>"
        "-DCOMPONENT=$<TARGET_FILE:domiro-behavior-runtime>" "-DOUTPUT=${game_dir}/trajectory.json"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/parity_game_report.cmake")
    add_custom_target(domiro-game-parity-report
        COMMAND ${CMAKE_COMMAND} ${parity_args}
        DEPENDS domiro-game-parity VERBATIM)
    if(NOT DEFINED BUILD_TESTING OR BUILD_TESTING)
        enable_testing()
        add_test(NAME domiro_behavior.game_parity COMMAND ${CMAKE_COMMAND} ${parity_args})
        set_tests_properties(domiro_behavior.game_parity PROPERTIES TIMEOUT 30)
    endif()
endif()
