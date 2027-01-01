# SPDX-License-Identifier: Apache-2.0
# Solar system (SDL3 + sdl3webgpu + RhiForge WebGPU). SDL3 and sdl3webgpu come from external/
# when present, otherwise they are downloaded.
include(FetchContent)

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON  CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(_external "${PROJECT_SOURCE_DIR}/external")

if(NOT TARGET SDL3::SDL3)
    if(EXISTS "${_external}/SDL3/CMakeLists.txt")
        add_subdirectory("${_external}/SDL3" external-sdl3 EXCLUDE_FROM_ALL)
        set(_sdl_dir "${_external}/SDL3")
    else()
        FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                                  GIT_TAG release-3.2.0 GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(SDL3)
        set(_sdl_dir "${sdl3_SOURCE_DIR}")
    endif()
endif()

set(_s3w "${_external}/sdl3webgpu")
if(NOT EXISTS "${_s3w}/sdl3webgpu.c")
    # SOURCE_SUBDIR points nowhere on purpose: only the sources are wanted, not its CMakeLists.
    FetchContent_Declare(sdl3webgpu GIT_REPOSITORY https://github.com/eliemichel/sdl3webgpu.git
                                    GIT_TAG 4fa9d70935e41c075f664b231ee10a64262a8ac7 SOURCE_SUBDIR none)
    FetchContent_MakeAvailable(sdl3webgpu)
    set(_s3w "${sdl3webgpu_SOURCE_DIR}")
endif()

# Releases of sdl3webgpu lag behind Emscripten's WebGPU names. In the browser, test-compile it first;
# without it the RHI builds the canvas surface itself.
set(_use_s3w ON)
if(EMSCRIPTEN)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    try_compile(RHIFORGE_SDL3WEBGPU_COMPILES "${CMAKE_CURRENT_BINARY_DIR}/sdl3webgpu_probe"
        "${_s3w}/sdl3webgpu.c"
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${_sdl_dir}/include\;${_s3w}"
        COMPILE_DEFINITIONS --use-port=emdawnwebgpu
        OUTPUT_VARIABLE _probe_log)
    set(_use_s3w ${RHIFORGE_SDL3WEBGPU_COMPILES})
endif()

add_executable(solar_system main.cpp)
target_compile_features(solar_system PRIVATE cxx_std_20)
target_link_libraries(solar_system PRIVATE RhiForge::rhi SDL3::SDL3 webgpu)
target_include_directories(solar_system PRIVATE "${PROJECT_SOURCE_DIR}/examples/common")
include("${PROJECT_SOURCE_DIR}/cmake/RhiSlangShaders.cmake")
rhiforge_slang_shader(solar_system SolarShaderPack "${CMAKE_CURRENT_SOURCE_DIR}/solar_system.slang" vertexMain fragmentMain)

if(_use_s3w)
    target_sources(solar_system PRIVATE "${_s3w}/sdl3webgpu.c")
    target_include_directories(solar_system PRIVATE "${_s3w}")
    target_compile_definitions(solar_system PRIVATE RHIFORGE_HAS_SDL3WEBGPU=1)
    message(STATUS "solar_system: surface from sdl3webgpu")
else()
    message(STATUS "solar_system: sdl3webgpu does not compile with this emdawnwebgpu - using the RHI's canvas surface")
endif()

if(EMSCRIPTEN)
    set_target_properties(solar_system PROPERTIES SUFFIX ".html")
    set_property(TARGET solar_system APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shell.html")
    target_link_options(solar_system PRIVATE
        "SHELL:--shell-file \"${CMAKE_CURRENT_SOURCE_DIR}/shell.html\""
        -sENVIRONMENT=web
        -sALLOW_MEMORY_GROWTH=1
        -sSTACK_SIZE=1048576
        -sASYNCIFY -sASYNCIFY_STACK_SIZE=65536)   # the device constructor waits for the browser

    # cmake --build build-web --target serve  ->  http://localhost:8080/solar_system.html
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_custom_target(serve
            COMMAND ${Python3_EXECUTABLE} -m http.server 8080 --directory $<TARGET_FILE_DIR:solar_system>
            DEPENDS solar_system USES_TERMINAL VERBATIM)
    endif()
else()
    rhiforge_copy_runtime(solar_system)
endif()
