# SPDX-License-Identifier: Apache-2.0
# The examples. win32_triangle is the showcase: a triangle drawn with RhiForge into a window
# made with the raw Win32 window API (no SDL / GLFW) - see win32_triangle/README.md.
# hello_rhi is the headless "smallest complete use of the library".

if(ANDROID)
    add_subdirectory(android_pong/app/src/main/cpp android_pong)
    return()   # the other examples are desktop or browser programs
endif()

if(RHIFORGE_BUILD_SOLAR)
    if(RHI_BACKEND_WEBGPU)
        add_subdirectory(solar_system)
    else()
        message(WARNING "RHIFORGE_BUILD_SOLAR needs the WebGPU backend")
    endif()
endif()
if(RHIFORGE_BUILD_TESTBED)
    add_subdirectory(engine_testbed)
endif()
if(EMSCRIPTEN)
    return()   # the other examples are desktop programs
endif()

add_executable(hello_rhi hello_rhi.cpp)
target_link_libraries(hello_rhi PRIVATE RhiForge::rhi)
rhiforge_copy_runtime(hello_rhi)

if(RHIFORGE_BUILD_SLANG_COMPILER OR RHI_SLANGC)
    add_executable(win32_triangle win32_triangle/Win32Triangle.cpp)
    target_compile_features(win32_triangle PRIVATE cxx_std_20)
    target_link_libraries(win32_triangle PRIVATE RhiForge::rhi)
    # The example owns its window, so it also owns the WGL context code (wgl*), which lives in opengl32.
    if(WIN32)
        target_link_libraries(win32_triangle PRIVATE opengl32)
    endif()
    if(MSVC)
        target_compile_options(win32_triangle PRIVATE /W4)
        set_target_properties(win32_triangle PROPERTIES WIN32_EXECUTABLE OFF) # a console + the window
    else()
        target_compile_options(win32_triangle PRIVATE -Wall -Wextra)
    endif()
    rhiforge_copy_runtime(win32_triangle)
    include("${PROJECT_SOURCE_DIR}/cmake/RhiSlangShaders.cmake")
    rhiforge_slang_shader(win32_triangle kTrianglePack "${CMAKE_CURRENT_SOURCE_DIR}/shaders/triangle.slang" vertexMain fragmentMain)
else()
    message(STATUS "win32_triangle skipped: its shaders need -DRHIFORGE_BUILD_SLANG_COMPILER=ON")
endif()
