# SPDX-License-Identifier: Apache-2.0
#
# Rhiforge - a render hardware interface for C++20: one API over Vulkan, Direct3D 12 / 11,
# OpenGL / OpenGL ES, WebGL 1 and WebGPU, plus the always-there Software (CPU rasterizer) and
# Null (headless) backends. This is the top-level CMakeLists of the STANDALONE library; the
# whole build (library target `rhi`, alias RhiForge::rhi, tests, install) is in this file.
#
#   cmake -S . -B build && cmake --build build        # configure + build library, tests, examples
#   ctest --test-dir build                            # run the unit tests
#
#   add_subdirectory(path/to/Rhiforge)                # from another project
#   target_link_libraries(app PRIVATE RhiForge::rhi)
#
# Dependencies, per backend:
#   * Vulkan  - the Vulkan SDK: find_package(Vulkan) links Vulkan::Vulkan (headers + loader from
#     the SDK). On Windows the SDK under C:\VulkanSDK is found automatically; setting the
#     VULKAN_SDK environment variable always wins.
#   * D3D11 / D3D12 - the Windows SDK (d3d11.lib / d3d12.lib / d3dcompiler.lib ship with it).
#   * OpenGL  - a GL loader: drop a glad checkout (src/glad.c glad1, or src/gl.c glad2, plus
#     include/) into external/glad.
#   * WebGPU  - wgpu-native in external/webgpu-native (include/ + lib/), downloaded when missing;
#     its DLL is copied next to every test and example executable.
#   * Tests   - external/googletest, or a network FetchContent fallback.
cmake_minimum_required(VERSION 3.20)

# ---- project (the version's single source of truth is RHI/Version.hpp) --------------------------------------------
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/RHI/Version.hpp" _rhiforge_version_lines
     REGEX "^#define RHI_VERSION_(MAJOR|MINOR|PATCH) ")
foreach(_line IN LISTS _rhiforge_version_lines)
    if(_line MATCHES "RHI_VERSION_(MAJOR|MINOR|PATCH) +([0-9]+)")
        set(RHIFORGE_VERSION_${CMAKE_MATCH_1} ${CMAKE_MATCH_2})
    endif()
endforeach()
if(NOT DEFINED RHIFORGE_VERSION_MAJOR)
    set(RHIFORGE_VERSION_MAJOR 0)
    set(RHIFORGE_VERSION_MINOR 1)
    set(RHIFORGE_VERSION_PATCH 0)
endif()
project(Rhiforge
        VERSION ${RHIFORGE_VERSION_MAJOR}.${RHIFORGE_VERSION_MINOR}.${RHIFORGE_VERSION_PATCH}
        LANGUAGES C CXX)   # C for the platform-header probes inside the backends

include(FetchContent)

# ---- options -------------------------------------------------------------------------------------------------------
option(RHIFORGE_BUILD_SHARED   "Build a shared library (DLL / .so) instead of a static one" OFF)
option(RHIFORGE_BUILD_TESTS    "Build the unit tests (GoogleTest from external/, or FetchContent)" ON)
option(RHIFORGE_BUILD_EXAMPLES "Build the examples (win32_triangle, hello_rhi)"                ON)
option(RHIFORGE_INSTALL        "Generate the install rules and the CMake package"              ON)

option(RHIFORGE_BUILD_TESTBED  "Build the engine testbed (SDL3)"                                               OFF)
option(RHIFORGE_BUILD_SOLAR    "Build the solar system example (SDL3 + WebGPU)"                ${EMSCRIPTEN})

