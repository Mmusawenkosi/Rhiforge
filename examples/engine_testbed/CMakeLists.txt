# SPDX-License-Identifier: Apache-2.0
# RhiForge Testbed. SDL3 comes from external/SDL3 when present, otherwise it is downloaded.
option(TESTBED_WITH_SDL "Build the testbed window (OFF = headless only)" ON)

if((NOT EMSCRIPTEN AND NOT RHI_BACKEND_SOFTWARE) OR RHIFORGE_BUILD_SHARED OR RHI_BUILD_SHARED)
    message(FATAL_ERROR "The testbed needs RHI_BACKEND_SOFTWARE=ON and a static rhi library")
endif()

add_executable(testbed main.cpp render/Shaders.cpp render/Overlay.cpp scenes/ClearTriangle.cpp scenes/Registry.cpp scenes/Workloads.cpp profile/Profiler.cpp
                       test/Image.cpp test/TestRunner.cpp test/InternalChecks.cpp)
target_compile_features(testbed PRIVATE cxx_std_20)
if(NOT RHIFORGE_BUILD_SLANG_COMPILER AND NOT RHI_SLANGC)
    message(FATAL_ERROR "The testbed's shaders are Slang: add -DRHIFORGE_BUILD_SLANG_COMPILER=ON (or -DRHI_SLANGC=<host rhi_slangc>)")
endif()
include("${PROJECT_SOURCE_DIR}/cmake/RhiSlangShaders.cmake")
rhiforge_slang_shader(testbed kTestbedPack "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/triangle.slang" vertexMain fragmentMain)
target_include_directories(testbed PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(testbed PRIVATE RhiForge::rhi)
target_compile_definitions(testbed PRIVATE TESTBED_REFERENCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/references")

if(TESTBED_WITH_SDL)
    if(NOT TARGET SDL3::SDL3)
        set(SDL_SHARED OFF CACHE BOOL "" FORCE)
        set(SDL_STATIC ON CACHE BOOL "" FORCE)
        set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
        set(_sdl "${PROJECT_SOURCE_DIR}/external/SDL3")
        if(EXISTS "${_sdl}/CMakeLists.txt")
            message(STATUS "testbed: SDL3 from ${_sdl}")
            add_subdirectory("${_sdl}" external-sdl3 EXCLUDE_FROM_ALL)
        else()
            include(FetchContent)
            FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                                      GIT_TAG release-3.2.0 GIT_SHALLOW TRUE)
            FetchContent_MakeAvailable(SDL3)
        endif()
    endif()
    target_sources(testbed PRIVATE platform/PlatformSdl.cpp)
    target_link_libraries(testbed PRIVATE SDL3::SDL3)
else()
    target_sources(testbed PRIVATE platform/PlatformNone.cpp)
endif()
rhiforge_copy_runtime(testbed)

if(EMSCRIPTEN)
    # Open testbed.html?scene=draws&backend=webgpu
    set_target_properties(testbed PROPERTIES SUFFIX ".html")
    set_property(TARGET testbed APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/web/args.js")
    target_link_options(testbed PRIVATE "SHELL:--pre-js \"${CMAKE_CURRENT_SOURCE_DIR}/web/args.js\""
        -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576 -sASYNCIFY -sASYNCIFY_STACK_SIZE=65536)
    return()
endif()

# Smoke tests: no window, no GPU.
foreach(_backend null software)
    add_test(NAME testbed.${_backend} COMMAND testbed --headless --backend ${_backend} --frames 30 --validation)
endforeach()

# Golden images. The second test damages one pixel and passes only if the comparison reports it.
add_test(NAME testbed.golden COMMAND testbed --test all --backend software
                                     --out "${CMAKE_CURRENT_BINARY_DIR}/golden")
add_test(NAME testbed.golden_detects_damage COMMAND testbed --test all --backend software --corrupt-pixel
                                     --out "${CMAKE_CURRENT_BINARY_DIR}/damaged")
set_tests_properties(testbed.golden_detects_damage PROPERTIES PASS_REGULAR_EXPRESSION "FAIL clear_triangle: 1 pixels differ")