# ---- browser (Emscripten): WebGPU only ----------------------------------------------------------------------------
if(EMSCRIPTEN)
    set(RHIFORGE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(RHIFORGE_INSTALL OFF CACHE BOOL "" FORCE)
    add_compile_options(-fexceptions)   # the RHI reports failures by throwing
    add_link_options(-fexceptions)
    add_library(webgpu INTERFACE)       # Emscripten's port (emsdk 4.0.10+) is the implementation
    target_compile_options(webgpu INTERFACE --use-port=emdawnwebgpu)
    target_link_options(webgpu INTERFACE --use-port=emdawnwebgpu)
    foreach(_api VULKAN OPENGL SOFTWARE)
        if(NOT DEFINED RHI_BACKEND_${_api})
            set(RHI_BACKEND_${_api} OFF)
        endif()
    endforeach()
endif()

# ---- Android: Vulkan + OpenGL ES --------------------------------------------------------------------------------
if(ANDROID)
    set(RHIFORGE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(RHIFORGE_INSTALL OFF CACHE BOOL "" FORCE)
    foreach(_pair "VULKAN;ON" "OPENGL;ON" "SOFTWARE;OFF")
        list(GET _pair 0 _api)
        list(GET _pair 1 _value)
        if(NOT DEFINED RHI_BACKEND_${_api})
            set(RHI_BACKEND_${_api} ${_value})
        endif()
    endforeach()
    include(FetchContent)
    if(RHI_BACKEND_VULKAN)
        # The NDK has the loader; Vulkan-Hpp and VMA come from external/ or are downloaded.
        set(_vk "${CMAKE_CURRENT_SOURCE_DIR}/external/Vulkan-Headers/include")
        if(NOT EXISTS "${_vk}/vulkan/vulkan_raii.hpp")
            FetchContent_Declare(vulkan_headers GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
                                                GIT_TAG v1.3.296 GIT_SHALLOW TRUE SOURCE_SUBDIR none)
            FetchContent_MakeAvailable(vulkan_headers)
            set(_vk "${vulkan_headers_SOURCE_DIR}/include")
        endif()
        add_library(Vulkan::Vulkan INTERFACE IMPORTED GLOBAL)
        set_target_properties(Vulkan::Vulkan PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_vk}" INTERFACE_LINK_LIBRARIES vulkan)
        set(Vulkan_FOUND ON)
        set(RHI_VMA_INCLUDE_DIR "")
        foreach(_dir VulkanMemoryAllocator VMA)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/${_dir}/include/vk_mem_alloc.h")
                set(RHI_VMA_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/${_dir}/include")
            endif()
        endforeach()
        if(NOT RHI_VMA_INCLUDE_DIR)
            FetchContent_Declare(vma GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
                                     GIT_TAG v3.1.0 GIT_SHALLOW TRUE SOURCE_SUBDIR none)
            FetchContent_MakeAvailable(vma)
            set(RHI_VMA_INCLUDE_DIR "${vma_SOURCE_DIR}/include")
        endif()
    endif()
endif()

# ---- output layout ---------------------------------------------------------------------------------------------------
# Executables (the tests and the examples) land in build/bin and static / import libs in
# build/lib - instead of the exes sitting inside build/RHI next to the object files. Runtime
# DLLs a backend drags in (libwgpu_native.dll) are copied next to the executables, i.e. into bin/.
# (Multi-config generators append the configuration: bin/Release, bin/Debug, ...)
if(NOT ANDROID)   # Gradle chooses the output folders and packages the .so files from them
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
endif()

# ---- the Vulkan SDK (find_package -> Vulkan::Vulkan) ----------------------------------------------------------------
# The standard search (VULKAN_SDK environment variable, the Windows registry the installer
# writes, system paths) runs first. On Windows, when the environment variable is not set, the
# SDK under C:\VulkanSDK\<version> is located directly - newest version wins.
if(WIN32 AND NOT DEFINED ENV{VULKAN_SDK})
    file(GLOB _rhiforge_sdk_dirs "C:/VulkanSDK/*")
    if(_rhiforge_sdk_dirs)
        list(SORT _rhiforge_sdk_dirs ORDER DESCENDING)
        list(GET _rhiforge_sdk_dirs 0 _rhiforge_sdk_newest)
        set(ENV{VULKAN_SDK} "${_rhiforge_sdk_newest}")
        message(STATUS "Rhiforge: Vulkan SDK found at ${_rhiforge_sdk_newest} (set VULKAN_SDK to override)")
    endif()
endif()
if(NOT ANDROID)
    find_package(Vulkan QUIET)
endif()   # provides the Vulkan::Vulkan imported target when found
if(Vulkan_FOUND)
    message(STATUS "Rhiforge: Vulkan SDK ${Vulkan_VERSION} -> Vulkan::Vulkan (${Vulkan_LIBRARY})")
else()
    message(STATUS "Rhiforge: no Vulkan SDK found - the Vulkan backend is off (install the SDK or set VULKAN_SDK)")
endif()

# ---- backend defaults (override any of them with -D RHI_BACKEND_<NAME>=ON/OFF) -------------------------------------
# D3D11 / D3D12: the Windows SDK only -> default on under Windows. Vulkan: joins when the SDK
# was found. Software: always on (CPU rasterizer, no GPU, no driver). OpenGL: needs a glad copy
# in external/glad. WebGPU: on for desktop. WebGL1: browser builds configured with Emscripten explicitly.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/glad/src/glad.c"
        OR EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/glad/src/gl.c")
    set(RHIFORGE_GLAD_FOUND ON)
    set(RHI_GLAD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/glad")
else()
    set(RHIFORGE_GLAD_FOUND OFF)
endif()

function(rhiforge_backend_default name default)
    if(NOT DEFINED RHI_BACKEND_${name})
        set(RHI_BACKEND_${name} ${default} PARENT_SCOPE)
    endif()
endfunction()

if(WIN32)
    rhiforge_backend_default(D3D12   ON)
    rhiforge_backend_default(D3D11   ON)
else()
    rhiforge_backend_default(D3D12   OFF)
    rhiforge_backend_default(D3D11   OFF)
endif()
rhiforge_backend_default(VULKAN   ${Vulkan_FOUND})
rhiforge_backend_default(SOFTWARE ON)
rhiforge_backend_default(OPENGL   ${RHIFORGE_GLAD_FOUND})
# WebGPU (desktop): on by default. wgpu-native lives in external/webgpu-native (include/ + lib/) and
# is downloaded there when missing. -DRHI_BACKEND_WEBGPU=OFF skips it.
if(DEFINED RHI_BACKEND_WEBGPU)
    set(RHIFORGE_WEBGPU_REQUESTED ${RHI_BACKEND_WEBGPU})   # asked for by the user: failing is an error
endif()
if(ANDROID)
    rhiforge_backend_default(WEBGPU OFF)
else()
    rhiforge_backend_default(WEBGPU ON)
endif()
rhiforge_backend_default(WEBGL1   OFF)

include(cmake/WgpuNative.cmake)
if(RHI_BACKEND_WEBGPU AND NOT EMSCRIPTEN AND NOT TARGET webgpu)
    rhiforge_wgpu_native("${CMAKE_CURRENT_SOURCE_DIR}/external/webgpu-native" RHIFORGE_WGPU_OK)
    if(NOT RHIFORGE_WGPU_OK)
        if(RHIFORGE_WEBGPU_REQUESTED)
            message(FATAL_ERROR "RHI_BACKEND_WEBGPU=ON but wgpu-native is not available (see the warning above).")
        endif()
        set(RHI_BACKEND_WEBGPU OFF)
    endif()
endif()

# Puts the runtime DLLs a backend needs next to an executable.
function(rhiforge_copy_runtime target)
    if(RHI_RUNTIME_DLLS)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RHI_RUNTIME_DLLS}" $<TARGET_FILE_DIR:${target}>)
    endif()
endfunction()

# ---- GoogleTest: external/ first, else FetchContent ----------------------------------------------------------------
if(RHIFORGE_BUILD_TESTS AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/googletest/CMakeLists.txt")
    FetchContent_Declare(googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG        v1.14.0
        GIT_SHALLOW    TRUE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()

# ---- the library ---------------------------------------------------------------------------------------------------
set(RHI_BUILD_SHARED ${RHIFORGE_BUILD_SHARED})
set(RHI_BUILD_TESTS  ${RHIFORGE_BUILD_TESTS})
set(RHI_INSTALL      ${RHIFORGE_INSTALL})
enable_testing()

include(GNUInstallDirs)   # CMAKE_INSTALL_*DIR are used by the install interface of the library target below
include(cmake/RhiShaders.cmake)   # rhi_add_shaders()

# ---- options ------------------------------------------------------------------------------------------------------
option(RHI_BUILD_SHARED        "Build a shared library (DLL / .so) instead of a static one" OFF)
option(RHI_BUILD_TESTS         "Build the unit tests (needs GoogleTest)"                     ${RHI_STANDALONE})
option(RHI_BUILD_EXAMPLES      "Build the examples"                                          ${RHI_STANDALONE})
option(RHI_INSTALL             "Generate install rules and the CMake package"                ${RHI_STANDALONE})
option(RHI_WARNINGS_AS_ERRORS  "Treat warnings as errors"                                    OFF)

# The Null backend is always built (a headless device that runs the whole API contract on the CPU: tests, CI).
option(RHI_BACKEND_VULKAN "Vulkan backend  (needs the Vulkan headers and vk_mem_alloc.h)"                    OFF)
option(RHI_BACKEND_OPENGL "OpenGL 3.3 / OpenGL ES 3.x / WebGL2 backend (needs glad, or GLES / Emscripten GL)" OFF)
option(RHI_BACKEND_WEBGL1 "WebGL 1.0 / OpenGL ES 2.0 backend (browser)"                                      OFF)
option(RHI_BACKEND_WEBGPU "WebGPU backend  (wgpu-native: see cmake/WgpuNative.cmake)          "     OFF)
option(RHI_BACKEND_D3D12  "Direct3D 12 backend (Windows)"                                                    OFF)
option(RHI_BACKEND_D3D11  "Direct3D 11 backend (Windows)"                                                    OFF)
# The Software (CPU rasterizer) backend needs nothing but std::thread, so it is ON by default (see docs/SOFTWARE_BACKEND.md).
option(RHI_BACKEND_SOFTWARE "Software (CPU rasterizer) backend: no GPU, no driver"                              ON)

# ---- the library --------------------------------------------------------------------------------------------------
option(RHIFORGE_BUILD_SLANG_COMPILER "Build rhi_slang and rhi_slangc (needs a Slang SDK or the Vulkan SDK)" OFF)
# A cross build (web, Android) cannot run a compiler built for its target: use the desktop build's.
if(CMAKE_CROSSCOMPILING)
    set(RHIFORGE_BUILD_SLANG_COMPILER OFF) # also overrides a cached -D...=ON
    if(NOT RHI_SLANGC)
        foreach(_candidate build/bin/rhi_slangc.exe build/bin/rhi_slangc)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_candidate}")
                set(RHI_SLANGC "${CMAKE_CURRENT_SOURCE_DIR}/${_candidate}")
                message(STATUS "Using the host shader compiler: ${RHI_SLANGC}")
                break()
            endif()
        endforeach()
    endif()
endif()

set(RHI_SOURCES
    RHI/DeviceFactory.cpp
    RHI/Log.cpp
    RHI/GpuInfo.cpp
    RHI/SurfaceDesc.cpp
    RHI/Validation.cpp
    RHI/null/NullDevice.cpp
    RHI/PipelineCacheBlob.cpp
    RHI/ShaderPack.cpp
    RHI/ShaderCompile.cpp           # RHI-S1: the unified compile API over tools/rhi_shaderc.py
    RHI/Residency.cpp
    RHI/vulkan/VkSyncLogic.cpp        # Vulkan decisions that need no Vulkan (barriers, submit plan)
    RHI/vulkan/VkSpirvSanitize.cpp    # SPIR-V entry-point interface repair
)

if(RHI_BUILD_SHARED)
    add_library(rhi SHARED ${RHI_SOURCES})
    target_compile_definitions(rhi PUBLIC RHI_SHARED PRIVATE RHI_BUILDING)
    set_target_properties(rhi PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(rhi STATIC ${RHI_SOURCES})
endif()
add_library(RhiForge::rhi ALIAS rhi)

set_target_properties(rhi PROPERTIES OUTPUT_NAME rhiforge VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})
target_compile_features(rhi PUBLIC cxx_std_20)
target_include_directories(rhi PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>      # so that <RHI/Device.hpp> resolves
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

if(MSVC)
    target_compile_options(rhi PRIVATE /W4 $<$<BOOL:${RHI_WARNINGS_AS_ERRORS}>:/WX>)
else()
    target_compile_options(rhi PRIVATE -Wall -Wextra $<$<BOOL:${RHI_WARNINGS_AS_ERRORS}>:-Werror>)
endif()
find_package(Threads REQUIRED)
target_link_libraries(rhi PRIVATE Threads::Threads)

# Every RHI_HAS_<API> is defined for consumers too, so a header sees the same set of backends the library was built with.
foreach(_api VULKAN OPENGL WEBGL1 WEBGPU D3D12 D3D11 SOFTWARE)
    if(RHI_BACKEND_${_api})
        target_compile_definitions(rhi PUBLIC RHI_HAS_${_api}=1)
    else()
        target_compile_definitions(rhi PUBLIC RHI_HAS_${_api}=0)
    endif()
endforeach()

# ---- backends -----------------------------------------------------------------------------------------------------
if(RHI_BACKEND_D3D12)
    if(NOT WIN32)
        message(FATAL_ERROR "RHI_BACKEND_D3D12 needs Windows")
    endif()
    target_sources(rhi PRIVATE RHI/d3d12/D3D12Device.cpp RHI/d3d12/D3D12CommandList.cpp RHI/d3d12/D3D12Swapchain.cpp RHI/d3d12/D3D12GpuInfo.cpp)
    target_link_libraries(rhi PRIVATE d3d12 dxgi d3dcompiler)
    # D3D12 Memory Allocator (AMD, MIT). Compiled into rhi like VMA, so the install export is unchanged.
    # SOURCE_SUBDIR names no real folder: download only, do not add its CMake project.
    # A copy in external/D3D12MemoryAllocator is used first; otherwise it is downloaded.
    set(_d3d12ma "${CMAKE_CURRENT_SOURCE_DIR}/external/D3D12MemoryAllocator")
    include(FetchContent)
    if(EXISTS "${_d3d12ma}/src/D3D12MemAlloc.cpp")
        set(FETCHCONTENT_SOURCE_DIR_D3D12MA "${_d3d12ma}")
        message(STATUS "D3D12MA: using ${_d3d12ma}")
    else()
        message(STATUS "D3D12MA: not found in ${_d3d12ma}, downloading")
    endif()
    FetchContent_Declare(d3d12ma
        GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator.git
        GIT_TAG        v3.3.1
        SOURCE_SUBDIR  download-only)
    FetchContent_MakeAvailable(d3d12ma)
    target_sources(rhi PRIVATE ${d3d12ma_SOURCE_DIR}/src/D3D12MemAlloc.cpp)
    target_include_directories(rhi SYSTEM PRIVATE ${d3d12ma_SOURCE_DIR}/include)
    set_source_files_properties(${d3d12ma_SOURCE_DIR}/src/D3D12MemAlloc.cpp PROPERTIES
        COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>")
endif()

if(RHI_BACKEND_D3D11)
    if(NOT WIN32)
        message(FATAL_ERROR "RHI_BACKEND_D3D11 needs Windows")
    endif()
    target_sources(rhi PRIVATE RHI/d3d11/D3D11Device.cpp RHI/d3d11/D3D11Resources.cpp RHI/d3d11/D3D11Pipelines.cpp RHI/d3d11/D3D11CommandList.cpp RHI/d3d11/D3D11Swapchain.cpp)
    target_link_libraries(rhi PRIVATE d3d11 dxgi d3dcompiler)
endif()

if(RHI_BACKEND_SOFTWARE)
    target_sources(rhi PRIVATE
        RHI/software/SwFormat.cpp RHI/software/SwShaderRegistry.cpp RHI/software/SwShadersCore.cpp RHI/software/SwShadersLit.cpp
        RHI/software/SwTexSample.cpp RHI/software/SwBound.cpp RHI/software/SwExecutor.cpp RHI/software/SwDraw.cpp
        RHI/software/SwDevice.cpp RHI/software/SwSwapchain.cpp RHI/software/SwSettings.cpp)
endif()

if(RHI_BACKEND_VULKAN)
    if(NOT ANDROID)
        find_package(Vulkan REQUIRED)
    endif()
    # Vulkan Memory Allocator is a single header; point RHI_VMA_INCLUDE_DIR at the folder holding vk_mem_alloc.h.
    # Search order: the SDK, then the package's external/ copy (Rhiforge/external/VulkanMemoryAllocator).
    find_path(RHI_VMA_INCLUDE_DIR vk_mem_alloc.h HINTS ENV VULKAN_SDK
        "${CMAKE_CURRENT_SOURCE_DIR}/external/VulkanMemoryAllocator/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/external/VulkanMemoryAllocator"
        PATH_SUFFIXES Include include/vma include)
    if(NOT RHI_VMA_INCLUDE_DIR)
        message(FATAL_ERROR "RHI_BACKEND_VULKAN: vk_mem_alloc.h not found. Set -DRHI_VMA_INCLUDE_DIR=<folder containing it>.")
    endif()
    target_sources(rhi PRIVATE
        RHI/vulkan/VmaUsage.cpp            # the single Vulkan Memory Allocator implementation TU
        RHI/vulkan/VulkanContext.cpp RHI/vulkan/VulkanSwapchain.cpp RHI/vulkan/VulkanGpuInfo.cpp RHI/vulkan/VkConvert.cpp
        RHI/vulkan/VulkanDevice.cpp RHI/vulkan/VulkanCommandList.cpp RHI/vulkan/VulkanSwapchainImpl.cpp)
    target_include_directories(rhi SYSTEM PRIVATE ${RHI_VMA_INCLUDE_DIR})
    target_link_libraries(rhi PRIVATE Vulkan::Vulkan)
    target_compile_definitions(rhi PRIVATE VULKAN_HPP_NO_SPACESHIP_OPERATOR)
    # RHI-V4: native surface creation per platform. The VK_USE_PLATFORM_* defines pull the
    # platform headers in through vulkan.h (Win32/Xlib/Wayland/Android/Metal) so the backend
    # can create the VkSurfaceKHR itself from NativeWindow's handles. They are set ONLY on
    # VulkanContext.cpp — the one file that touches surfaces — because the platform headers
    # define colliding macros (Xlib's "#define None 0L" hits every other backend header).
    include(CheckIncludeFile)
    set(_rhi_surface_platforms "")
    if(WIN32)
        set(_rhi_surface_platforms "VK_USE_PLATFORM_WIN32_KHR")
    elseif(ANDROID)
        set(_rhi_surface_platforms "VK_USE_PLATFORM_ANDROID_KHR")
    elseif(APPLE)
        set(_rhi_surface_platforms "VK_USE_PLATFORM_METAL_EXT")
    else()
        check_include_file("X11/Xlib.h" RHI_HAVE_XLIB_HEADERS)
        if(RHI_HAVE_XLIB_HEADERS)
            list(APPEND _rhi_surface_platforms "VK_USE_PLATFORM_XLIB_KHR")
        endif()
        check_include_file("wayland-client.h" RHI_HAVE_WAYLAND_HEADERS)
        if(RHI_HAVE_WAYLAND_HEADERS)
            list(APPEND _rhi_surface_platforms "VK_USE_PLATFORM_WAYLAND_KHR")
        endif()
    endif()
    if(_rhi_surface_platforms)
        list(JOIN _rhi_surface_platforms ";" _rhi_surface_platform_defs)
        set_source_files_properties(RHI/vulkan/VulkanContext.cpp PROPERTIES COMPILE_DEFINITIONS "${_rhi_surface_platform_defs}")
    endif()
    # Khronos Vulkan Profiles (desktop only): used for device selection when the SDK provides vulkan_profiles.hpp.
    find_path(RHI_VULKAN_PROFILES_INCLUDE_DIR vulkan/vulkan_profiles.hpp HINTS ENV VULKAN_SDK PATH_SUFFIXES Include include)
    if(RHI_VULKAN_PROFILES_INCLUDE_DIR)
        set(_rhi_profiles_default ON)
    else()
        set(_rhi_profiles_default OFF)
    endif()
    option(RHI_USE_VULKAN_PROFILES "Use Khronos Vulkan Profiles for device selection (needs vulkan_profiles.hpp)" ${_rhi_profiles_default})
    if(RHI_USE_VULKAN_PROFILES AND NOT ANDROID)
        target_compile_definitions(rhi PRIVATE RHI_USE_VULKAN_PROFILES)
    endif()
    if(ANDROID)
        target_link_libraries(rhi PRIVATE vulkan)
    endif()
endif()

if(RHI_BACKEND_OPENGL)
    target_sources(rhi PRIVATE RHI/opengl/OpenGLGpuInfo.cpp RHI/opengl/GLConvert.cpp RHI/opengl/GLStateCache.cpp RHI/opengl/GLDevice.cpp RHI/opengl/GLCommandList.cpp RHI/opengl/GLSwapchain.cpp)
    if(ANDROID)
        target_link_libraries(rhi PRIVATE GLESv3 EGL)
    elseif(EMSCRIPTEN)
        target_link_libraries(rhi PRIVATE GL)   # Emscripten's GL library implements GLES3 on top of WebGL2
    elseif(TARGET glad)
        target_link_libraries(rhi PRIVATE glad)
    elseif(RHI_GLAD_DIR)
        # A relative -DRHI_GLAD_DIR must be anchored before the EXISTS() checks below: first
        # against the repo root.
        if(NOT IS_ABSOLUTE "${RHI_GLAD_DIR}")
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${RHI_GLAD_DIR}")
                set(RHI_GLAD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/${RHI_GLAD_DIR}")
            else()
                get_filename_component(RHI_GLAD_DIR "${RHI_GLAD_DIR}" ABSOLUTE)
            endif()
        endif()
        if(EXISTS "${RHI_GLAD_DIR}/src/glad.c")
            add_library(rhi_glad STATIC "${RHI_GLAD_DIR}/src/glad.c")
            target_include_directories(rhi_glad PUBLIC $<BUILD_INTERFACE:${RHI_GLAD_DIR}/include>)
            set_target_properties(rhi_glad PROPERTIES POSITION_INDEPENDENT_CODE ON)
            target_link_libraries(rhi PRIVATE rhi_glad)
        elseif(EXISTS "${RHI_GLAD_DIR}/src/gl.c")
            # glad2 layout (include/glad/gl.h, src/gl.c, generated by the glad2 CLI). The include
            # spelling differs (glad/gl.h vs glad/glad.h), so tell the headers which loader generation
            # is in the build; GLLoader.hpp already branches the entry-point call on GLAD_API_CALL.
            add_library(rhi_glad STATIC "${RHI_GLAD_DIR}/src/gl.c")
            target_include_directories(rhi_glad PUBLIC $<BUILD_INTERFACE:${RHI_GLAD_DIR}/include>)
            set_target_properties(rhi_glad PROPERTIES POSITION_INDEPENDENT_CODE ON)
            target_link_libraries(rhi PRIVATE rhi_glad)
            target_compile_definitions(rhi PRIVATE RHI_GLAD2=1)
        else()
            message(FATAL_ERROR "RHI_BACKEND_OPENGL on desktop needs a GL loader: define a 'glad' target, or pass -DRHI_GLAD_DIR=<glad folder with src/glad.c (glad1) or src/gl.c (glad2) and include/>.")
        endif()
    else()
        message(FATAL_ERROR "RHI_BACKEND_OPENGL on desktop needs a GL loader: define a 'glad' target, or pass -DRHI_GLAD_DIR=<glad folder with src/glad.c (glad1) or src/gl.c (glad2) and include/>.")
    endif()
endif()

if(RHI_BACKEND_WEBGL1)
    target_sources(rhi PRIVATE RHI/webgl1/GL1Convert.cpp RHI/webgl1/GL1Reflect.cpp RHI/webgl1/GL1State.cpp RHI/webgl1/GL1Device.cpp RHI/webgl1/GL1CommandList.cpp RHI/webgl1/GL1Swapchain.cpp)
endif()

if(RHI_BACKEND_WEBGPU)
    if(NOT TARGET webgpu)
        message(FATAL_ERROR "RHI_BACKEND_WEBGPU needs a 'webgpu' target providing <webgpu/webgpu.h>.")
    endif()
    target_sources(rhi PRIVATE RHI/webgpu/WebGPUGpuInfo.cpp RHI/webgpu/WgpuConvert.cpp RHI/webgpu/WgpuDevice.cpp RHI/webgpu/WgpuCommandList.cpp RHI/webgpu/WgpuSwapchain.cpp)
    target_link_libraries(rhi PRIVATE webgpu)
    if(NOT EMSCRIPTEN)
        target_compile_definitions(rhi PRIVATE WEBGPU_BACKEND_WGPU)
    else()
        # The port has renamed its canvas-surface struct: see which spelling this one has.
        include(CheckCXXSourceCompiles)
        set(CMAKE_REQUIRED_FLAGS --use-port=emdawnwebgpu)
        set(CMAKE_REQUIRED_LINK_OPTIONS --use-port=emdawnwebgpu)
        check_cxx_source_compiles("
            #include <webgpu/webgpu.h>
            int main() { WGPUSurfaceSourceCanvasHTMLSelector_Emscripten s = {}; (void)s; return 0; }
        " RHI_WGPU_HAS_SUFFIX_CANVAS_NAMES)
        unset(CMAKE_REQUIRED_FLAGS)
        unset(CMAKE_REQUIRED_LINK_OPTIONS)
        if(RHI_WGPU_HAS_SUFFIX_CANVAS_NAMES)
            target_compile_definitions(rhi PRIVATE RHI_WGPU_CANVAS_SUFFIX_NAMES)
        endif()
    endif()
endif()

# The WebGPU runtime DLL, when the backend is on: every test executable needs it next to itself.
if(RHI_WEBGPU_RUNTIME_DLL)
    set(RHI_RUNTIME_DLLS "${RHI_WEBGPU_RUNTIME_DLL}")
else()
    set(RHI_RUNTIME_DLLS "")
endif()

# ---- tests and examples -------------------------------------------------------------------------------------------
if(RHI_BUILD_TESTS)
    find_package(GTest QUIET)
    if(NOT GTest_FOUND AND TARGET gtest)
        # The package's top-level CMakeLists (Rhiforge/) already provisioned GoogleTest
        # (FetchContent fallback when external/googletest has not been moved in yet).
        set(GTest_FOUND ON)
    endif()
    if(NOT GTest_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/googletest/CMakeLists.txt")
        # Vendored GoogleTest (external/): the standalone verification
        # suite builds from the same tree without a system package.
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/googletest" external-googletest EXCLUDE_FROM_ALL)
        set(GTest_FOUND ON)
    endif()
    if(NOT GTest_FOUND)
        message(WARNING "RHI_BUILD_TESTS is ON but GoogleTest was not found: skipping the tests.")
    else()
        enable_testing()
        include(GoogleTest)
        set(RHI_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests" CACHE PATH "Folder holding the unit-test sources")
        # These assert rules that hold in every configuration (they follow RHI_HAS_*), so they run with any backends on.
        set(_rhi_tests RHITests RHIConformanceTests Phase456Tests FactoryTests SurfaceDescTests PipelineCacheTests
                       DescriptorPoolPolicyTests FrameSpikeMeterTests
                       RetireQueueTests SlangPackTests)
        list(APPEND _rhi_tests ShaderGoldenTests)   # RHI-S2/S4: golden reflection + no-tear reload (Null device)
        # The D3D11 / D3D12 conversion, state-tracking and binding-plan layers are PURE C++ over
        # the stable D3D ABI numbers (see D3D12Convert.hpp's header comment): their tests compile
        # and run on every OS, with or without the Windows SDK — they are NOT tied to the backend
        # being on. The backends' own device TUs pin the same constants against the real SDK
        # headers (static_asserts in D3D12Device.cpp / D3D11Device.cpp).
        list(APPEND _rhi_tests D3D12ConvertTests D3D12StateTrackerTests D3D12DescriptorTests D3D11ConvertTests D3D11BindingPlanTests)
        if(RHI_BACKEND_SOFTWARE)
            list(APPEND _rhi_tests SoftwareBackendTests)
        endif()
        include(FetchContent)
    if(RHI_BACKEND_VULKAN)
            # RHI-V1: the version-matrix golden (needs the Vulkan headers only — no device, no GPU).
            list(APPEND _rhi_tests VulkanVersionMatrixTests VulkanLogicTests VkConvertTests VulkanBackendTests)
        endif()
        # Real-device smoke tests (WARP when there is no GPU).
        if(RHI_BACKEND_D3D11)
            list(APPEND _rhi_tests D3D11SmokeTests)
        endif()
        if(RHI_BACKEND_D3D12)
            list(APPEND _rhi_tests D3D12SmokeTests)
        endif()
        if(RHI_BACKEND_WEBGPU)
            # The WGPU conversion tables (rhi::Wgpu::ToWgpu / FromWgpu) live in WgpuConvert.cpp,
            # which is compiled into `rhi` ONLY when the backend is on - a webgpu.h header on
            # disk cannot satisfy the linker, so the test must follow the backend switch alone.
            # (Keying it on RHI_WEBGPU_INCLUDE_DIR resurrected this test out of a stale cache
            # entry after WebGPU had been turned off: undefined rhi::Wgpu::* symbols.)
            list(APPEND _rhi_tests WgpuConvertTests)
        endif()
        foreach(_t IN LISTS _rhi_tests)
            add_executable(${_t} "${RHI_TEST_DIR}/${_t}.cpp")
            target_link_libraries(${_t} PRIVATE rhi GTest::gtest_main)
            if(_t MATCHES "^(VulkanVersionMatrixTests|VulkanLogicTests|VkConvertTests|VulkanBackendTests)$")
                # The Vulkan headers are include-only here (the rhi target links Vulkan::Vulkan
                # PRIVATE, so the include dirs do not propagate to test targets).
                target_include_directories(${_t} PRIVATE ${VULKAN_INCLUDE_DIR} ${Vulkan_INCLUDE_DIRS})
            endif()
            if(_t MATCHES "^(VkConvertTests|VulkanBackendTests)$")
                target_link_libraries(${_t} PRIVATE Vulkan::Vulkan)
                target_include_directories(${_t} SYSTEM PRIVATE ${RHI_VMA_INCLUDE_DIR})
                target_compile_definitions(${_t} PRIVATE VULKAN_HPP_NO_SPACESHIP_OPERATOR)
            endif()
            if(_t STREQUAL VulkanBackendTests)
                target_compile_definitions(${_t} PRIVATE TITAN_ENABLE_VULKAN)   # the test's own #if switch
            endif()
            if(_t STREQUAL D3D12SmokeTests)
                target_link_libraries(${_t} PRIVATE d3d12 dxgi)
            endif()
            if(_t STREQUAL WgpuConvertTests AND RHI_WEBGPU_INCLUDE_DIR)
                target_include_directories(${_t} PRIVATE "${RHI_WEBGPU_INCLUDE_DIR}")
            endif()
            if(_t STREQUAL WgpuConvertTests)
                target_link_libraries(${_t} PRIVATE webgpu)
            endif()
            # gtest_discover_tests runs the exe right after the build, so its DLLs must be there first.
            rhiforge_copy_runtime(${_t})
            gtest_discover_tests(${_t})
        endforeach()
    endif()
endif()

# ---- install + CMake package --------------------------------------------------------------------------------------
if(RHI_INSTALL)
    include(CMakePackageConfigHelpers)

    install(TARGETS rhi EXPORT RhiForgeTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    # A STATIC rhi that PRIVATE-links the glad loader still records rhi_glad in its interface
    # (static libs' link deps propagate), so the export set needs it installed too.
    if(TARGET rhi_glad)
        install(TARGETS rhi_glad EXPORT RhiForgeTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    endif()
    # Public headers only: the ones directly in RHI/ plus the Null backend. tools/check_rhi_public_headers.py guarantees
    # that none of them pulls in a backend or a platform header, so a consumer needs no graphics SDK.
    file(GLOB _rhi_public_headers CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/RHI/*.hpp")
    install(FILES ${_rhi_public_headers} DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/RHI)
    install(FILES RHI/null/NullDevice.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/RHI/null)
    install(FILES cmake/RhiShaders.cmake tools/rhi_shaderc.py RHI/shaders/rhi.slang DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/RhiForge)
    if(RHI_BACKEND_WEBGPU AND RHI_WEBGPU_LIBRARY)   # the package brings its own wgpu-native
        set(_rhi_wgpu_dest ${CMAKE_INSTALL_LIBDIR}/cmake/RhiForge)
        install(FILES cmake/WgpuNative.cmake DESTINATION ${_rhi_wgpu_dest})
        install(DIRECTORY "${RHI_WEBGPU_INCLUDE_DIR}/" DESTINATION ${_rhi_wgpu_dest}/wgpu/include)
        install(FILES "${RHI_WEBGPU_LIBRARY}" ${RHI_WEBGPU_RUNTIME_DLL} DESTINATION ${_rhi_wgpu_dest}/wgpu/lib)
    endif()
    install(FILES LICENSE NOTICE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/RhiForge)

    install(EXPORT RhiForgeTargets NAMESPACE RhiForge:: FILE RhiForgeTargets.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/RhiForge)
    write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/RhiForgeConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    configure_package_config_file(cmake/RhiForgeConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/RhiForgeConfig.cmake"
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/RhiForge)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/RhiForgeConfig.cmake" "${CMAKE_CURRENT_BINARY_DIR}/RhiForgeConfigVersion.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/RhiForge)
endif()

# ---- examples ------------------------------------------------------------------------------------------------------
if(RHIFORGE_BUILD_EXAMPLES)
    add_subdirectory(examples)   # win32_triangle, hello_rhi
endif()

message(STATUS "Rhiforge ${PROJECT_VERSION}: shared=${RHIFORGE_BUILD_SHARED} "
               "vulkan=${RHI_BACKEND_VULKAN} opengl=${RHI_BACKEND_OPENGL} webgpu=${RHI_BACKEND_WEBGPU} "
               "webgl1=${RHI_BACKEND_WEBGL1} d3d12=${RHI_BACKEND_D3D12} d3d11=${RHI_BACKEND_D3D11} "
               "software=${RHI_BACKEND_SOFTWARE}")

# ---- the Slang compiler (build tool; the runtime library does not depend on Slang) --------------------------------
if(RHIFORGE_BUILD_SLANG_COMPILER)
    set(_slang_hints "${SLANG_ROOT}" "${CMAKE_CURRENT_SOURCE_DIR}/external/slang" "$ENV{SLANG_ROOT}" "$ENV{VULKAN_SDK}")
    find_path(RHI_SLANG_INCLUDE_DIR slang-com-ptr.h HINTS ${_slang_hints} PATH_SUFFIXES include include/slang Include/slang)
    find_library(RHI_SLANG_LIBRARY NAMES slang-compiler slang HINTS ${_slang_hints} PATH_SUFFIXES lib Lib)
    if(NOT RHI_SLANG_INCLUDE_DIR OR NOT RHI_SLANG_LIBRARY)
        message(FATAL_ERROR "Slang not found: set SLANG_ROOT, fill external/slang, or install the Vulkan SDK")
    endif()
    # SPIRV-Cross (GLSL output): part of the Vulkan SDK.
    find_path(RHI_SPVC_INCLUDE_DIR spirv_cross/spirv_glsl.hpp HINTS ${SPIRV_CROSS_ROOT} "$ENV{VULKAN_SDK}" PATH_SUFFIXES include Include)
    find_library(RHI_SPVC_GLSL NAMES spirv-cross-glsl HINTS ${SPIRV_CROSS_ROOT} "$ENV{VULKAN_SDK}" PATH_SUFFIXES lib Lib)
    find_library(RHI_SPVC_CORE NAMES spirv-cross-core HINTS ${SPIRV_CROSS_ROOT} "$ENV{VULKAN_SDK}" PATH_SUFFIXES lib Lib)
    if(NOT RHI_SPVC_INCLUDE_DIR OR NOT RHI_SPVC_GLSL OR NOT RHI_SPVC_CORE)
        message(FATAL_ERROR "SPIRV-Cross not found: install the Vulkan SDK or set SPIRV_CROSS_ROOT")
    endif()
    add_library(rhi_slang STATIC RHI/slang/SlangCompiler.cpp RHI/slang/GlslEmitter.cpp)
    target_include_directories(rhi_slang PRIVATE "${RHI_SPVC_INCLUDE_DIR}")
    target_link_libraries(rhi_slang PRIVATE "${RHI_SPVC_GLSL}" "${RHI_SPVC_CORE}")
    target_compile_features(rhi_slang PUBLIC cxx_std_20)
    target_include_directories(rhi_slang PRIVATE "${RHI_SLANG_INCLUDE_DIR}")
    # A build tool that needs only the RHI headers. Not linking rhi lets it use the Release runtime
    # in every configuration, which the Vulkan SDK's Release SPIRV-Cross libraries require.
    target_include_directories(rhi_slang PUBLIC "$<TARGET_PROPERTY:rhi,INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(rhi_slang PUBLIC "$<TARGET_PROPERTY:rhi,INTERFACE_COMPILE_DEFINITIONS>")
    target_link_libraries(rhi_slang PRIVATE "${RHI_SLANG_LIBRARY}")
    add_executable(rhi_slangc tools/rhi_slangc.cpp)
    target_link_libraries(rhi_slangc PRIVATE rhi_slang)
    set_target_properties(rhi_slang rhi_slangc PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()

# ---- the RHI's own shaders, from RHI/shaders/internal ------------------------------------------------------------
option(RHIFORGE_SLANG_WEBGPU_SHADERS "Build the WebGPU mip and blit shaders from Slang (OFF = hand-written)" ON)
set(_wgpu OFF)
if(RHIFORGE_SLANG_WEBGPU_SHADERS AND RHI_BACKEND_WEBGPU)
    set(_wgpu ON)
endif()
set(_d3d OFF)
if(WIN32 AND (RHI_BACKEND_D3D11 OR RHI_BACKEND_D3D12))
    set(_d3d ON)
endif()
if(_d3d OR _wgpu)
    # A host tool, so cross builds must not limit the search to their sysroot.
    find_program(RHI_SLANGC_EXE slangc HINTS "${SLANG_ROOT}" "$ENV{VULKAN_SDK}" PATH_SUFFIXES bin Bin NO_CMAKE_FIND_ROOT_PATH)
    if(NOT RHI_SLANGC_EXE)
        message(FATAL_ERROR "slangc not found: the D3D and WebGPU backends build their shaders with it. Install the Vulkan SDK or set SLANG_ROOT")
    endif()
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/RhiSlangShaders.cmake")
    set(_internal "${CMAKE_CURRENT_SOURCE_DIR}/RHI/shaders/internal")
    if(_d3d)
        rhiforge_slang_hlsl(rhi kInternalBlitMip "${_internal}/d3d12_blit.slang" vsMain vertex)
        rhiforge_slang_hlsl(rhi kInternalBlitMip "${_internal}/d3d12_blit.slang" psMain fragment)
        rhiforge_slang_hlsl(rhi kInternalDepthResolve "${_internal}/d3d12_depth_resolve.slang" vsMain vertex)
        rhiforge_slang_hlsl(rhi kInternalDepthResolve "${_internal}/d3d12_depth_resolve.slang" psMain fragment)
        rhiforge_slang_hlsl(rhi kInternalD3D11 "${_internal}/d3d11_internal.slang" vsMain vertex)
        rhiforge_slang_hlsl(rhi kInternalD3D11 "${_internal}/d3d11_internal.slang" psBlit fragment)
        rhiforge_slang_hlsl(rhi kInternalD3D11 "${_internal}/d3d11_internal.slang" psBlitDepth fragment)
        rhiforge_slang_hlsl(rhi kInternalD3D11 "${_internal}/d3d11_internal.slang" psResolveDepth fragment)
    endif()
    if(_wgpu)
        rhiforge_slang_wgsl(rhi kInternalWgpuMip "${_internal}/webgpu_mip.slang" vs vertex)
        rhiforge_slang_wgsl(rhi kInternalWgpuMip "${_internal}/webgpu_mip.slang" fs fragment)
        rhiforge_slang_wgsl(rhi kInternalWgpuBlit "${_internal}/webgpu_blit.slang" vs vertex)
        rhiforge_slang_wgsl(rhi kInternalWgpuBlit "${_internal}/webgpu_blit.slang" fs fragment)
        target_compile_definitions(rhi PRIVATE RHI_SLANG_WEBGPU_SHADERS=1)
    endif()
endif()
